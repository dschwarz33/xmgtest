#pragma once
#include "net_limits.h"
#include <chrono>
#include <QtGlobal>

namespace ktc::netdiag::view_limits {
// Maximum age in milliseconds when the producer does not specify a stricter deadline.
inline constexpr auto freshness=std::chrono::duration_cast<std::chrono::milliseconds>(limits::lifetime);
// Match the sixty-second observation window used for per-role statistics.
inline constexpr auto history=std::chrono::seconds(limits::windowSeconds);
// Stop connecting points across missing observations at the normal 1 Hz cadence.
inline constexpr auto lineGap=std::chrono::milliseconds(1750);
// Bound event labels per network reading, enough for all known event kinds.
inline constexpr int eventLimit=12;
// Lower display range in milliseconds for LAN RTTs with little variation.
inline constexpr double minimumScaleMs=10;
// Percentage scale of NetworkManager's access point strength.
inline constexpr double fullSignal=100;
// Select decimal rate units using SI steps.
inline constexpr double rateScale=1000;
// Advance from seconds to minutes and hours for elapsed connection time.
inline constexpr int sexagesimal=60;
// Fixed chart dimensions in logical pixels for legend, axes, lane gap and stroke.
inline constexpr int plotHeight=144, header=28, footer=22, gutter=61, laneGap=12, stroke=2;
// Split the time axis into four equal quarters.
inline constexpr int divisions=4;
// Label precision in fractional digits for measured durations and transfer rates.
inline constexpr int digits=1;
}
