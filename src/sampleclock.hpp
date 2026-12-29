#pragma once
#include "sensorlimits.h"
#include <QtGlobal>
#include <algorithm>
#include <chrono>
#include <numeric>
#include <time.h>

namespace ktc::sample_clock {
// Keep raw sample timestamps in microseconds. Use boot time for deadlines
// that must expire during suspend and monotonic time for sample intervals.
[[nodiscard]] inline qint64 readUs(clockid_t clock) {
    using namespace std::chrono;
    timespec now{};
    if (::clock_gettime(clock,&now)!=0) return -1;
    return duration_cast<microseconds>(seconds(now.tv_sec)+nanoseconds(now.tv_nsec)).count();
}

[[nodiscard]] constexpr qint64 millis(qint64 us) {
    using namespace std::chrono;
    return us<0 ? -1 : duration_cast<milliseconds>(microseconds(us)).count();
}

[[nodiscard]] inline qint64 bootMs() {
    return millis(readUs(CLOCK_BOOTTIME));
}

struct Stamp {
    qint64 monoUs=-1,bootUs=-1;
    [[nodiscard]] constexpr bool valid() const {return monoUs>=0 && bootUs>=0;}
};

// BOOTTIME includes sleep. Bound the scheduling error on its offset by
// bracketing the read. Retry a preempted pair once, never a clock failure.
[[nodiscard]] inline Stamp currentStamp() {
    for (int attempt=0;attempt<sensor_limits::clockAttempts;++attempt) {
        const auto before=readUs(CLOCK_MONOTONIC);
        const auto boot=readUs(CLOCK_BOOTTIME);
        const auto after=readUs(CLOCK_MONOTONIC);
        if (before<0 || boot<before || after<before) return {};
        if (after-before<=sensor_limits::clockBracket.count())
            return {std::midpoint(before,after),boot};
    }
    return {};
}

enum class Continuity { Continuous, Resume, Unknown };
[[nodiscard]] constexpr Continuity compare(Stamp start,Stamp now) {
    if (!start.valid() || now.monoUs<start.monoUs || now.bootUs<start.bootUs)
        return Continuity::Unknown;
    const auto extra=(now.bootUs-start.bootUs)-(now.monoUs-start.monoUs);
    if (extra>sensor_limits::resumeGap.count()) return Continuity::Resume;
    return extra < -sensor_limits::resumeGap.count() ? Continuity::Unknown : Continuity::Continuous;
}

[[nodiscard]] constexpr qint64 ageUs(Stamp start,Stamp now) {
    if (compare(start,now)!=Continuity::Continuous) return -1;
    return std::max(now.bootUs-start.bootUs,now.monoUs-start.monoUs);
}

// A failed sample must not erase the last good reference. An uninitialised
// clock and a slightly negative offset on the first boot are distinct states.
class Timeline {
public:
    [[nodiscard]] Continuity advance(Stamp now) {
        const auto state=compare(previous_,now);
        if (now.valid()) previous_=now;
        return state;
    }
private:
    Stamp previous_=currentStamp();
};
}
