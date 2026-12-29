#pragma once
#include "records.hpp"
#include "energy_limits.h"
#include <chrono>

namespace ktc::sensor_limits {
// Cache hwmon paths between topology refreshes, in seconds.
inline constexpr std::chrono::seconds topologyPeriod{15};
// Slow sensors such as storage temperatures use this period in seconds.
inline constexpr std::chrono::seconds peripheralPeriod{5};
// Long gaps invalidate CPPC counter deltas in regular sampling, in milliseconds.
inline constexpr std::chrono::milliseconds normalCounterGap{3000};
// Sparse CLI intervals allow one default sample period of scheduling jitter.
inline constexpr std::chrono::milliseconds schedulingSlack{defaultIntervalMs};
// Invalidate pending samples after a jump between boot and monotonic clocks.
inline constexpr std::chrono::microseconds resumeGap{250'000};
// A wider clock bracket would lose the millisecond resolution of sample ages.
inline constexpr std::chrono::microseconds clockBracket=std::chrono::milliseconds{1};
// One initial attempt and one retry only for an overly wide clock bracket.
inline constexpr int clockAttempts=2;
// The first GPU reply includes worker startup and NVML initialization.
inline constexpr std::chrono::milliseconds firstGpuBudget{180};
// Subsequent passive GPU replies use this shorter budget in milliseconds.
inline constexpr std::chrono::milliseconds passiveGpuBudget{20};
// Active cooling requires fresh GPU feedback within this budget in milliseconds.
inline constexpr std::chrono::milliseconds controlGpuBudget{100};
// Minimum fraction of nominal reference cycles to include a core in the median.
inline constexpr double minimumBusyFraction=0.10;
// One megahertz is one million cycles per second.
inline constexpr double cyclesPerMHz=1'000'000.0;
// Linux hwmon exposes temperature in thousandths of a degree Celsius.
inline constexpr double milliDegreesPerDegree=1'000.0;
// Lower bound of the accepted hwmon reading, in millidegrees Celsius.
inline constexpr int minTemperatureMilli=-40'000;
// Upper bound of the accepted hwmon reading, in millidegrees Celsius.
inline constexpr int maxTemperatureMilli=150'000;
// Bound each sysfs attribute read to the existing 4 KiB buffer.
inline constexpr qint64 attributeBytes=4096;
}

namespace ktc::policy_limits {
// Re-read non-critical CPU attributes every two seconds during continuous observation.
inline constexpr std::chrono::microseconds refreshPeriod=std::chrono::seconds{2};
// Treat more than two regular background ticks without observations as a gap.
inline constexpr std::chrono::microseconds historyGap=std::chrono::seconds{2};
// Reject implausible sysfs data above the project's CPU ceiling, in kHz.
inline constexpr int ceilingKHz=static_cast<int>(maxCoreMHz*energy::kHzPerMHz);
// XMG_Energie rejects sysfs attributes reaching this many bytes instead of truncating.
inline constexpr std::size_t attributeBytes=8*1024;
// The supplied reader accepts sparse kernel CPU identifiers through 65535.
inline constexpr unsigned maxCpuIds=65'536U;
// The compact tuple holds the policy name, CPU list and ceiling read time.
inline constexpr qsizetype memberSize=3;
}
