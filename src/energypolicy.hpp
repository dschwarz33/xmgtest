#pragma once

#include "policy_probe.hpp"
#include <QJsonArray>
#include <QJsonObject>
#include <QString>

namespace ktc {

// Coalesce command and recording boundaries without touching any device.
// Each in-process sampler independently observes the next revision.
void requestFullPolicies() noexcept;

// Read only. One instance per sampler. No control path or background threads.
class EnergyPolicies final {
public:
    explicit EnergyPolicies(const QString &sysfsRoot=QStringLiteral("/sys"));
    // One-shot inspection always re-reads every property.
    [[nodiscard]] QJsonObject read();
    // Regular samples retain their original full_mono_us until the next
    // complete read. CPU membership and ceilings are fresh on every pass.
    [[nodiscard]] QJsonObject sample(bool force);
private:
    QString root_;
    quint64 revision_{};
    std::optional<energy::Snapshot> previous_;
    QJsonValue platform_;
};

// Both direct snapshots and recordings are accepted. Frequencies are kHz.
// Partial rows retain their fields. Check coverage before verification.
[[nodiscard]] QJsonArray expandedPolicies(const QJsonObject &snapshot);
[[nodiscard]] QJsonValue cpuLimitMHz(const QJsonObject &snapshot,int cpu);

// One history per telemetry session. Never compare across gaps or hotplug.
class PolicyHistory final {
public:
    void append(QJsonObject &row,QJsonArray &events,const QJsonObject &snapshot);
private:
    QString boot_,session_;
    qint64 segment_=-1,seq_=-1,stamp_=-1;
};
}
