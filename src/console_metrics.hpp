#pragma once

#include <QJsonObject>
#include <QMap>

namespace ktc::console {
// Project only whitelisted telemetry. ageMs is measured since row completion.
[[nodiscard]] QJsonObject compact(const QJsonObject &sample,qint64 ageMs);

// One accumulator per stream, owned by its reader. The caller handles
// duplicate sequence numbers, gaps and changes of session.
class Statistics final {
public:
    void append(const QJsonObject &compactRow);
    [[nodiscard]] QJsonObject result() const;
private:
    struct Range {
        qint64 count{};
        double min{},max{},mean{};
        void add(QJsonValue value);
        [[nodiscard]] QJsonValue summary() const;
    };
    struct Signal {
        qint64 count{},positive{};
    };
    // Only the fixed projection keys and known AMD flags enter these maps.
    QMap<QString,Range> numbers_,fans_;
    QMap<QString,Signal> signals_;
    QMap<QString,qint64> detections_;
    qint64 samples_{},amdCount_{};
};
}
