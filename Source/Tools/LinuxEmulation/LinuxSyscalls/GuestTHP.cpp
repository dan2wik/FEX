// SPDX-License-Identifier: MIT
#include "LinuxSyscalls/GuestTHP.h"
#include "LinuxSyscalls/SyscallsVMATracking.h"

#include <FEXCore/Config/Config.h>
#include <FEXCore/Core/Context.h>
#include <FEXCore/Utils/AllocatorHooks.h>
#include <FEXCore/Utils/LogManager.h>
#include <FEXCore/Utils/MathUtils.h>

#include <algorithm>
#include <cerrno>
#include <ctime>
#include <linux/futex.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/sysinfo.h>
#include <unistd.h>
#include <utility>

#ifndef MADV_COLLAPSE
#define MADV_COLLAPSE 25
#endif

namespace FEX::HLE {
namespace {
  constexpr size_t MaxCandidates = 64;
  constexpr size_t MaxVisitsPerScan = 2048;
  constexpr size_t MaxCodeRanges = 32;
  constexpr uint32_t RecheckTicks = 120;
  constexpr uint32_t SparseRetryTicks = 4;
  constexpr uint32_t InvalidRetryTicks = 256;
  constexpr uint32_t NoMemoryRetryTicks = 16;
  constexpr uint32_t SlowCollapseBackoffTicks = 10;
  constexpr uint64_t SlowCollapseNs = 20'000'000;
  constexpr uint64_t LowMemoryBytes = 64ULL << 20;
  constexpr uint32_t MaxInvalidBeforeDisable = 64;

  uint64_t NowNs() {
    timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1'000'000'000ULL + ts.tv_nsec;
  }

  bool IsEligible(const VMATracking::VMAEntry& Entry) {
    // Only private anonymous data: files, shared memory, stacks and anything executable (which may hold SMC protected pages) are skipped.
    return !Entry.Resource && !Entry.Flags.Shared && !Entry.Flags.Stack && Entry.Prot.Readable && !Entry.Prot.Executable;
  }

