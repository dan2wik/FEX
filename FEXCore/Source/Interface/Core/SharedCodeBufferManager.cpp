// SPDX-License-Identifier: MIT
#include "Interface/Core/LookupCache.h"
#include "Interface/Core/SharedCodeBufferManager.h"

#include <FEXCore/fextl/memory.h>
#include <FEXCore/Utils/AllocatorHooks.h>
#include <FEXCore/Utils/LogManager.h>
#include <FEXCore/Utils/MathUtils.h>
#include <FEXHeaderUtils/Syscalls.h>

#include <algorithm>
#include <cstdlib>

#ifndef _WIN32
#include <FEXCore/Utils/PrctlUtils.h>
#endif

namespace FEXCore::CPU {
static constexpr size_t INITIAL_CODE_SIZE = 1024 * 1024 * 16;
// We don't want to move above 128MB atm because that means we will have to encode longer jumps
static constexpr size_t MAX_CODE_SIZE = 1024 * 1024 * 128;
// Exits link to any other block of the buffer with a b or bl.
static_assert(MAX_CODE_SIZE <= 1024 * 1024 * 128);

static constexpr size_t HUGE_PAGE_SIZE = 2 * 1024 * 1024;

#ifndef _WIN32
void* AllocateHugeAlignedCode(size_t Size, int Prot) {
  // Over-allocate by one huge page and trim both ends to get an aligned base.
  const size_t Reserve = Size + HUGE_PAGE_SIZE;
  auto Raw = FEXCore::Allocator::mmap(nullptr, Reserve, Prot, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  if (Raw == MAP_FAILED || reinterpret_cast<intptr_t>(Raw) < 0) {
    return nullptr;
  }
  const uintptr_t RawBase = reinterpret_cast<uintptr_t>(Raw);
  const uintptr_t Base = AlignUp(RawBase, HUGE_PAGE_SIZE);
  const uintptr_t End = Base + Size + FEXCore::Utils::FEX_PAGE_SIZE;
  if (Base > RawBase) {
    FEXCore::Allocator::munmap(Raw, Base - RawBase);
  }
  if (RawBase + Reserve > End) {
    FEXCore::Allocator::munmap(reinterpret_cast<void*>(End), RawBase + Reserve - End);
  }
  return reinterpret_cast<void*>(Base);
}

void FreeHugeAlignedCode(void* Ptr, size_t Size) {
  FEXCore::Allocator::munmap(Ptr, Size + FEXCore::Utils::FEX_PAGE_SIZE);
}
#endif

namespace {
  struct CodeRangeSlot {
    std::atomic<uintptr_t> Base;
    std::atomic<size_t> Size;
  };
  constexpr size_t MAX_CODE_RANGES = 32;
  CodeRangeSlot CodeRangeSlots[MAX_CODE_RANGES];
} // namespace

void RegisterCodeRange(uintptr_t Base, size_t Size) {
  for (auto& Slot : CodeRangeSlots) {
    uintptr_t Expected = 0;
    if (Slot.Base.compare_exchange_strong(Expected, Base)) {
      Slot.Size.store(Size);
      return;
    }
  }
}

void UnregisterCodeRange(uintptr_t Base) {
  for (auto& Slot : CodeRangeSlots) {
    if (Slot.Base.load() == Base) {
      Slot.Size.store(0);
      Slot.Base.store(0);
      return;
    }
  }
}

size_t GetCodeRanges(std::pair<uintptr_t, size_t>* Ranges, size_t MaxRanges) {
  size_t Count = 0;
  for (auto& Slot : CodeRangeSlots) {
    const auto Base = Slot.Base.load();
    const auto Size = Slot.Size.load();
    if (Base && Size && Count < MaxRanges) {
      Ranges[Count++] = {Base, Size};
    }
  }
  return Count;
}

CodeBuffer::CodeBuffer(size_t Size, bool ShouldBeNamed)
  : AllocatedSize(Size) {
#ifndef _WIN32
  // All of Size is usable and the guard page sits after it, so a 16 MiB buffer has 8 full huge page extents.
  UsableBytes = Size;
  MappedBytes = Size + FEXCore::Utils::FEX_PAGE_SIZE;
  Ptr = static_cast<uint8_t*>(AllocateHugeAlignedCode(Size, PROT_READ | PROT_WRITE | PROT_EXEC));
#else
  UsableBytes = Size - FEXCore::Utils::FEX_PAGE_SIZE;
  MappedBytes = Size;
  Ptr = static_cast<uint8_t*>(FEXCore::Allocator::VirtualAlloc(Size, true));
#endif
  LOGMAN_THROW_A_FMT(!!Ptr, "Couldn't allocate code buffer");

  // Protect the page after the usable range to trigger SIGSEGV on write access
  uintptr_t LastPageAddr = reinterpret_cast<uintptr_t>(Ptr) + UsableBytes;
  if (!FEXCore::Allocator::VirtualProtect(reinterpret_cast<void*>(LastPageAddr), FEXCore::Utils::FEX_PAGE_SIZE,
                                          FEXCore::Allocator::ProtectOptions::None)) {
    LogMan::Msg::EFmt("Failed to mprotect last page of code buffer.");
  }

  if (ShouldBeNamed) {
    FEXCore::Allocator::VirtualName("FEXMemJIT", Ptr, UsableBytes);
  }

  // Huge-pages reduce the amount of iTLB misses dramatically when it works.
  FEXCore::Allocator::VirtualTHPControl(Ptr, UsableBytes, FEXCore::Allocator::THPControl::Enable);

  RegisterCodeRange(reinterpret_cast<uintptr_t>(Ptr), UsableBytes);

  LookupCache = fextl::make_unique<GuestToHostMap>();

  // Both cursors are 32-bit offsets.
  LOGMAN_THROW_A_FMT(UsableSize() < (1ULL << 32) && (UsableSize() % 16) == 0, "Code buffer size not supported");
  Cursors = InitialCursors();
}

CodeBuffer::~CodeBuffer() {
  UnregisterCodeRange(reinterpret_cast<uintptr_t>(Ptr));
  FEXCore::Allocator::VirtualFree(Ptr, MappedBytes);
}

SharedCodeBufferManager::SharedCodeBufferManager() {
  FEX_CONFIG_OPT(GlobalJITNaming, GLOBALJITNAMING);
  FEX_CONFIG_OPT(LibraryJITNaming, LIBRARYJITNAMING);
  FEX_CONFIG_OPT(BlockJITNaming, BLOCKJITNAMING);

  // Only name the JIT buffers if perf JIT naming is disabled.
  // `perf top` prefers VMA names over the JIT symbols file for some reason.
  // Breaks memory tracking when naming is enabled, but it's a debug feature so it isn't expected to be enabled by default.
  NameJITBuffers = !(GlobalJITNaming || LibraryJITNaming || BlockJITNaming);

  // Sizes in MiB; 0 keeps the built-in value, others are rounded up to 2 MiB and limited to MAX_CODE_SIZE.
  const auto ReadSizeMB = [](const char* Name, size_t Default) -> size_t {
    const char* Value = getenv(Name);
    const uint64_t MB = Value ? strtoull(Value, nullptr, 0) : 0;
    if (MB == 0) {
      return Default;
    }
    return std::clamp<size_t>(AlignUp(MB * 1024 * 1024, HUGE_PAGE_SIZE), HUGE_PAGE_SIZE, MAX_CODE_SIZE);
  };
  MaxSize = ReadSizeMB("FEX_MAXCODEBUFFERSIZEMB", MAX_CODE_SIZE);

  // Test settings: a smaller maximum buffer in MiB, a delay after a full buffer, and allocation logging.
  if (const char* Env = getenv("FEX_CODEBUFFERMAXMB")) {
    const size_t MiB = strtoull(Env, nullptr, 0);
    if (MiB) {
      MaxSize = std::clamp<size_t>(AlignDown(MiB, 2) * 1024 * 1024, HUGE_PAGE_SIZE, MAX_CODE_SIZE);
    }
  }
  // With the disk cache on, start at the maximum size so the 16, 32 and 64 MiB steps do not flush; pages are only used when touched.
  FEX_CONFIG_OPT(DiskCache, DISKCACHE);
  const size_t DefaultInitialSize = DiskCache() ? MaxSize : std::min(INITIAL_CODE_SIZE, MaxSize);
  InitialSize = std::min(ReadSizeMB("FEX_INITIALCODEBUFFERSIZEMB", DefaultInitialSize), MaxSize);
  if (const char* Env = getenv("FEX_FORCEFLUSHEVERYN")) {
    GlobalForceFlushEveryN = strtoull(Env, nullptr, 0);
  }
  if (const char* Env = getenv("FEX_CODEBUFFERFULLDELAYUS")) {
    FullDelayUs = strtoul(Env, nullptr, 0);
  }
  if (const char* Env = getenv("FEX_CODEBUFFERFORCEFLUSHEVERYN")) {
    ForceFlushEveryN = strtoul(Env, nullptr, 0);
  }
  if (const char* Env = getenv("FEX_CODEBUFFERLOG")) {
    LogCodeBuffers = Env[0] == '1';
  }
  if (MaxSize != MAX_CODE_SIZE || InitialSize != DefaultInitialSize || GlobalForceFlushEveryN) {
    LogMan::Msg::IFmt("Code buffer debug options: initial {} MiB, max {} MiB, force flush every {} placements", InitialSize >> 20,
                      MaxSize >> 20, GlobalForceFlushEveryN);
  }
}

fextl::shared_ptr<CodeBuffer> SharedCodeBufferManager::AllocateNewLocked(size_t Size, fextl::shared_ptr<CodeBuffer>& Replaced) {
#ifndef _WIN32
  // MDWE (Memory-Deny-Write-Execute) is a new Linux 6.3 feature.
  // It's equivalent to systemd's `MemoryDenyWriteExecute` but implemented entirely in the kernel.
  //
  // MDWE prevents applications from creating RWX memory mappings.
  // This prevents FEX from doing anything JIT related, as FEX uses RWX for JIT memory mappings.
  //
  // A potential workaround to make FEX work with MDWE is to call mprotect every time we need to write or modify code.
  // Alternatively, FEX could use a memory mirror where one half is mapped as RW and the other is RX.
  //
  // Once MDWE is enabled with the prctl, the feature is sealed and it can /NOT/ be turned off.
  //
  // Status of MDWE is queried through prctl using `PR_GET_MDWE`:
  // -1: The kernel doesn't support MDWE
  // 0: MDWE is supported but disabled
  // >0: MDWE is enabled, hence prohibiting RWX mappings
  int MDWE = ::prctl(PR_GET_MDWE, 0, 0, 0, 0);
  if (MDWE != -1 && MDWE != 0) {
    LogMan::Msg::EFmt("MDWE was set to 0x{:x} which means FEX can't allocate executable memory", MDWE);
  }
#endif

  auto Buffer = fextl::make_shared<CodeBuffer>(Size, NameJITBuffers);
  Buffer->Generation = AllocationCount.fetch_add(1) + 1;
  if (LogCodeBuffers) {
    LogMan::Msg::IFmt("CodeBuffer alloc gen={} size={}KiB", Buffer->Generation, Size / 1024);
  }

  // Set before the buffer is published, so no thread can see generation 0.
  Buffer->LookupCache->Generation = Buffer->Generation;

  Replaced = std::exchange(Latest, Buffer);
  LatestGeneration.store(Buffer->Generation, std::memory_order_release);

  OnCodeBufferAllocated(Buffer);

  return Buffer;
}

void SharedCodeBufferManager::LogExitLinkRecheck(bool Erased, uint64_t GuestRip, uint64_t Old, uint64_t New, uint64_t Count) {
  LogMan::Msg::IFmt("ExitLink {} tid={} rip={:#x} old={:#x} new={:#x} n={}", Erased ? "erased" : "replaced", FHU::Syscalls::gettid(), GuestRip, Old,
                    New, Count);
}

fextl::shared_ptr<CodeBuffer> SharedCodeBufferManager::GetLatest(FEXCore::Core::InternalThreadState* Thread) {
  fextl::shared_ptr<CodeBuffer> Replaced;
  auto lk = GuardSignalDeferringSectionWithFallback(LatestMutex, Thread);
  if (!Latest) {
    AllocateNewLocked(InitialSize, Replaced);
  }
  return Latest;
}

fextl::shared_ptr<CodeBuffer> SharedCodeBufferManager::StartLargerCodeBuffer(FEXCore::Core::InternalThreadState* Thread, const CodeBuffer* Full) {
  fextl::shared_ptr<CodeBuffer> Replaced;
  auto lk = GuardSignalDeferringSectionWithFallback(LatestMutex, Thread);
  if (!Latest) {
    // Allocate initial CodeBuffer and return it
    return AllocateNewLocked(InitialSize, Replaced);
  }

  if (Full && Latest.get() != Full) {
    // Another thread already replaced the full buffer, so use its replacement instead of allocating a second one.
    if (LogCodeBuffers) {
      LogMan::Msg::IFmt("CodeBuffer reuse gen={} for full gen={}", Latest->Generation, Full->Generation);
    }
    return Latest;
  }

  const auto NewCodeBufferSize = std::min<size_t>(Latest->TotalAllocationSize() * 2, MaxSize);
  return AllocateNewLocked(NewCodeBufferSize, Replaced);
}

fextl::shared_ptr<CodeBuffer> SharedCodeBufferManager::StartMaximalCodeBuffer(FEXCore::Core::InternalThreadState* Thread) {
  fextl::shared_ptr<CodeBuffer> Replaced;
  auto lk = GuardSignalDeferringSectionWithFallback(LatestMutex, Thread);
  return AllocateNewLocked(MaxSize, Replaced);
}
} // namespace FEXCore::CPU
