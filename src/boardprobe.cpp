#include "boardprobe.hpp"
#include "telemetry.hpp"
#include "../driver/xne16a25.h"
#include <algorithm>
#include <utility>
#include <QDeadlineTimer>

namespace ktc::detail {
void BoardProbe::receive(int budgetMs) {
    QDeadlineTimer deadline(std::max(0,budgetMs),Qt::PreciseTimer);
    // The old child can finish after prefetch. Wait only inside this tick's
    // existing budget and consume the unsent request before attempting I/O.
    if (afterRetirement_ && channel_.finishRetirement(deadline)) {
        const auto query=std::exchange(afterRetirement_,std::nullopt);
        if (budgetMs>0 && deadline.hasExpired()) return;
        channel_.request(*query);
    }
    while (channel_.busy()) {
        auto data=channel_.receive(deadline);
        if (data.isEmpty()) return;
        if (data.contains("status")) {
            status_=data.take("status").toObject();
            checkedUs_=status_.value("mono_us").toInteger(monotonicUs());
        }
        if (data.contains("fans")) {
            pending_["fans"]=data["fans"];
            pending_["_states"]=data["_states"];
            pending_["_times"]=data["_times"];
        }
        if (data.contains("capabilities")) pending_["capabilities"]=data["capabilities"];
    }
}
void BoardProbe::prefetch(qint64 periodUs,bool rpm,bool capabilities,bool owned,bool rescan) {
    receive(0);
    owned_=owned;
    deferred_=rpm && channel_.busy();
    const bool check=!owned && (capabilities || !checkedUs_ || monotonicUs()-checkedUs_>=periodUs);
    if (rpm || check || capabilities) {
        const Query query{ReadGroup::Board,rpm,check,capabilities,rescan};
        if (owned && rpm && !channel_.finishRetirement()) afterRetirement_=query;
        else channel_.request(query);
    }
}
void BoardProbe::prime() {
    invalidate();
    prefetch(0,false);
    receive(primeBudgetMs);
}
QJsonObject BoardProbe::collect(QJsonObject *raw,int budgetMs) {
    receive(budgetMs);
    afterRetirement_.reset();
    auto reply=std::exchange(pending_,{});
    // A longer CHECK may still own the device when the next prefetch is due.
    // Only reuse the last observation within its original cache-adjusted age.
    // Never reuse it for active control, failures, or across a transition.
    if (raw && !owned_ && (channel_.busy() || deferred_) && !reply.contains("fans")) {
        for (auto it=lastRpm_.constBegin();it!=lastRpm_.constEnd();++it)
            reply[it.key()]=it.value();
    }
    deferred_=false;
    if (raw && reply.contains("fans")) {
        lastRpm_=reply;
        lastRpm_.remove("capabilities");
    }
    if (raw) {
        auto rpm=reply["fans"].toObject();
        auto states=reply["_states"].toObject();
        const auto times=reply["_times"].toObject();
        const auto now=monotonicUs();
        // Never pass outdated RPM feedback to a live curve.
        for (auto it=rpm.begin();it!=rpm.end();) {
            const auto key="fans."+it.key();
            const auto cache=it.key().startsWith(KTC_DRIVER " ")?KTC_CACHE_MS:0;
            const auto stamp=times.value(key).toInteger(-1);
            if (stamp<=0 || stamp>now || now-stamp>(curve::maxAgeMs-cache)*usPerMs) {
                states[key]="stale";
                it=rpm.erase(it);
            } else ++it;
        }
        raw->insert("fans",rpm);
        const auto merge=[&](const char *field,const QJsonObject &values) {
            auto obj=raw->value(field).toObject();
            for (auto i=values.begin();i!=values.end();++i) obj[i.key()]=i.value();
            raw->insert(field,obj);
        };
        merge("_times",times);
        merge("_states",states);
    }
    return reply["capabilities"].toObject();
}
void BoardProbe::invalidate(const QJsonObject &replacement) {
    channel_.invalidate();
    afterRetirement_.reset();
    pending_={};
    lastRpm_={};
    deferred_=false;
    status_=replacement;
    checkedUs_=replacement.value("mono_us").toInteger();
}
}
