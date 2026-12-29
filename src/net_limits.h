#pragma once
#include <chrono>
#include <cstddef>
namespace ktc::netdiag::limits {
// Convert durations to monotonic microseconds used by telemetry.
template<class T> constexpr auto us(T d) {return std::chrono::duration_cast<std::chrono::microseconds>(d).count();}
using namespace std::chrono_literals;
// Poll once per second when idle. No socket is needed for idle echo work.
inline constexpr auto pollPeriod=1s;
// Cover three passive periods before rejecting a reading or a pending start.
inline constexpr auto lifetime=3s;
// Match the existing boot versus monotonic suspend threshold in telemetry.
inline constexpr auto suspendGap=250ms;
// Cache four active summaries per second for the 500 ms GUI and its remote.
inline constexpr auto publishPeriod=250ms;
// Bound history shared by the producer and its single session consumer, in snapshots.
inline constexpr std::size_t queueSize=32;
// At most one selected attempt per second per target in the requested window.
inline constexpr int windowSeconds=60;
// Require three valid replies before comparing a current reading with its median.
inline constexpr int baselineCount=3;
// Treat an increase of at least 10 ms and 50 percent as a conspicuous jump.
inline constexpr double riseMs=10.0, relativeRise=1.5;
// Only compare probes within one active reporting interval, in microseconds.
inline constexpr auto pairGap=250ms;
// Bound temporal association of a frame spike or a probe to one probing period.
inline constexpr auto coincidence=1s;
// Long frame heuristic, in milliseconds, for time-aligned XPresent samples.
inline constexpr double frameSpikeMs=50.0;
// Cap optional replay storage at 24 MiB even for externally supplied data.
inline constexpr int historyBytes=24*1024*1024;
// One minute at the fastest supported sample interval of 200 ms plus its boundary.
inline constexpr int chartRows=301;
}
