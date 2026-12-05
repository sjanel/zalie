#pragma once

#include <cstddef>

#ifndef _WIN32
#include <pthread.h>
#endif

namespace zalie {

// A thread with a stack of a chosen size, joined by its destructor. std::thread cannot choose it, and its default is
// small on some platforms (512 KiB on macOS, 1 MiB on Windows): the scripts of a web page need more.
class LargeStackThread {
 public:
  using Fn = void (*)(void* pArg);

  // The function a thread runs, and its argument.
  struct Start {
    Fn fn;
    void* pArg;
  };

  LargeStackThread() noexcept = default;

  // Starts fn(pArg) on a new thread whose stack has 'stackSize' bytes. Throws std::system_error if it cannot start.
  LargeStackThread(std::size_t stackSize, Fn fn, void* pArg);

  LargeStackThread(const LargeStackThread&) = delete;
  LargeStackThread& operator=(const LargeStackThread&) = delete;
  LargeStackThread(LargeStackThread&&) = delete;
  LargeStackThread& operator=(LargeStackThread&&) = delete;

  ~LargeStackThread() { join(); }

  [[nodiscard]] bool joinable() const noexcept { return _started; }

  // Waits for the end of the thread (nothing if not started or already joined).
  void join() noexcept;

 private:
  Start _start{.fn = nullptr, .pArg = nullptr};
#ifdef _WIN32
  void* _handle{nullptr};
#else
  pthread_t _thread{};
#endif
  bool _started{false};
};

}  // namespace zalie
