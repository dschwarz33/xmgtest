#pragma once
#include "journal.hpp"

namespace ktc::console::limits {
// Preserve up to sixteen entries per delivery without copying a journal burst.
inline constexpr qsizetype historyEventCount=16;
// Fully classify at most two journal mailbox loads for display. Earlier events
// in the producer's bounded delivery can still carry overflow indicators.
inline constexpr qsizetype historyScanCount=2*journal_detail::queueLimit;
// Test the compact wire budget per row, including flags and loss counters.
inline constexpr qsizetype historyEventBytes=4*1024;
// Longest accepted category names fit comfortably in 32 ASCII characters.
inline constexpr qsizetype historyCodeChars=32;
}
