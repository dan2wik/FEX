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
  fextl::shared_ptr<CodeBuffer> GetLatest();

  // Allocate a new CodeBuffer with geometric growth up to an internal maximum.
  // Subsequent calls to GetLatest will point to the returned buffer.
  fextl::shared_ptr<CodeBuffer> StartLargerCodeBuffer();

  // Allocate a new CodeBuffer with maximum internal size.
  // Subsequent calls to GetLatest will point to the returned buffer.
  fextl::shared_ptr<CodeBuffer> StartMaximalCodeBuffer();

  virtual void OnCodeBufferAllocated(const std::shared_ptr<CodeBuffer>&) {};

  // Largest number of bytes one placement may request; a larger unit can never fit.
  size_t MaxUsableSize() const;

  // Returns true when the debug option FEX_FORCEFLUSHEVERYN asks for a new buffer before this placement.
  bool ShouldForceFlush() {
    return ForceFlushEveryN && (PlacementCount.fetch_add(1, std::memory_order_relaxed) + 1) % ForceFlushEveryN == 0;
  }

protected:
  // Debug options read from the environment only, so the disk cache config hash does not change.
  size_t InitialCodeSize;
  size_t MaxCodeSize;
  uint64_t ForceFlushEveryN {};
  std::atomic<uint64_t> PlacementCount {};
  std::atomic<uint64_t> GenerationCounter {};

private:
  fextl::shared_ptr<CodeBuffer> Latest;

  fextl::shared_ptr<CodeBuffer> AllocateNew(size_t Size);

  bool NameJITBuffers {true};
};
} // namespace FEXCore::CPU
