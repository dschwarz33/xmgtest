#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QMap>
#include <QList>
#include <QByteArray>
#include <vector>
namespace ktc {
using Samples = std::vector<QJsonObject>;
constexpr int apiVersion = 1;
constexpr int maxLogicalCpus = 4096;
constexpr int maxCoreMHz = 8000;
constexpr int defaultIntervalMs = 500;
constexpr int minIntervalMs = 200;
constexpr int maxIntervalMs = 5000;
constexpr int maxSamples = 18000;
constexpr int maxSeconds = 3600;
constexpr int profileRefreshMs = 10000;
constexpr int millisecondsPerSecond = 1000;
constexpr int microsecondsPerSecond = 1000000;
constexpr qint64 maxReplayBytes=192LL*1024*1024;
constexpr qint64 maxRowBytes=1024*1024;
constexpr int lowClockMHz = 1000;
// Keep only the numbers needed for exact quantiles. No journal entries,
// per-core arrays or source metadata are retained for statistics.
class SampleStatistics final {
    QMap<QString,std::vector<double>> numbers_,fans_;
    int dips_=0,thermal_=0,thermalKnown_=0;
public:
    void push(const QJsonObject &sample);
    [[nodiscard]] QJsonObject finish() &&;
};

// A compact, implicitly shared snapshot is passed to the export worker.
// Each accepted row already fits the replay format, including the newline.
class PackedSamples final {
    QList<QByteArray> lines_;
    qint64 bytes_=0;
    qint64 budget_;
public:
    explicit PackedSamples(qint64 budget=maxReplayBytes);
    [[nodiscard]] bool append(const QJsonObject &sample);
    [[nodiscard]] bool full() const {return size()>=maxSamples || bytes_>=budget_;}
    [[nodiscard]] bool empty() const {return lines_.empty();}
    [[nodiscard]] qsizetype size() const {return lines_.size();}
    [[nodiscard]] qint64 bytes() const {return bytes_;}
    void clear() {lines_.clear();bytes_=0;}
    bool save(const QString &path,QString &error) const;
    bool operator==(const PackedSamples &) const = default;
};
QJsonObject summary(const Samples &data);
bool saveSamples(const Samples &data, const QString &path, QString &error);
QJsonObject makeSample(QJsonObject raw, const QString &profile, qint64 elapsedMs);
}
