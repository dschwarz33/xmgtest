#pragma once
#include <chrono>

namespace ktc::powermizer {
// Maximum duration per nvidia-settings invocation, including startup.
inline constexpr auto commandTimeout = std::chrono::milliseconds(1800);
// Allow the worker to reap a killed nvidia-settings child after a timeout.
inline constexpr auto killTimeout = std::chrono::milliseconds(300);
// Bound cancellation latency while waiting for a read before any assignment.
inline constexpr auto cancellationInterval = std::chrono::milliseconds(50);
}
