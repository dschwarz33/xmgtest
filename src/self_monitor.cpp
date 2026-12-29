#include "self_monitor.hpp"
#include "console_history_limits.h"
#include "quality.hpp"
#include "sampleclock.hpp"
#include "session.hpp"
#include <QJsonDocument>
#include <system_error>
#include <utility>
#include <algorithm>
#include <limits>

namespace ktc {
namespace {
void add(qint64 &total,qint64 count) {
    if (count>0) total+=std::min(count,std::numeric_limits<qint64>::max()-total);
}

QJsonObject qualitySummary(const QJsonObject &row,qint64 age,bool transport) {
    // Only the session client needs per-field expiry offsets. It can receive
    // a different sensor row by the time the second method returns.
    QJsonArray expiry;
    const auto fields=row.value("quality").toObject();
    int valid=0,stale=0,errors=0,unsupported=0,missing=0;
    for (auto it=fields.constBegin();it!=fields.constEnd();++it) {
        const auto meta=it.value().toObject();
        const auto state=meta["state"].toString();
        if (state=="error") ++errors;
        else if (state=="unsupported") ++unsupported;
        else if (state=="stale") ++stale;
        else if (state=="valid") {
            const auto remaining=quality::remainingMs(row,it.key());
            if (remaining<=0) ++missing;
            else if (!sessionFresh(age) || age>=remaining) ++stale;
            else {
                ++valid;
                if (transport) expiry.append(remaining);
            }
        }
        else ++missing;
    }
    QJsonObject counts{{"valid",valid},{"stale",stale},{"error",errors},{"unsupported",unsupported},{"unavailable",missing}};
    if (!expiry.isEmpty()) counts["expiry_ms"]=expiry;
    return counts;
}
}

void SelfMonitor::Sampler::run() {
    Measurement measurement;
    for (;;) {
        QJsonObject sample;
        {
            std::unique_lock lock(mutex);
            changed.wait(lock,[this]{return closing || pending;});
            if (closing) return;
            sample=std::exchange(row,{});
        }
        measurement.process.poll();
        const auto acquired=measurement.process.sampledAt();
        measurement.sampleBytes=acquired.valid()?QJsonDocument(sample).toJson(QJsonDocument::Compact).size():0;
        {
            std::lock_guard lock(mutex);
            if (closing) return;
            completed=measurement;
            started=acquired;
            pending=false;
        }
    }
}

SelfMonitor::~SelfMonitor() {shutdown();}
void SelfMonitor::shutdown() {
    {
        std::lock_guard lock(sampler_.mutex);
        sampler_.closing=true;
    }
    sampler_.changed.notify_one();
}

void SelfMonitor::observe(const QJsonObject &row,const QJsonObject &readers) {
    channels_=readers;
    const auto begin=row.value("begin_us").toInteger(-1);
    const auto end=row.value("mono_us").toInteger(-1);
    const auto seq=row.value("seq").toInteger(-1);
    const auto segment=row.value("segment").toInteger(-1);
    lastCycle_=begin>0 && end>=begin ? end-begin : -1;
    maxCycle_=std::max(lastCycle_,maxCycle_);
    if (segment>=0 && segment==segment_ && previousEnd_>0 && end>previousEnd_) {
        if (previousSeq_>0 && seq>previousSeq_) add(gaps_,seq-previousSeq_-1);
        if (std::chrono::microseconds(end-previousEnd_)>console::limits::gap) add(overruns_,1);
    }
    segment_=segment;
    previousSeq_=seq;
    previousEnd_=end;
    add(skipped_,row.value("skipped_gui").toInteger());
    add(lost_,row.value("gui_events_lost").toInteger());
    add(journalLost_,row.value("journal_dropped").toInteger());
    add(journalLost_,row.value("deferred_journal_dropped").toInteger());

    const auto now=sample_clock::currentStamp();
    if (!now.valid() || startFailed_) return;
    {
        std::lock_guard lock(sampler_.mutex);
        const auto age=sample_clock::ageUs(sampler_.started,now);
        if (sampler_.closing || sampler_.pending ||
            (age>=0 && std::chrono::microseconds(age)<self_limits::period)) return;
        // Bound the mailbox to one immutable input. No queued backlog at shutdown.
        sampler_.started=now;
        sampler_.row=row;
        sampler_.pending=true;
    }
    if (!worker_.joinable()) {
        try {
            worker_=std::jthread(&Sampler::run,&sampler_);
        } catch (const std::system_error &) {
            startFailed_=true;
            std::lock_guard lock(sampler_.mutex);
            sampler_.pending=false;
            sampler_.row={};
            return;
        }
    }
    sampler_.changed.notify_one();
}

QJsonObject SelfMonitor::report(const IncidentRing &ring,qint64 ageMs,Audience audience) const {
    const auto &history=ring.history();
    const auto latest=history.empty()?QJsonObject{}:history.back();
    const auto now=sample_clock::readUs(CLOCK_BOOTTIME);
    Measurement measurement;
    bool running;
    qint64 started;
    {
        std::lock_guard lock(sampler_.mutex);
        measurement=sampler_.completed;
        running=sampler_.pending && !sampler_.closing;
        started=sampler_.started.bootUs;
    }
    const auto waiting=running && started>=0 && now>=started ? sample_clock::millis(now-started) : -1;
    const auto numeric=[](qint64 n){return n>=0?QJsonValue(n):QJsonValue();};
    const auto rowBytes=measurement.sampleBytes;
    const auto first=history.empty()?-1:history.front().value("mono_us").toInteger(-1);
    const auto end=latest.value("mono_us").toInteger(-1);
    const auto span=first>=0 && end>=first?end-first:-1;
    const QJsonObject buffers{{"history_rows",qint64(history.size())},{"history_capacity",qint64(IncidentRing::capacity)},
        {"history_span_ms",numeric(sample_clock::millis(span))},{"held_rows",qint64(ring.rows().size())},
        {"history_json_bytes_estimate",rowBytes>0?QJsonValue(rowBytes*qint64(history.size())):QJsonValue()}};
    const QJsonObject delivery{{"last_cycle_us",numeric(lastCycle_)},{"max_cycle_us",numeric(maxCycle_)},
        {"sequence_gaps",gaps_},{"long_intervals",overruns_},{"skipped_gui",skipped_},
        {"gui_events_lost",lost_},{"journal_dropped",journalLost_},{"journal_gaps",latest.value("journal_gaps")}};
    const QJsonObject worker{{"start_failed",startFailed_},{"pending",running},{"pending_ms",numeric(waiting)},
        {"overdue",waiting<0?QJsonValue():QJsonValue(waiting>self_limits::maxAge.count())}};
    return {{"process",measurement.process.snapshot()},{"sampling",worker},{"buffers",buffers},{"delivery",delivery},
            {"seq",latest.value("seq")},{"age_ms",numeric(ageMs)},
            {"quality",qualitySummary(latest,ageMs,audience==Audience::Session)},{"readers",sessionFresh(ageMs)?channels_:QJsonObject{}}};
}
}
