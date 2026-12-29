#pragma once
#include "session.hpp"
#include <utility>

namespace ktc::detail {
// The watch event loop owns both this frame and its ring. Bind the boot
// timestamp before collecting data, never when the completed row arrives.
class WatchSample final {
public:
    [[nodiscard]] const QJsonObject &row() const {return row_;}
    [[nodiscard]] qint64 recordedBootUs() const {return recordedBootUs_;}
    [[nodiscard]] qint64 ageMs() const {
        if (clockBoundary(row_)) return -1;
        // Unlike a remote receipt time, our acquisition timestamp pairs
        // both clocks. Reject even a suspend shorter than maxIntervalMs.
        const sample_clock::Stamp stamp{row_.value("mono_us").toInteger(-1),recordedBootUs_};
        return sample_clock::millis(sample_clock::ageUs(stamp,sample_clock::currentStamp()));
    }
    [[nodiscard]] bool fresh() const {return sessionFresh(ageMs());}
    [[nodiscard]] QJsonObject current() const {return fresh()?row_:QJsonObject{};}

    [[nodiscard]] bool accept(QJsonObject row,qint64 startedBootMs,IncidentRing &ring) {
        row_=std::move(row);
        recordedBootUs_=completedBootMs(row_,startedBootMs)*usPerMs;
        // The collector already removed the sensor values at a boundary.
        // Retain its journal messages and loss counters, even after sleep.
        if (!clockBoundary(row_) && !fresh()) {
            ring.interrupt();
            row_={};
            return false;
        }
        ring.push(row_);
        return true;
    }

    bool mark(IncidentRing &ring,int before,int after,MarkSource source=MarkSource::Manual) const {
        const auto now=monotonicUs();
        return fresh() && ring.mark(before,after,now,source);
    }
private:
    QJsonObject row_;
    qint64 recordedBootUs_=-1;
};
}
