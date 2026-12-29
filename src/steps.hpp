#pragma once

#include "records.hpp"
#include <array>

namespace ktc::steps {
// Fixed, model-specific recipe. These are host batch duty cycles (including
// launch, synchronization and verification), not NVML utilization or watts.
inline constexpr std::array dutyPct{20,33,45,58,70,82};
inline constexpr int count=int(dutyPct.size());
inline constexpr int seconds=45, totalSeconds=count*seconds;
inline constexpr int warmupSeconds=2;
inline constexpr int stopCpuC=88, stopGpuC=85, stopCcdC=92;
inline constexpr int percent=100;
inline constexpr qint64 stepUs=qint64(seconds)*microsecondsPerSecond;
inline constexpr qint64 durationUs=count*stepUs;
inline constexpr qint64 missingClockUs=2LL*microsecondsPerSecond;
static_assert([]{
    int previous=0;
    for(int value:dutyPct) {
        if(value<=previous || value>=percent) return false;
        previous=value;
    }
    return true;
}());

// Derive the authorized stage from the last successful heartbeat, never from
// the worker's wall clock. A late or failed sensor check cannot increase load.
constexpr int number(qint64 beat,qint64 end) {
    if (beat<0 || end<=beat || end-beat>durationUs) return 0;
    return int((durationUs-(end-beat))/stepUs)+1;
}
constexpr int duty(int stage) {
    return stage>0 && stage<=count ? dutyPct[size_t(stage-1)] : 0;
}
// The caller bounds busyUs to one validated CUDA batch. Round pause up.
constexpr qint64 restUs(qint64 busyUs,int stage) {
    const int pct=duty(stage);
    if (pct==0 || busyUs<=0 || busyUs>microsecondsPerSecond) return -1;
    return (busyUs*(percent-pct)+pct-1)/pct;
}
} // namespace ktc::steps
