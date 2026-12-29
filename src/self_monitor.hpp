#pragma once
#include "capture.hpp"
#include "self_resources.hpp"
#include <condition_variable>
#include <mutex>
#include <thread>

namespace ktc {
// The event loop owns all fields except the synchronized sampler mailbox.
class SelfMonitor final {
public:
    ~SelfMonitor();
    void shutdown();
    void observe(const QJsonObject &row,const QJsonObject &readers);
    enum class Audience { Session, Local };
    [[nodiscard]] QJsonObject report(const IncidentRing &ring,qint64 ageMs,Audience audience=Audience::Session) const;
private:
    struct Measurement {
        SelfResources process;
        qint64 sampleBytes=0;
    };
    // Only the owner schedules work. Neither thread waits for I/O under this mutex.
    struct Sampler {
        mutable std::mutex mutex;
        std::condition_variable changed;
        Measurement completed;
        QJsonObject row;
        bool pending=false,closing=false;
        // While pending, time the request. Otherwise use the accepted procfs baseline.
        sample_clock::Stamp started;
        void run();
    } sampler_;
    // Declared after the mailbox so joining always precedes its destruction.
    std::jthread worker_;
    bool startFailed_=false;
    qint64 skipped_=0,lost_=0,journalLost_=0;
    qint64 previousEnd_=0,previousSeq_=0,segment_=-1;
    qint64 lastCycle_=-1,maxCycle_=-1,gaps_=0,overruns_=0;
    QJsonObject channels_;
};
}
