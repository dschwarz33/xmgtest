#pragma once
#include "records.hpp"
#include <chrono>

namespace ktc::console::limits {
// Poll slightly faster than the dashboard's 500 ms tick. Repeated sequence numbers are ignored.
inline constexpr std::chrono::milliseconds pollPeriod{defaultIntervalMs*4/5};
// The slowest producer emits once per second. Allow two missed ticks at the tail.
inline constexpr std::chrono::milliseconds maxTail=std::chrono::seconds{2};
// Check for SIGINT while waiting for the next measurement, in milliseconds.
inline constexpr std::chrono::milliseconds stopPeriod{100};
// No command needs arbitrary text. Bound terminal input before allocating a QString.
inline constexpr int maxLineBytes=512;
// Trace start carries a revision, threshold, two time windows and explicit confirmation.
inline constexpr int maxWords=7;
// Packed trace arguments are a revision and three canonical decimal integers.
inline constexpr qsizetype traceParts=4;
// A console request or recording revision uses a compact 128-bit UUID in hexadecimal.
inline constexpr int tokenChars=32;
// Limit the small action response separately from a full telemetry snapshot.
inline constexpr int maxReplyBytes=16*1024;
}
