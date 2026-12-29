#pragma once
#include "records.hpp"
#include "curve.hpp"
#include <memory>
#include <optional>

namespace ktc {
inline constexpr int telemetrySchema=1;
inline constexpr qint64 usPerMs=1000;
inline constexpr qint64 usPerSecond=1'000'000;
qint64 monotonicUs();
QJsonObject hostInfo();
QString expectedUnit(const QString &field);
QJsonArray evidence(const QJsonObject &sample);
QJsonObject eventAt(const QJsonObject &sample,const QString &kind,const QString &source,const QString &text);
// Only sanitized boundary rows carry these clock states. The journal and
// loss counters remain useful, but they must not enable live operations.
[[nodiscard]] inline bool clockBoundary(const QJsonObject &sample) {
    const auto clock=sample.value("sources").toObject().value("clock");
    return clock=="stale" || clock=="error";
}
enum class ProfileRead;
class Telemetry final {
public:
    explicit Telemetry(bool background=false);
    ~Telemetry();
    // All operations belong to the sampling thread.
    [[nodiscard]] QString readProfile(ProfileRead mode);
    QString pollProfile(bool refresh=false);
    void pollPending();
    void skippedIntervals(int count);
    void primeResources();
    void primeBoard();
    // Request the next periodic CHECK after this tick's direct safety
    // queries and counters. complete() only drains the preceding reply.
    void prefetchStatus();
    static constexpr int leadMs=160;
    void prefetchBoard(qint64 untilNextUs,bool capabilities=false,bool rescan=false);
    QJsonObject readBoard(QJsonObject &sample,int budgetMs=0);
    QJsonObject boardStatus() const;
    QJsonObject boardReaderHealth() const;
    void handoff(const QJsonObject &checked);
    void loginProbe(bool checking);
    void complete(QJsonObject &sample,qint64 startUs,
                  std::optional<curve::Duty> request={}, std::optional<curve::Duty> confirmed={},
                  qint64 requestAtUs=0,qint64 confirmedAtUs=0);
private:
    struct State;
    std::unique_ptr<State> d;
};
}
