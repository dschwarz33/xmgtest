#pragma once
#include <chrono>

namespace ktc::monitor_test {
// Elapsed CHECK time in milliseconds on the A25 during the failed takeover.
inline constexpr std::chrono::milliseconds measuredPreflight{184};
// Elapsed successful START time in milliseconds in the same transaction.
inline constexpr std::chrono::milliseconds measuredStart{954};
}
