#pragma once

namespace ktc::benchmark_limits {
// A stored reference requires at least two separate measurement blocks.
inline constexpr int minReferenceRuns = 2;
// Existing file-format limit in runs per reference or comparison group.
inline constexpr int maxGroupSize = 256;
// Sanity bounds in degrees Celsius for offline benchmark data, not hardware limits.
inline constexpr double minTemperatureC = -40;
inline constexpr double maxTemperatureC = 150;
// Upper bound per measured power channel in watts for imported recordings.
inline constexpr double maxPowerW = 1e4;
// Upper bound per tachometer in revolutions per minute for imported recordings.
inline constexpr double maxFanRpm = 1e5;
// Bound arbitrary throughput units per second to prevent aggregate overflow.
inline constexpr double maxWorkUnitsPerSecond = 1e30;
} // namespace ktc::benchmark_limits
