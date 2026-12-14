// SPDX-License-Identifier: MIT
/*
$info$
tags: LinuxSyscalls|THP
desc: Background collapse of dense guest memory and JIT code into 2 MiB huge pages
$end_info$
*/
#pragma once

#include <FEXCore/Utils/Threads.h>
#include <FEXCore/fextl/memory.h>

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace FEXCore::Context {
class Context;
}

namespace FEX::HLE::VMATracking {
struct VMATracking;
}

namespace FEX::HLE {

// Collapses dense private anonymous guest memory and filled JIT code into huge pages from one low priority host thread.
class GuestTHPPromoter final {
public:
  static constexpr uint64_t ExtentSize = 2 * 1024 * 1024;
  static constexpr uint64_t PagesPerExtent = ExtentSize / 4096;

  // Reads the config.
  void Init(FEXCore::Context::Context* CTX, VMATracking::VMATracking* VMATracking);

  // Lets the next MaybeStart call start the helper; only frontends that set up host thread creation call this.
  void Arm();

  // Starts the helper thread if it is enabled and not running yet.
  void MaybeStart() {
    if (StartPending.load(std::memory_order_relaxed)) [[unlikely]] {
      Start();
    }
  }

  // Stops and joins the helper thread, then logs the summary.
  void Stop();

  // A forked child has no helper thread; forget it and start a new one lazily.
  void OnForkChild();

  // Logs the one-line summary once.
  void LogSummary();

private:
  enum class Status : uint8_t {
    Empty,
    Done,
    Sparse,
    Failed,
  };

  struct Extent {
    uint64_t Addr;
    uint64_t Key;
    uint32_t RetryTick;
    Status State;
  };

  struct Candidate {
    uint64_t Addr;
    uint64_t Key;
  };

  void Start();
  static void* ThreadEntry(void* Arg);
  void Run();
  bool WaitForStop(uint32_t Milliseconds);
  bool HasLowMemory() const;

  // Collects guest extents from the VMA tracker into Out, starting at ScanCursor.
  size_t CollectGuestCandidates(Candidate* Out, size_t Max, uint64_t& Generation);
  // Recomputes the key of one extent; returns 0 if it is no longer eligible.
  uint64_t GuestExtentKey(uint64_t Addr);
  // Returns true if the extent was collapsed or already huge; Budget counts collapse calls.
  bool TryCollapse(uint64_t Addr, uint64_t Key, bool IsCode, uint32_t& Budget);

  Extent* FindExtent(uint64_t Addr);

  FEXCore::Context::Context* CTX {};
  VMATracking::VMATracking* VMATracking {};

  bool Enabled {};
  bool Armed {};
  uint64_t MaxBytes {};
  uint32_t PeriodMs {500};
  uint32_t BudgetPerPeriod {8};
  uint32_t MinResidentPages {480};

  std::atomic<bool> StartPending {};
  std::atomic<uint32_t> StopRequested {};
  std::atomic<bool> SummaryLogged {};
  fextl::unique_ptr<FEXCore::Threads::Thread> HelperThread;

  // Helper thread state, only touched by the helper (and cleared in a forked child).
  uint32_t Tick {};
  uint32_t BackoffUntilTick {};
  uint64_t ScanCursor {};
  uint32_t ConsecutiveInvalid {};
  static constexpr size_t TableSize = 16384;
  Extent Extents[TableSize] {};

  // Statistics, read by LogSummary.
  std::atomic<uint64_t> GuestBytes {};
  std::atomic<uint64_t> CodeBytes {};
  std::atomic<uint64_t> Collapses {};
  std::atomic<uint64_t> Failures {};
  std::atomic<uint64_t> Rechecks {};
  std::atomic<uint64_t> CollapseNsTotal {};
  std::atomic<uint64_t> CollapseNsMax {};
};

} // namespace FEX::HLE
