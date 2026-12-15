// SPDX-License-Identifier: MIT
/*
$info$
category: code buffer ~ Thread shared code buffer management
tags: backend|shared
$end_info$
*/
#pragma once

#include <FEXCore/fextl/memory.h>
#include <FEXCore/Utils/MathUtils.h>
#include <FEXCore/Utils/SignalScopeGuards.h>
#include <FEXCore/Utils/TypeDefines.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace FEXCore {
struct GuestToHostMap;
}

namespace FEXCore::CPU {
struct CodeBuffer {
  fextl::unique_ptr<GuestToHostMap> LookupCache;

  // Allocation order of this buffer in the process, starting at 1.
  uint64_t Generation {};

  CodeBuffer(size_t Size, bool ShouldBeNamed);
  CodeBuffer(const CodeBuffer&) = delete;
  CodeBuffer& operator=(const CodeBuffer&) = delete;
  CodeBuffer(CodeBuffer&& oth) = delete;
  CodeBuffer& operator=(CodeBuffer&&) = delete;

  ~CodeBuffer();

  // Atomically allocate a fixed size buffer out of the current allocated codebuffer.
  // Lockless because it's just a linear allocator.
  // Hot code grows up from the start of the buffer, cold data grows down from its end, and the buffer is full when they meet.
  struct CodeBufferAllocation {
    const uint8_t* BufferBase;
    uint8_t* BufferAllocationOffset;
    // Allocation from the cold end, or nullptr if no cold bytes were requested.
    uint8_t* ColdAllocationOffset;
  };

  CodeBufferAllocation AtomicAllocateBuffer(size_t Size, size_t ColdSize = 0) {
    Size = FEXCore::AlignUp(Size, 16);
    ColdSize = FEXCore::AlignUp(ColdSize, 16);

    auto Expected = Cursors.load(std::memory_order_relaxed);
    uint64_t Desired;
    do {
      const uint64_t Low = Expected & 0xFFFF'FFFFULL;
      const uint64_t High = Expected >> 32;
      if (Low + Size + ColdSize > High) {
        // Couldn't fit.
        return {};
      }
      Desired = (Low + Size) | ((High - ColdSize) << 32);
    } while (!Cursors.compare_exchange_weak(Expected, Desired));

    // Managed to fit.
    const uint64_t Low = Expected & 0xFFFF'FFFFULL;
    const uint64_t NewHigh = Desired >> 32;
    return {
      .BufferBase = Ptr,
      .BufferAllocationOffset = Ptr + Low,
      .ColdAllocationOffset = ColdSize ? Ptr + NewHigh : nullptr,
    };
  }

  // Returns the total number of bytes available for storing code
  size_t UsableSize() const {
    return UsableBytes;
  }

  // Returns the requested size of the buffer, which is used to size the next buffer.
  size_t TotalAllocationSize() const {
    return AllocatedSize;
  }

  // Returns the num of bytes currently allocated from the allocator.
  // Cold allocations from the end of the buffer are not included.
  size_t AllocatedSpaceUsed() const {
    return Cursors.load() & 0xFFFF'FFFFULL;
  }

  // Trivially reset the allocator.
  void Reset() {
    Cursors = InitialCursors();
  }

  // Returns the base of the buffer.
  uint8_t* GetBufferBase() const {
    return Ptr;
  }

private:
  uint8_t* Ptr;
  size_t AllocatedSize; // requested size; see UsableSize()
  size_t UsableBytes;
  size_t MappedBytes; // usable bytes plus the guard page

  // Code buffer allocation information: the hot cursor offset in the low 32 bits and the cold cursor offset in the high 32 bits.
  std::atomic<uint64_t> Cursors {};

  uint64_t InitialCursors() const {
    return static_cast<uint64_t>(UsableSize()) << 32;
  }
};

// Maps Size bytes plus a trailing PROT_NONE guard page at a 2 MiB aligned base, so every 2 MiB extent can be a huge page.
void* AllocateHugeAlignedCode(size_t Size, int Prot);
void FreeHugeAlignedCode(void* Ptr, size_t Size);

// Lock-free list of live code ranges, read by the frontend's huge page helper.
void RegisterCodeRange(uintptr_t Base, size_t Size);
void UnregisterCodeRange(uintptr_t Base);
size_t GetCodeRanges(std::pair<uintptr_t, size_t>* Ranges, size_t MaxRanges);

/**
 * A manager that coordinates access to the CodeBuffer used for compiling new code across threads.
 *
 * The CodeBuffer is managed as a partially persistent data structure:
 * - Exactly one CodeBuffer is now designated as "active", which means data can be appended to it
 * - Lossy modifications to the active CodeBuffer will not invalidate any data in use by other threads (which is what enables save CodeBuffer sharing across threads)
 * - Instead, such lossy modifications trigger a new "version" of the data in the modifying thread. Old versions of the CodeBuffer persist as read-only data for use by the other threads.
 * - The other threads can update their version of the CodeBuffer. This will decrease the reference count and eventually trigger deallocation of the old version
 */
class SharedCodeBufferManager {
public:
  SharedCodeBufferManager();
  virtual ~SharedCodeBufferManager() = default;

