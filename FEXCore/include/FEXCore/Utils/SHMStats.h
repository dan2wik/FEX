// SPDX-License-Identifier: MIT
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>

#ifdef ARCHITECTURE_x86_64
#include <x86intrin.h>
#endif

namespace FEXCore::SHMStats {
#ifdef ARCHITECTURE_arm64
/**
 * @brief Get the raw cycle counter with synchronizing isb.
 *
 * `CNTVCTSS_EL0` also does the same thing, but requires the FEAT_ECV feature.
 */
static inline uint64_t GetCycleCounter() {
  uint64_t Result {};
  __asm volatile(R"(
      isb;
      mrs %[Res], CNTVCT_EL0;
    )"
                 : [Res] "=r"(Result));
  return Result;
}
#else
static inline uint64_t GetCycleCounter() {
  unsigned dummy;
  uint64_t tsc = __rdtscp(&dummy);
  return tsc;
}
#endif
// FEXCore live-stats
constexpr uint8_t STATS_VERSION = 2;
enum class AppType : uint8_t {
  LINUX_32,
  LINUX_64,
  WIN_ARM64EC,
  WIN_WOW64,
};

// Only append new members to the end of {ThreadStatsHeader, ThreadStats} to allow old tools time to support new information.
// FEX isn't guaranteeing /not/ breaking compatibility with versions, but trying to not cause too much churn.
struct ThreadStatsHeader {
  uint8_t Version;
  AppType app_type;
  uint16_t ThreadStatsSize;
  char fex_version[48];
  std::atomic<uint32_t> Head;
  std::atomic<uint32_t> Size;
  uint32_t Pad;
};

struct ThreadStats {
  std::atomic<uint32_t> Next;
  std::atomic<uint32_t> TID;

  // Accumulated time (In unscaled CPU cycles!)
  uint64_t AccumulatedJITTime;
  uint64_t AccumulatedSignalTime;

  // Accumulated event counts
  uint64_t AccumulatedSIGBUSCount;
  uint64_t AccumulatedSMCCount;
  uint64_t AccumulatedFloatFallbackCount;

  uint64_t AccumulatedCacheMissCount;
  uint64_t AccumulatedCacheReadLockTime;
  uint64_t AccumulatedCacheWriteLockTime;

  uint64_t AccumulatedJITCount;

  uint64_t AccumulatedDiskCacheHitCount;
  uint64_t AccumulatedDiskCacheMissCount;
  uint64_t AccumulatedDiskCacheLookupTime;

  // Guest code-range invalidations (mmap/munmap/mprotect/ptrace pokes ...): calls, cycles spent in them (including the
  // wait for the invalidation lock), and call-return shadow stacks that had to be dropped because of them.
  uint64_t AccumulatedInvalidationCount;
  uint64_t AccumulatedInvalidationTime;
  uint64_t AccumulatedCallRetFlushCount;

  // Code buffer and lookup diagnostics, per thread, where the two gauges hold the latest value.
  // Lookup calls by caller: CompileBlock entry, block linker, and the race re-check inside a compile.
  uint64_t AccumulatedDispatchMissCount;
  uint64_t AccumulatedLinkLookupCount;
  uint64_t AccumulatedLinkCompileCount;
  uint64_t AccumulatedCompileRecheckCount;
  // L3 hits of the CompileBlock lookups (not the linker): blocks in L1 before (refetch) and blocks with no code pages (unknown).
  uint64_t AccumulatedL3HitCount;
  uint64_t AccumulatedL1RefetchCount;
  uint64_t AccumulatedL1NoPagesCount;
  // Cycles of real compiles, of contended CodeInvalidationMutex waits in CompileBlock, and of the block linker.
  uint64_t AccumulatedCompileTime;
  uint64_t AccumulatedInvalidationMutexWaitTime;
  uint64_t AccumulatedLinkTime;
  // Code buffer replacements started by this thread, and lazy moves to a buffer another thread started.
  uint64_t AccumulatedCodeBufferFullCount;
  uint64_t AccumulatedCodeBufferSwitchCount;
  // Gauge: generation of the code buffer this thread used at its last lookup miss.
  uint64_t CodeBufferGeneration;
  // Bytes placed in the code buffer from the hot and the cold end (compiles and disk cache loads).
  uint64_t AccumulatedCodeBytesHot;
  uint64_t AccumulatedCodeBytesCold;
  uint64_t AccumulatedL1WipeCount;
  uint64_t AccumulatedL1GrowCount;
  uint64_t AccumulatedL1ShrinkCount;
  // Gauge: L1 lookup cache entries at the last lookup miss.
  uint64_t L1Entries;
  // Compiles of a guest entry that was compiled before (only with FEX_TRACKRECOMPILES=1).
  uint64_t AccumulatedRecompiledCount;
  // Invalidations that removed translated code, in total and by cause.
  uint64_t AccumulatedInvalidationWithCodeCount;
  uint64_t AccumulatedInvalidationMapCount;
  uint64_t AccumulatedInvalidationUnmapCount;
  uint64_t AccumulatedInvalidationProtectCount;
  uint64_t AccumulatedHostSignalCount;
  uint64_t AccumulatedGuestSignalCount;
  uint64_t AccumulatedTrapCount;
  // Disk cache stores dropped because the cache file is full or the lookup bucket is full, not policy rejects.
  uint64_t AccumulatedDiskCacheStoreDropCount;
  // L3 hits of the block linker lookups, and how many of them were blocks this thread had in L1 before.
  uint64_t AccumulatedLinkL3HitCount;
  uint64_t AccumulatedLinkL1RefetchCount;
};

// Ensure 16-byte alignment to take advantage of ARM single-copy atomicity.
static_assert(sizeof(ThreadStats) % 16 == 0, "Needs to be 16-byte aligned!");
static_assert(sizeof(ThreadStats) == 368, "Update the fexstats.py field list when the layout changes");

template<typename T, size_t FlatOffset = 0>
class AccumulationBlock final {
public:
  AccumulationBlock(T* Stat)
    : Begin {Stat ? GetCycleCounter() : 0}
    , Stat {Stat} {}

  ~AccumulationBlock() {
    if (Stat) {
      const auto Duration = GetCycleCounter() - Begin + FlatOffset;
      auto ref = std::atomic_ref<T>(*Stat);
      ref.fetch_add(Duration, std::memory_order_relaxed);
    }
  }

private:
  uint64_t Begin;
  T* Stat;
};
#define UniqueScopeName2(name, line) name##line
#define UniqueScopeName(name, line) UniqueScopeName2(name, line)

#define FEXCORE_PROFILE_ACCUMULATION(ThreadState, Stat)                                                                          \
  FEXCore::SHMStats::AccumulationBlock<decltype(ThreadState->ThreadStats->Stat)> UniqueScopeName(ScopedAccumulation_, __LINE__)( \
    ThreadState->ThreadStats ? &ThreadState->ThreadStats->Stat : nullptr);
#define FEXCORE_PROFILE_INSTANT_INCREMENT(ThreadState, Stat, value) \
  do {                                                              \
    if (ThreadState->ThreadStats) {                                 \
      ThreadState->ThreadStats->Stat += value;                      \
    }                                                               \
  } while (0)

} // namespace FEXCore::SHMStats
