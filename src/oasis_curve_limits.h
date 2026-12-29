#pragma once

#include <array>
#include <chrono>
#include <cstddef>

namespace ktc::oasis_curve::limits {
// Temperature knots in degrees Celsius. The last point shares the NEO's 85 °C full-cooling threshold.
inline constexpr std::array temperatures{40,50,60,70,80,85};
// Preserve a short history for one-step undo without retaining intermediate pointer events.
inline constexpr std::size_t undoDepth=24;
// Separate BLE setting dispatches by at least ten seconds, even after long helper calls.
inline constexpr std::chrono::milliseconds minimumPeriod=std::chrono::seconds{10};
// Suppress insignificant changes in percentage points between setting updates.
inline constexpr int deadband=3;
// Mirror the validity envelope used for NEO control temperatures, in degrees Celsius.
inline constexpr double maximumSensorC=130;
// The only supported curve file format. It never contains an activation flag or device ID.
inline constexpr int fileVersion=1;
// Bound reads to 4 KiB, well above the size of one complete pair of curves.
inline constexpr int fileBytes=4096;
// Keep external cooling settings independent of all notebook profiles.
inline constexpr auto fileName="oasis-curves.json";
// Initial average targets in duty percent, one pair of channels per preset.
inline constexpr std::array balancedFan{50,54,63,76,92,100};
inline constexpr std::array balancedPump{60,64,72,83,96,100};
// Quiet duty targets, raising the fan later while retaining the fixed endpoint.
inline constexpr std::array quietFan{50,50,54,65,84,100};
inline constexpr std::array quietPump{60,60,65,76,91,100};
// Earlier cooling duty targets, raising both channels before the hottest knots.
inline constexpr std::array earlyFan{56,65,76,88,100,100};
inline constexpr std::array earlyPump{66,75,84,94,100,100};
}
