#pragma once
#include "telemetry.hpp"
#include "stutter.hpp"
#include <deque>
#include <functional>
namespace ktc {
inline constexpr int maxBeforeS=300, maxAfterS=120, defaultBeforeS=120, defaultAfterS=30;
struct Capture {
    Samples rows;
    QJsonObject host;
    QString error;
};
enum class MarkSource { Manual, LowClock, Stutter };
class IncidentRing {
public:
    void push(const QJsonObject &sample);
    [[nodiscard]] bool canMark(qint64 nowUs) const;
    bool mark(int beforeS,int afterS,qint64 nowUs,MarkSource source=MarkSource::Manual,
              int belowMHz=lowClockMHz);
    const QJsonObject &stutter() const {return latestStutter_;}
    QJsonObject gameplay() const {return detector_.summary();}
    [[nodiscard]] bool sustainedLowClock(int belowMHz=lowClockMHz) const;
    bool pending() const {return due_>0;}
    // Test the same deadline on incoming rows and on the local expiry timer.
    [[nodiscard]] qint64 remainingUs(qint64 nowUs) const;
    void interrupt();
    [[nodiscard]] const QString &incidentId() const {return incidentId_;}
    bool ready() const {return !pending() && !held_.empty();}
    bool interrupted() const {return interrupted_;}
    bool empty() const {return history_.empty();}
    const Samples &rows() const {return held_;}
    void release();
    size_t size() const {return history_.size();}
    // Read only on the owning event loop. Held incidents have a separate lifetime.
    const std::deque<QJsonObject> &history() const {return history_;}
    qint64 precedingUs() const {return precedingUs_;}
    qint64 precedingSeq() const {return precedingSeq_;}
    qint64 precedingJournalGaps() const {return precedingJournalGaps_;}
    [[nodiscard]] bool stutterAt(qint64 monoUs) const;
    // Maximum retained row count at the minimum supported interval, including both endpoints.
    static constexpr size_t capacity=maxBeforeS*millisecondsPerSecond/minIntervalMs+1;
private:
    StutterDetector detector_;
    QJsonObject latestStutter_;
    std::deque<QJsonObject> history_;
    // Keep detector onsets for the lifetime of their rows, independently
    // of marker release and without changing the original capture or replay.
    std::deque<qint64> stutters_;
    Samples held_;
    QString incidentId_;
    qint64 due_=0,precedingUs_=-1,precedingSeq_=-1,precedingJournalGaps_=-1;
    bool interrupted_=false;
};
QJsonObject readObject(const QString &file);
struct CaptureInfo {
    QJsonObject host;
    QByteArray fingerprint;
    QString error;
};
// A visitor receives one validated row at a time. Its private accumulation may
// only be published after the complete file and bundle manifest have passed.
using SampleVisitor=std::function<void(const QJsonObject &)>;
[[nodiscard]] CaptureInfo scanCapture(const QString &path,const SampleVisitor &visit,
                                      const QByteArray &expectedFingerprint={});
Capture replay(const QString &path,const QByteArray &expectedFingerprint={});
QString saveBundle(const Samples &rows,const QJsonObject &host,const QString &path);
QJsonObject describeCapture(const Capture &capture);
// Single pass over a JSONL file or bundle. No partial data on validation errors.
[[nodiscard]] QJsonObject describeCaptureFile(const QString &path);
}
