#pragma once
#include "monitor_gate.hpp"
#include "telemetry.hpp"

namespace ktc::detail {
// A UI refresh must never renew the age of a sample. Account for delivery
// latency in the sample clock, then include time asleep while hidden.
class LiveFreshness final {
    qint64 expiresAtMs_=0;
public:
    void receive(const QJsonObject &sample) {
        const auto boot=MonitorGate::bootMs();
        const auto stamp=sample.value("mono_us").toInteger(-1);
        const auto now=monotonicUs();
        expiresAtMs_=0;
        if (boot<0 || stamp<=0 || stamp>now) return;
        const auto ageMs=(now-stamp)/usPerMs;
        if (ageMs<curve::maxAgeMs) expiresAtMs_=boot+curve::maxAgeMs-ageMs;
    }
    [[nodiscard]] int remainingMs() const {
        const auto boot=MonitorGate::bootMs();
        if (boot<0 || boot>=expiresAtMs_) return 0;
        return int(expiresAtMs_-boot);
    }
};
}