  // Returns a nonzero key for an extent fully covered by contiguous eligible entries of one protection, else 0.
  uint64_t ExtentKeyLocked(const VMATracking::VMATracking& Tracking, uint64_t Addr) {
    auto It = Tracking.FindVMAEntry(Addr);
    if (It == Tracking.VMAs.end()) {
      return 0;
    }
    const auto Prot = It->second.Prot.All;
    const uint64_t End = Addr + GuestTHPPromoter::ExtentSize;
    uint64_t Pos = Addr;
    uint64_t Key = 0x9E3779B97F4A7C15ULL;
    while (Pos < End) {
      if (It == Tracking.VMAs.end() || It->first > Pos || !IsEligible(It->second) || It->second.Prot.All != Prot) {
        return 0;
      }
      Key = (Key ^ It->second.Serial) * 0xFF51AFD7ED558CCDULL;
      Pos = It->first + It->second.Length;
      ++It;
    }
    return Key | 1;
  }
} // namespace

void GuestTHPPromoter::Init(FEXCore::Context::Context* CTX, VMATracking::VMATracking* VMATracking) {
  FEX_CONFIG_OPT(GuestTHP, GUESTTHP);
  FEX_CONFIG_OPT(GuestTHPMaxMB, GUESTTHPMAXMB);
  FEX_CONFIG_OPT(GuestTHPPeriodMs, GUESTTHPPERIODMS);
  FEX_CONFIG_OPT(GuestTHPBudget, GUESTTHPBUDGET);
  this->CTX = CTX;
  this->VMATracking = VMATracking;
  Enabled = GuestTHP() != 0 && GuestTHPBudget() != 0;
  MaxBytes = static_cast<uint64_t>(GuestTHPMaxMB()) << 20;
  PeriodMs = std::max<uint32_t>(GuestTHPPeriodMs(), 10);
  BudgetPerPeriod = GuestTHPBudget();
}

void GuestTHPPromoter::Arm() {
  Armed = Enabled;
  StartPending.store(Armed);
}

void GuestTHPPromoter::Start() {
  if (!StartPending.exchange(false)) {
    return;
  }
  StopRequested.store(0);
  // Internal blocks every signal in the new thread and LowPriority sets nice 19.
  HelperThread = FEXCore::Threads::Thread::Create(ThreadEntry, this, {.LowPriority = true, .Internal = true});
}

void GuestTHPPromoter::Stop() {
  StartPending.store(false);
  if (HelperThread) {
    StopRequested.store(1);
    syscall(SYS_futex, &StopRequested, FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
    if (HelperThread->joinable()) {
      HelperThread->join(nullptr);
    }
    HelperThread.reset();
  }
  LogSummary();
}

void GuestTHPPromoter::OnForkChild() {
  // The helper thread does not exist in the child, so its object is leaked and its table may be half written.
  (void)HelperThread.release();
  std::fill(std::begin(Extents), std::end(Extents), Extent {});
  Tick = 0;
  BackoffUntilTick = 0;
  ScanCursor = 0;
  ConsecutiveInvalid = 0;
  GuestBytes = 0;
  CodeBytes = 0;
  Collapses = 0;
  Failures = 0;
  Rechecks = 0;
  CollapseNsTotal = 0;
  CollapseNsMax = 0;
  SummaryLogged = false;
  StopRequested.store(0);
  StartPending.store(Armed);
}

void GuestTHPPromoter::LogSummary() {
  const uint64_t N = Collapses.load();
  if (!Enabled || (N == 0 && Failures.load() == 0) || SummaryLogged.exchange(true)) {
    return;
  }
  LogMan::Msg::IFmt("GuestTHP: {} MiB guest and {} MiB code huge, {} collapses, {} failed, {} rechecked, collapse mean {} us max {} us",
                    GuestBytes.load() >> 20, CodeBytes.load() >> 20, N, Failures.load(), Rechecks.load(),
                    N ? CollapseNsTotal.load() / N / 1000 : 0, CollapseNsMax.load() / 1000);
}

#ifdef ARCHITECTURE_x86_64
// The x86 host thread trampoline enters with a misaligned stack, so realign it for SSE spills.
__attribute__((force_align_arg_pointer))
#endif
void* GuestTHPPromoter::ThreadEntry(void* Arg) {
  static_cast<GuestTHPPromoter*>(Arg)->Run();
  return nullptr;
}

bool GuestTHPPromoter::WaitForStop(uint32_t Milliseconds) {
  timespec Timeout {Milliseconds / 1000, static_cast<long>(Milliseconds % 1000) * 1'000'000L};
  syscall(SYS_futex, &StopRequested, FUTEX_WAIT_PRIVATE, 0, &Timeout, nullptr, 0);
  return StopRequested.load() != 0;
}

bool GuestTHPPromoter::HasLowMemory() const {
  struct sysinfo Info {};
  if (sysinfo(&Info) != 0) {
    return false;
  }
  return (static_cast<uint64_t>(Info.freeram) + Info.bufferram) * Info.mem_unit < LowMemoryBytes;
}

GuestTHPPromoter::Extent* GuestTHPPromoter::FindExtent(uint64_t Addr) {
  const size_t Home = static_cast<size_t>(((Addr >> 21) * 0x9E3779B97F4A7C15ULL) >> 40) & (TableSize - 1);
  for (size_t i = 0; i < 32; ++i) {
    auto& Slot = Extents[(Home + i) & (TableSize - 1)];
    if (Slot.Addr == Addr) {
      return &Slot;
    }
    if (Slot.Addr == 0) {
      Slot = Extent {.Addr = Addr};
      return &Slot;
    }
  }
  // The table is full around this address, so the home slot is recycled.
  Extents[Home] = Extent {.Addr = Addr};
  return &Extents[Home];
}

size_t GuestTHPPromoter::CollectGuestCandidates(Candidate* Out, size_t Max, uint64_t& Generation) {
  size_t Count = 0;
  size_t Visits = 0;
  VMATracking->Mutex.lock_shared();
  Generation = VMATracking->Generation.load(std::memory_order_acquire);

  auto& VMAs = VMATracking->VMAs;
  auto It = VMAs.upper_bound(ScanCursor);
  if (It != VMAs.begin()) {
    auto Prev = std::prev(It);
    if (Prev->first + Prev->second.Length > ScanCursor) {
      It = Prev;
    }
  }

  for (; It != VMAs.end() && Visits < MaxVisitsPerScan; ++It, ++Visits) {
    const uint64_t EntryEnd = It->first + It->second.Length;
    if (IsEligible(It->second)) {
      // Every extent is looked at once, from the entry that contains its first byte.
      for (uint64_t Addr = FEXCore::AlignUp(std::max(It->first, ScanCursor), ExtentSize); Addr < EntryEnd; Addr += ExtentSize) {
        if (Count == Max || ++Visits >= MaxVisitsPerScan) {
          ScanCursor = Addr;
          VMATracking->Mutex.unlock_shared();
          return Count;
        }
        if (const auto Key = ExtentKeyLocked(*VMATracking, Addr)) {
          // Extents that are done or waiting for a retry do not take a candidate slot.
          const auto* E = FindExtent(Addr);
          if (E->Key == Key && E->State != Status::Empty && Tick < E->RetryTick) {
            continue;
          }
          Out[Count++] = {Addr, Key};
        }
      }
    }
    ScanCursor = EntryEnd;
  }
  if (It == VMAs.end()) {
    // Wrap around for the next pass.
    ScanCursor = 0;
  }
  VMATracking->Mutex.unlock_shared();
  return Count;
}

uint64_t GuestTHPPromoter::GuestExtentKey(uint64_t Addr) {
  VMATracking->Mutex.lock_shared();
  const auto Key = ExtentKeyLocked(*VMATracking, Addr);
  VMATracking->Mutex.unlock_shared();
  return Key;
}

bool GuestTHPPromoter::TryCollapse(uint64_t Addr, uint64_t Key, bool IsCode, uint32_t& Budget) {
  auto* E = FindExtent(Addr);
  const bool Known = E->Key == Key && E->State != Status::Empty;
  if (Known && Tick < E->RetryTick) {
    return E->State == Status::Done;
  }
  const bool Recheck = Known && E->State == Status::Done;
  if (!Recheck && GuestBytes.load(std::memory_order_relaxed) + CodeBytes.load(std::memory_order_relaxed) >= MaxBytes) {
    return false;
  }

  // Sparse extents are skipped, so a collapse adds at most a few pages and never pulls pages back from swap.
  unsigned char Vec[PagesPerExtent];
  E->Key = Key;
  if (mincore(reinterpret_cast<void*>(Addr), ExtentSize, Vec) != 0) {
    E->State = Status::Failed;
    E->RetryTick = Tick + NoMemoryRetryTicks;
    return false;
  }
  uint32_t Resident = 0;
  for (auto V : Vec) {
    Resident += V & 1;
  }
  if (Resident < MinResidentPages) {
    E->State = Status::Sparse;
    E->RetryTick = Tick + SparseRetryTicks;
    return false;
  }

  --Budget;
  const uint64_t Start = NowNs();
  const int Result = madvise(reinterpret_cast<void*>(Addr), ExtentSize, MADV_COLLAPSE);
  const uint64_t Elapsed = NowNs() - Start;
  const int Error = errno;

  if (Result == 0) {
    E->State = Status::Done;
    E->RetryTick = Tick + RecheckTicks;
    ConsecutiveInvalid = 0;
    if (Recheck) {
      Rechecks.fetch_add(1, std::memory_order_relaxed);
    } else {
      (IsCode ? CodeBytes : GuestBytes).fetch_add(ExtentSize, std::memory_order_relaxed);
      Collapses.fetch_add(1, std::memory_order_relaxed);
      CollapseNsTotal.fetch_add(Elapsed, std::memory_order_relaxed);
      if (Elapsed > CollapseNsMax.load(std::memory_order_relaxed)) {
        CollapseNsMax.store(Elapsed, std::memory_order_relaxed);
      }
    }
    if (Elapsed > SlowCollapseNs) {
      // A slow collapse means compaction trouble or a starved helper, so pause for a while.
      BackoffUntilTick = Tick + SlowCollapseBackoffTicks;
      Budget = 0;
    }
    return true;
  }

  Failures.fetch_add(1, std::memory_order_relaxed);
  E->State = Status::Failed;
  if (Error == EAGAIN || Error == ENOMEM) {
    // No free huge page right now, so stop for this period.
    E->RetryTick = Tick + NoMemoryRetryTicks;
    Budget = 0;
  } else {
    E->RetryTick = Tick + InvalidRetryTicks;
    if (Error == EINVAL) {
      ++ConsecutiveInvalid;
    }
  }
  return false;
}

void GuestTHPPromoter::Run() {
  FEXCore::Allocator::InitializeThread();
  prctl(PR_SET_NAME, "FEX:THP", 0, 0, 0);

  Candidate Candidates[MaxCandidates];
  std::pair<uintptr_t, size_t> CodeRanges[MaxCodeRanges];

  while (!WaitForStop(PeriodMs)) {
    ++Tick;
    if (Tick < BackoffUntilTick || HasLowMemory()) {
      continue;
    }

    uint32_t Budget = BudgetPerPeriod;

    uint64_t Generation {};
    const size_t Count = CollectGuestCandidates(Candidates, MaxCandidates, Generation);
    for (size_t i = 0; i < Count && Budget; ++i) {
      auto& C = Candidates[i];
      const auto Current = VMATracking->Generation.load(std::memory_order_acquire);
      if (Current != Generation) {
        // The guest changed its mappings since the scan, so the extent is checked again.
        Generation = Current;
        if (GuestExtentKey(C.Addr) != C.Key) {
          continue;
        }
      }
      TryCollapse(C.Addr, C.Key, false, Budget);
    }

    const size_t NumRanges = Budget ? CTX->GetCodeBufferRanges(CodeRanges, MaxCodeRanges) : 0;
    for (size_t r = 0; r < NumRanges && Budget; ++r) {
      const auto [Base, Size] = CodeRanges[r];
      const uint64_t Key = (Base ^ (static_cast<uint64_t>(Size) << 20)) | 1;
      for (uint64_t Addr = FEXCore::AlignUp(Base, ExtentSize); Addr + ExtentSize <= Base + Size && Budget; Addr += ExtentSize) {
        TryCollapse(Addr, Key, true, Budget);
      }
    }

    if (ConsecutiveInvalid >= MaxInvalidBeforeDisable && Collapses.load() == 0) {
      // The kernel refuses every collapse (no THP support), so the helper stops.
      LogMan::Msg::IFmt("GuestTHP: MADV_COLLAPSE is not supported, stopping");
      return;
    }
  }
}

} // namespace FEX::HLE
