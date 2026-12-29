#pragma once
#include <QJsonObject>
#include <QStringList>
#include <memory>

namespace ktc {
// Only the SMU 13.0.5 layout handled by Limits, never a generic AMD bit mask.
[[nodiscard]] QStringList amdFlags(quint32 raw);

// Owned by one sampler. Source switches and resume boundaries reset the baselines.
class Limits final {
public:
    explicit Limits(const QString &sysRoot = QStringLiteral("/sys"));
    // Separate from read() scheduling time. Called at the actual counter access.
    using Clock = qint64 (*)();
    Limits(const QString &sysRoot, Clock sampleUs);
    ~Limits();
    Limits(const Limits &) = delete;
    Limits &operator=(const Limits &) = delete;
    [[nodiscard]] QJsonObject read(const QString &bootId, qint64 monoUs, int segment);
    // For a dedicated reader process. Do not interleave with read() on the
    // same instance. An empty reply means there is no valid package interval.
    [[nodiscard]] QJsonObject readPackage(qint64 monoUs);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
