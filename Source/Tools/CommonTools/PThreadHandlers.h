// SPDX-License-Identifier: MIT
#pragma once

#include <FEXCore/Utils/Threads.h>
#include <FEXCore/fextl/memory.h>

#include <pthread.h>

namespace FEX::PThreadHandlers {
// Minimal pthread backend so test tools can run FEXCore helper threads such as the DiskCache writer.
class PThread final : public FEXCore::Threads::Thread {
public:
  PThread(FEXCore::Threads::ThreadFunc Func, void* Arg) {
    Joinable = pthread_create(&Handle, nullptr, Func, Arg) == 0;
  }

  bool joinable() override {
    return Joinable;
  }

  bool join(void** Ret) override {
    Joinable = false;
    return pthread_join(Handle, Ret) == 0;
  }

  bool detach() override {
    Joinable = false;
    return pthread_detach(Handle) == 0;
  }

  bool IsSelf() override {
    return pthread_equal(Handle, pthread_self());
  }

private:
  pthread_t Handle {};
  bool Joinable {};
};

inline fextl::unique_ptr<FEXCore::Threads::Thread>
CreateThread(FEXCore::Threads::ThreadFunc Func, void* Arg, FEXCore::Threads::Flags Flags, const char* ThreadName) {
  return fextl::make_unique<PThread>(Func, Arg);
}

inline void CleanupAfterFork() {}

inline void Setup() {
  FEXCore::Threads::Thread::SetInternalPointers({.CreateThread = CreateThread, .CleanupAfterFork = CleanupAfterFork});
}
} // namespace FEX::PThreadHandlers
