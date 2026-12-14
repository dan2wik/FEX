// SPDX-License-Identifier: MIT
#include <catch2/catch_all.hpp>

#include "Interface/Core/SharedCodeBufferManager.h"

#include <FEXCore/Config/Config.h>

#include <algorithm>
#include <atomic>
#include <barrier>
#include <cstdlib>
#include <mutex>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {
// Set by OnCodeBufferAllocated, which runs on the allocating thread.
thread_local bool AllocatedHere = false;

class TestManager final : public FEXCore::CPU::SharedCodeBufferManager {
public:
  void OnCodeBufferAllocated(const std::shared_ptr<FEXCore::CPU::CodeBuffer>&) override {
    AllocatedHere = true;
  }
};

// Small buffers keep the many allocations of these tests cheap.
TestManager& MakeManager() {
  static bool ConfigReady = [] {
    FEXCore::Config::Initialize();
    FEXCore::Config::Load();
    return true;
  }();
  (void)ConfigReady;
  setenv("FEX_CODEBUFFERMAXMB", "2", 1);
  return *new TestManager();
}
} // namespace

TEST_CASE("Single thread: a stale full buffer reuses the replacement") {
  auto& M = MakeManager();
  auto First = M.GetLatest(nullptr);
  CHECK(First->Generation == 1);
  CHECK(M.IsLatest(*First));

  auto Second = M.StartLargerCodeBuffer(nullptr, First.get());
  CHECK(Second->Generation == 2);
  CHECK(!M.IsLatest(*First));
  CHECK(M.IsLatest(*Second));

  // A second report of the same full buffer must not allocate again.
  auto Again = M.StartLargerCodeBuffer(nullptr, First.get());
  CHECK(Again == Second);
  CHECK(M.GetAllocationCount() == 2);
}

TEST_CASE("Eight threads report the same full buffer at once") {
  auto& M = MakeManager();
  constexpr int Threads = 8;
  constexpr int Rounds = 200;
  std::barrier Sync(Threads);
  std::vector<uint64_t> Got(Threads * Rounds);

  std::vector<std::thread> Workers;
  for (int t = 0; t < Threads; ++t) {
    Workers.emplace_back([&, t] {
      for (int r = 0; r < Rounds; ++r) {
        auto Full = M.GetLatest(nullptr);
        Sync.arrive_and_wait();
        auto New = M.StartLargerCodeBuffer(nullptr, Full.get());
        Got[r * Threads + t] = New->Generation - Full->Generation;
        Sync.arrive_and_wait();
      }
    });
  }
  for (auto& W : Workers) {
    W.join();
  }

  // Every round replaced the buffer exactly once, so every thread got the next generation.
  CHECK(M.GetAllocationCount() == 1 + Rounds);
  CHECK(std::all_of(Got.begin(), Got.end(), [](uint64_t d) { return d == 1; }));
}

TEST_CASE("Random concurrent replacement never allocates twice for one full buffer") {
  auto& M = MakeManager();
  constexpr int Threads = 8;
  constexpr int Iterations = 3000;
  std::mutex Lock;
  std::vector<uint64_t> AllocatedFor;
  std::atomic<int> NotNewer {0};

  std::vector<std::thread> Workers;
  for (int t = 0; t < Threads; ++t) {
    Workers.emplace_back([&, t] {
      uint32_t Seed = 12345 + t;
      auto Current = M.GetLatest(nullptr);
      for (int i = 0; i < Iterations; ++i) {
        Seed = Seed * 1103515245 + 12345;
        if ((Seed >> 16) % 4 == 0) {
          AllocatedHere = false;
          auto New = M.StartLargerCodeBuffer(nullptr, Current.get());
          if (New->Generation <= Current->Generation) {
            ++NotNewer;
          }
          if (AllocatedHere) {
            std::scoped_lock lk {Lock};
            AllocatedFor.push_back(Current->Generation);
          }
          Current = New;
        } else if (!M.IsLatest(*Current)) {
          Current = M.GetLatest(nullptr);
        }
      }
    });
  }
  for (auto& W : Workers) {
    W.join();
  }

  CHECK(NotNewer == 0);
  // Generation g + 1 must have been allocated for full generation g, and only once.
  std::sort(AllocatedFor.begin(), AllocatedFor.end());
  CHECK(AllocatedFor.size() + 1 == M.GetAllocationCount());
  for (size_t i = 0; i < AllocatedFor.size(); ++i) {
    CHECK(AllocatedFor[i] == i + 1);
  }
}

TEST_CASE("Fork while other threads replace buffers") {
  auto& M = MakeManager();
  std::atomic<bool> Stop {false};
  std::vector<std::thread> Workers;
  for (int t = 0; t < 4; ++t) {
    Workers.emplace_back([&] {
      while (!Stop.load()) {
        auto Current = M.GetLatest(nullptr);
        M.StartLargerCodeBuffer(nullptr, Current.get());
      }
    });
  }

  int Bad = 0;
  for (int f = 0; f < 50; ++f) {
    M.LockManagerBeforeFork();
    const pid_t Pid = fork();
    if (Pid == 0) {
      M.UnlockManagerAfterFork(true);
      // The child must be able to take the lock and allocate.
      auto Current = M.GetLatest(nullptr);
      auto New = M.StartLargerCodeBuffer(nullptr, Current.get());
      _exit(New->Generation == Current->Generation + 1 ? 0 : 3);
    }
    M.UnlockManagerAfterFork(false);
    int Status = 0;
    if (Pid < 0 || waitpid(Pid, &Status, 0) != Pid || !WIFEXITED(Status) || WEXITSTATUS(Status) != 0) {
      ++Bad;
    }
  }
  Stop = true;
  for (auto& W : Workers) {
    W.join();
  }
  CHECK(Bad == 0);
}