  // Get the CodeBuffer that was most recently allocated.
  // This is the only CodeBuffer that data may be written to.
  // Thread is the calling thread, a thread that runs no guest code (the code cache validation thread), or nullptr.
  // Signals are deferred on Thread while the lock is held, or masked when Thread is nullptr.
  fextl::shared_ptr<CodeBuffer> GetLatest(FEXCore::Core::InternalThreadState* Thread);

  // Replace the full buffer Full with a new CodeBuffer with geometric growth up to an internal maximum.
  // If another thread already replaced Full, the current latest buffer is returned and nothing is allocated.
  // Subsequent calls to GetLatest will point to the returned buffer.
  fextl::shared_ptr<CodeBuffer> StartLargerCodeBuffer(FEXCore::Core::InternalThreadState* Thread, const CodeBuffer* Full);

  // Allocate a new CodeBuffer with maximum internal size.
  // Subsequent calls to GetLatest will point to the returned buffer.
  fextl::shared_ptr<CodeBuffer> StartMaximalCodeBuffer(FEXCore::Core::InternalThreadState* Thread);

  // Lock-free check whether Buffer is still the latest buffer.
  bool IsLatest(const CodeBuffer& Buffer) const {
    return Buffer.Generation == LatestGeneration.load(std::memory_order_acquire);
  }

  // Number of buffers allocated so far, which is also the generation of the latest buffer.
  uint64_t GetAllocationCount() const {
    return AllocationCount.load(std::memory_order_relaxed);
  }

#ifndef _WIN32
  // Fork handling for the manager lock; called with CodeInvalidationMutex held and before the allocator lock.
  void LockManagerBeforeFork() {
    LatestMutex.lock();
  }
  void UnlockManagerAfterFork(bool Child) {
    if (Child) {
      LatestMutex.StealAndDropActiveLocks();
    } else {
      LatestMutex.unlock();
    }
  }
#endif

  virtual void OnCodeBufferAllocated(const std::shared_ptr<CodeBuffer>&) {};

  // Usable bytes of a buffer of the largest size; a unit bigger than this can never be placed.
  size_t GetMaxCodeBufferUsableSize() const {
#ifdef _WIN32
    return MaxSize - FEXCore::Utils::FEX_PAGE_SIZE;
#else
    return MaxSize;
#endif
  }

  // Returns true when the debug option FEX_FORCEFLUSHEVERYN asks for a new buffer before this placement, counted over all threads.
  bool ShouldForceFlush() {
    return GlobalForceFlushEveryN && (PlacementCount.fetch_add(1, std::memory_order_relaxed) + 1) % GlobalForceFlushEveryN == 0;
  }

  // Test delay in microseconds after a thread finds its buffer full, from FEX_CODEBUFFERFULLDELAYUS.
  uint32_t GetFullDelayUs() const {
    return FullDelayUs;
  }

  // True when FEX_CODEBUFFERLOG asks for a log line per buffer allocation and per full buffer.
  bool ShouldLogCodeBuffers() const {
    return LogCodeBuffers;
  }

  // Counts an exit link whose target was erased (Erased) or replaced by another compile of the same entry since the lookup.
  void NoteExitLinkRecheck(bool Erased, uint64_t GuestRip, uint64_t Old, uint64_t New) {
    const auto Count = (Erased ? ExitLinkErased : ExitLinkReplaced).fetch_add(1, std::memory_order_relaxed) + 1;
    if (LogCodeBuffers) {
      LogExitLinkRecheck(Erased, GuestRip, Old, New, Count);
    }
  }

  uint64_t GetExitLinkErasedCount() const {
    return ExitLinkErased.load(std::memory_order_relaxed);
  }
  uint64_t GetExitLinkReplacedCount() const {
    return ExitLinkReplaced.load(std::memory_order_relaxed);
  }

  // Test setting FEX_CODEBUFFERFORCEFLUSHEVERYN: every Nth placement of a thread starts a new buffer, 0 = off.
  uint32_t GetForceFlushEveryN() const {
    return ForceFlushEveryN;
  }

private:
  // Guards Latest; lock order is lookup cache map lock, then this lock.
  FEXCore::ForkableUniqueMutex LatestMutex;
  fextl::shared_ptr<CodeBuffer> Latest;
  std::atomic<uint64_t> LatestGeneration {};

  // Must be called with LatestMutex held; the replaced buffer is moved to Replaced so it is freed after the unlock.
  fextl::shared_ptr<CodeBuffer> AllocateNewLocked(size_t Size, fextl::shared_ptr<CodeBuffer>& Replaced);

  bool NameJITBuffers {true};

  size_t InitialSize;
  size_t MaxSize;
  uint32_t FullDelayUs {};
  uint32_t ForceFlushEveryN {};
  uint64_t GlobalForceFlushEveryN {};
  std::atomic<uint64_t> PlacementCount {};
  bool LogCodeBuffers {};
  std::atomic<uint64_t> AllocationCount {};
  std::atomic<uint64_t> ExitLinkErased {};
  std::atomic<uint64_t> ExitLinkReplaced {};

  void LogExitLinkRecheck(bool Erased, uint64_t GuestRip, uint64_t Old, uint64_t New, uint64_t Count);
};
} // namespace FEXCore::CPU
