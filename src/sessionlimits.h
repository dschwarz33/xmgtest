#pragma once
#include <chrono>

namespace ktc::session_limits {
// Bound each synchronous session bus call, including marker confirmations.
inline constexpr auto methodTimeout=std::chrono::milliseconds(2500);
// Allow two one-second service ticks for delivery of the final incident row.
inline constexpr auto postGrace=std::chrono::seconds(2);
// Upper limit for an explicitly timed diagnostic watch, in seconds.
inline constexpr std::chrono::seconds maximumWatch=std::chrono::hours(24);
}
