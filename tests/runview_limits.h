#pragma once

#include <chrono>
#include <cstddef>

namespace ktc::runview_test {
// Stress iterations per collision pair in the standalone controller test.
inline constexpr std::size_t iterations=10'000;
// One worker, one caller and a second concurrent cancellation request.
inline constexpr std::ptrdiff_t contenders=3;
// Per-transition deadline in milliseconds. A missing wakeup must fail before CTest times out.
inline constexpr auto timeout=std::chrono::milliseconds(5000);
// Pause in milliseconds between offscreen GUI polls when a worker is pending.
inline constexpr auto poll=std::chrono::milliseconds(1);
} // namespace ktc::runview_test
