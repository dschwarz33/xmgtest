#pragma once
#include <chrono>

namespace ktc::marker_test {
// Maximum wait for an offscreen GUI transition on the isolated session bus.
inline constexpr auto timeout=std::chrono::seconds(5);
// Leave a short but observable interval before the sample expires.
inline constexpr auto nearExpiry=std::chrono::milliseconds(250);
// Use a long enough input gesture to include a manually dispatched D-Bus poll.
inline constexpr auto doubleClickWindow=std::chrono::seconds(1);
// Set the sample clock back one minute relative to CLOCK_BOOTTIME.
inline constexpr auto suspendGap=std::chrono::minutes(1);
// Pause in milliseconds between event dispatches to avoid spinning.
inline constexpr auto poll=std::chrono::milliseconds(1);
}
