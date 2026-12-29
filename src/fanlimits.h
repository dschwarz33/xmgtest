#pragma once
#include "curve.hpp"
#include "sampleclock.hpp"
#include "../driver/xne16a25.h"
#include <chrono>

namespace ktc::fan_limits {
// Use the curve's feedback age in milliseconds for the whole START handshake.
inline constexpr std::chrono::milliseconds startWindow{curve::maxAgeMs};
// Maximum time in microseconds from querying hwmon to dispatch. The
// returned tachometer value may have spent KTC_CACHE_MS in the driver.
inline constexpr std::chrono::microseconds rpmWindow=startWindow-std::chrono::milliseconds{KTC_CACHE_MS};
static_assert(rpmWindow.count()>0);

[[nodiscard]] constexpr bool rpmCurrent(qint64 stampUs,qint64 nowUs) {
    return stampUs>0 && nowUs>=stampUs && nowUs-stampUs<=rpmWindow.count();
}

// Private boot timestamp in microseconds before the first controller RPM
// query. Unlike the field clocks this also counts time spent suspended.
inline constexpr char rpmBootKey[]="_rpm_boot_us";

// Preserve the two original query times through GET and capability checks.
// A row timestamp cannot substitute for either prefetched tachometer.
struct RpmTimes {
    qint64 fan1Us,fan2Us,firstBootUs;
    [[nodiscard]] static RpmTimes fromSample(const QJsonObject &sample) {
        const auto times=sample.value("_times").toObject();
        return {times.value("fans." KTC_DRIVER " fan1").toInteger(),
                times.value("fans." KTC_DRIVER " fan2").toInteger(),
                times.value(rpmBootKey).toInteger(-1)};
    }
    [[nodiscard]] constexpr bool current(qint64 nowUs,qint64 bootNowUs) const {
        return rpmCurrent(fan1Us,nowUs) && rpmCurrent(fan2Us,nowUs) &&
               rpmCurrent(firstBootUs,bootNowUs);
    }
    [[nodiscard]] bool current(qint64 nowUs) const {
        return current(nowUs,sample_clock::readUs(CLOCK_BOOTTIME));
    }
};

// Duration in seconds of the existing high-speed CLI diagnostic.
inline constexpr std::chrono::seconds testDuration{5};
// Both channels start at the maximum percentage required by the driver.
inline constexpr curve::Duty fullDuty{curve::maxDuty,curve::maxDuty};
// Distinct diagnostic percentages make the two replies distinguishable.
inline constexpr curve::Duty highDuty{95,98};
// Keep full speed during the standard startup hold, measured in milliseconds.
inline constexpr std::chrono::milliseconds highStart{curve::startupHoldMs};
// End of the differentiated part of the CLI diagnostic, in milliseconds.
inline constexpr std::chrono::milliseconds highEnd{3500};
static_assert(highStart<highEnd && highEnd<testDuration);

// Boot time includes suspend. Validate ordering before subtracting signed values.
[[nodiscard]] constexpr bool timely(qint64 requestedMs,qint64 nowMs,
                                    std::chrono::milliseconds lifetime=startWindow) {
    return requestedMs>=0 && nowMs>=requestedMs && nowMs-requestedMs<lifetime.count();
}
}
