#pragma once
#include "sensorlimits.h"
#include <chrono>
#include <cstddef>

namespace ktc::self_limits {
// Sample process accounting at the existing peripheral cadence, in milliseconds.
inline constexpr std::chrono::milliseconds period=sensor_limits::peripheralPeriod;
// Tolerate one delayed collection, in milliseconds, including time asleep.
inline constexpr auto maxAge=period*2;
// Keep the latest minute of uninterrupted resident memory readings.
inline constexpr std::chrono::milliseconds growthWindow=std::chrono::minutes{1};
// Both endpoints must fit when every poll runs at the minimum interval.
inline constexpr std::size_t historyPoints=1+growthWindow/period;
// Reject minor growth from ordinary allocator activity, in KiB.
inline constexpr qint64 growthKiB=16*1024;
// A single allocation must not trigger the hint. Count distinct rising intervals.
inline constexpr int growthSteps=3;
// Linux labels binary KiB as kB in /proc/self/status.
inline constexpr double kibPerMiB=1024.0;
// One saturated logical CPU corresponds to 100 percent.
inline constexpr double perCpuPercent=100.0;
// Cap each procfs pseudo-file in bytes, detecting truncation with one extra byte.
inline constexpr qint64 procBytes=16*1024;
}
