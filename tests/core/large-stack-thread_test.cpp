#include "large-stack-thread.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <system_error>

namespace zalie {
namespace {

// Fills 'bytes' of the stack, then returns a value that depends on them all: the compiler cannot drop the array.
std::uint8_t UseStack(std::size_t index) {
  std::array<std::uint8_t, 4UL << 20U> bytes;
  for (std::size_t i = 0; i < bytes.size(); i += 4096) {
    bytes[i] = static_cast<std::uint8_t>(i + index);
  }
  std::uint8_t sum = 0;
  for (std::size_t i = 0; i < bytes.size(); i += 4096) {
    sum = static_cast<std::uint8_t>(sum + bytes[i]);
  }
  return sum;
}

TEST(LargeStackThread, RunsWithTheStackAsked) {
  struct Context {
    std::uint8_t result{0};
    bool ran{false};
  } context;
  {
    // 4 MiB on the stack: more than a default thread has on macOS and Windows.
    LargeStackThread thread(
        8UL << 20U,
        [](void* pContext) {
          auto* pData = static_cast<Context*>(pContext);
          pData->result = UseStack(1);
          pData->ran = true;
        },
        &context);
    EXPECT_TRUE(thread.joinable());
    thread.join();
    EXPECT_FALSE(thread.joinable());
    thread.join();  // no-op
  }
  EXPECT_TRUE(context.ran);
}

TEST(LargeStackThread, DefaultIsNotStartedAndInvalidSizeThrows) {
  LargeStackThread thread;
  EXPECT_FALSE(thread.joinable());
#ifndef _WIN32
  // Below the minimum of the system (Windows rounds it up instead).
  EXPECT_THROW(LargeStackThread(1, [](void*) {}, nullptr), std::system_error);
#endif
}

}  // namespace
}  // namespace zalie
