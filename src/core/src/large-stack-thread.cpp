#include "large-stack-thread.hpp"

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <system_error>

#ifdef _WIN32
#include <process.h>
#include <windows.h>
#else
#include <pthread.h>
#endif

namespace zalie {

#ifdef _WIN32

namespace {

unsigned __stdcall Run(void* pStart) noexcept {
  const auto* pData = static_cast<const LargeStackThread::Start*>(pStart);
  pData->fn(pData->pArg);
  return 0;
}

}  // namespace

LargeStackThread::LargeStackThread(std::size_t stackSize, Fn fn, void* pArg) : _start{.fn = fn, .pArg = pArg} {
  const std::uintptr_t handle = ::_beginthreadex(nullptr, static_cast<unsigned>(stackSize), &Run, &_start,
                                                 STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
  if (handle == 0) {
    throw std::system_error(errno, std::generic_category(), "_beginthreadex");
  }
  _handle = reinterpret_cast<void*>(handle);
  _started = true;
}

void LargeStackThread::join() noexcept {
  if (_started) {
    ::WaitForSingleObject(_handle, INFINITE);
    ::CloseHandle(_handle);
    _started = false;
  }
}

#else

namespace {

void* Run(void* pStart) noexcept {
  const auto* pData = static_cast<const LargeStackThread::Start*>(pStart);
  pData->fn(pData->pArg);
  return nullptr;
}

}  // namespace

LargeStackThread::LargeStackThread(std::size_t stackSize, Fn fn, void* pArg) : _start{.fn = fn, .pArg = pArg} {
  pthread_attr_t attributes;
  ::pthread_attr_init(&attributes);
  int error = ::pthread_attr_setstacksize(&attributes, stackSize);
  if (error == 0) {
    error = ::pthread_create(&_thread, &attributes, &Run, &_start);
  }
  ::pthread_attr_destroy(&attributes);
  if (error != 0) {
    throw std::system_error(error, std::generic_category(), "pthread_create");
  }
  _started = true;
}

void LargeStackThread::join() noexcept {
  if (_started) {
    ::pthread_join(_thread, nullptr);
    _started = false;
  }
}

#endif

}  // namespace zalie
