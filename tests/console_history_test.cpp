#include "console_history.hpp"
#include "console_history_limits.h"
#include "history_events_limits.h"
#include <cassert>
#include <QJsonDocument>
#include <limits>
using namespace ktc;
using namespace ktc::console;

namespace {
QJsonObject row(qint64 seq,qint64 ms,int segment=0) {
    const auto time=ms*usPerMs;
    const auto mhz=seq==5?600:4300;
    return {{"schema",telemetrySchema},{"mono_us",time},{"segment",segment},{"session_id","test"},
        {"seq",seq},{"boot_id","hidden"},{"journal","private"},{"cpu_mhz",mhz},
        {"quality",QJsonObject{{"cpu_mhz",QJsonObject{{"state","valid"},{"source","CPPC/L3"},
            {"mono_us",time},{"unit",expectedUnit("cpu_mhz")},{"age_ms",0}}}}}};
}
SessionView session(const IncidentRing &ring) {
    return {{{"sample",ring.history().back()}},{":1.1","test"}};
}
QJsonObject collect(const IncidentRing &ring,int seconds,Detail detail=Detail::Samples) {
    const auto end=ring.history().back()["mono_us"].toInteger();
    return collectHistory(session(ring),seconds,detail,false,[&](qint64 cursor){
        return historyPage(ring,"test",seconds,end,cursor);
    });
}
void history() {
    IncidentRing ring;
    assert(!historyPage(ring,"test",1,1000,0)["ok"].toBool());
    for (int i=1;i<=61;++i) ring.push(row(i,i*defaultIntervalMs));
    const auto partial=collect(ring,maxBeforeS);
    assert(partial["ok"]==true && partial["complete"]==false && partial["covered_start"]==false);
    assert(partial["summary"]["samples"]==61 && partial["summary"]["cpu_near_600mhz"]["true_count"]==1);
    assert(!QJsonDocument(partial).toJson().contains("hidden") && !QJsonDocument(partial).toJson().contains("private"));
    const auto full=collect(ring,30);
    assert(full["complete"]==true && full["samples"].toArray().size()==61 && full["gaps"]==0);
    assert(full["samples"][0]["offset_ms"]==-30000 && full["samples"][60]["offset_ms"]==0);
    assert(!full["samples"][0].toObject().contains("age_ms"));
    const auto events=collect(ring,30,Detail::Events);
    assert(events["events"].toArray().size()==1 && events["events"][0]["seq"]==5 && events["summary"]==full["summary"]);
    const auto summary=collect(ring,30,Detail::Summary);
    assert(summary["summary"]==full["summary"] && !summary.contains("samples"));
    auto lossy=ring;
    auto last=row(62,31000);
    last["events"]=QJsonArray{QJsonObject{{"kind","overflow"},{"source","PowerProfiles"},
                                     {"mono_us",31000*usPerMs},{"boot_id","hidden"}}};
    lossy.push(last);
    const auto missing=collect(lossy,30);
    assert(missing["complete"]==false && missing["overflow_samples"]==1 && missing["omitted_events"]==0);
    const auto anchor=ring.history().back()["mono_us"].toInteger();
    assert(historyPage(ring,"other",30,anchor,0)["ok"]==false);
    assert(historyPage(ring,"test",30,anchor,-1)["ok"]==false);
    assert(historyPage(ring,"test",30,anchor,1)["ok"]==false);
    assert(historyPage(ring,"test",30,anchor-1,0)["ok"]==false);
    assert(historyPage(ring,"test",301,anchor,0)["ok"]==false);
    assert(ring.mark(30,0,anchor));
    const auto held=ring.rows();
    const auto view=session(ring);
    int calls=0;
    auto fetch=[&](qint64 cursor){
        auto p=historyPage(ring,"test",30,anchor,cursor);
        ++calls;
        ring.push(row(61+calls,(61+calls)*defaultIntervalMs));
        return p;
    };
    const auto pinned=collectHistory(view,30,Detail::Samples,false,fetch);
    assert(calls>1 && pinned==full && ring.rows()==held);
    assert(!collectHistory(view,30,Detail::Samples,true,fetch)["ok"].toBool());
    assert(!collectHistory(view,30,Detail::Samples,false,[&](qint64){
        return historyPage(ring,"test",30,anchor,0);
    })["ok"].toBool());
    for (const auto *key:{"seq","session_id","segment","mono_us"}) {
        const auto wrong=collectHistory(view,30,Detail::Events,false,[&](qint64 cursor){
            auto page=historyPage(ring,"test",30,anchor,cursor);
            if (cursor) {
                auto rows=page.value("rows").toArray();
                auto first=rows.at(0).toObject();
                first[key]=0;
                if (QString(key)=="segment") first[key]=1;
                rows[0]=first;
                page["rows"]=rows;
            }
            return page;
        });
        assert(wrong["ok"]==false && !wrong.contains("events"));
    }
    const auto cut=collectHistory(view,30,Detail::Samples,false,[&](qint64 cursor){
        auto p=historyPage(ring,"test",30,anchor,cursor);
        ring.push(row(100,40000,1));
        return p;
    });
    assert(cut["ok"]==false && !cut.contains("samples") && ring.rows()==held);
}

void retention() {
    IncidentRing ring;
    for (int i=1;i<=1600;++i) ring.push(row(i,i*minIntervalMs));
    const auto data=collect(ring,maxBeforeS,Detail::Summary);
    assert(data["complete"]==true && data["summary"]["samples"]==qint64(IncidentRing::capacity));
    ring.push(row(1601,320250));
    assert(collect(ring,maxBeforeS,Detail::Summary)["complete"]==true);
    ring.push(row(1604,323500));
    auto gap=collect(ring,10);
    assert(gap["complete"]==false && gap["gaps"]==2 && gap["long_intervals"]==1);
    ring.push(row(1605,324000,1));
    gap=collect(ring,10);
    assert(gap.value("summary")["samples"]==1 && gap["covered_start"]==false);
}

void displacedStart() {
    IncidentRing ring;
    for (int i=1;i<=maxBeforeS+1;++i) {
        auto point=row(i,i*millisecondsPerSecond);
        if (i==1) point["events"]=QJsonArray{eventAt(point,"kernel_gpu","journal","private")};
        ring.push(point);
    }
    const auto view=session(ring);
    const auto end=ring.history().back()["mono_us"].toInteger();
    const auto pinned=[&] {
        return collectHistory(view,maxBeforeS,Detail::Events,false,[&](qint64 cursor){
            return historyPage(ring,"test",maxBeforeS,end,cursor);
        });
    };
    const auto initial=pinned();
    assert(initial["complete"]==true && initial["events"][0]["seq"]==1);
    for (int i=maxBeforeS+2;i<=maxBeforeS+3;++i) {
        ring.push(row(i,i*millisecondsPerSecond));
        const auto stale=pinned();
        assert(stale["ok"]==false && !stale.contains("events") && !stale.contains("summary"));
    }
}

void journalGaps() {
    IncidentRing ring;
    // Include an increase on the first row after a page boundary. An old loss
    // before the first row, and repeated delivery of the total, do not count.
    const auto count=2*limits::pageRows;
    for (int i=1;i<=count;++i) {
        auto point=row(i+10,i*millisecondsPerSecond);
        const auto gaps=i==1 ? 1 : (i<=limits::pageRows ? 4 : (i<count ? 6 : 7));
        point["journal_gaps"]=gaps;
        ring.push(point);
    }
    const auto report=collect(ring,count-1,Detail::Events);
    assert(report["ok"]==true && report["complete"]==false && report["journal_gaps"]==6);
    assert(report["omitted_events"]==0 && report["overflow_samples"]==0);
    assert(report["events"].toArray().size()==3);
    assert(report["events"][0]["activity"]["journal_gaps"]==3);
    assert(report["events"][1]["activity"]["journal_gaps"]==2);
    assert(report["events"][2]["activity"]["journal_gaps"]==1);
    const auto summary=collect(ring,count-2,Detail::Summary);
    assert(summary["journal_gaps"]==3 && summary["complete"]==false);
    auto next=row(count+11,(count+1)*millisecondsPerSecond);
    next["journal_gaps"]=7;
    ring.push(next);
    const auto quiet=collect(ring,1,Detail::Events);
    assert(quiet["complete"]==true && quiet["journal_gaps"]==0 && quiet["events"].toArray().isEmpty());

    // The entire first page can be evicted after delivery. Its last sample
    // is still the baseline for the first unread row, now at the ring head.
    const auto view=session(ring);
    const auto paged=collectHistory(view,count,Detail::Events,false,[&](qint64 cursor) {
        const auto page=historyPage(ring,"test",count,(count+1)*usPerSecond,cursor);
        if (!cursor) ring.push(row(1000,(maxBeforeS+limits::pageRows+1)*millisecondsPerSecond));
        return page;
    });
    assert(paged["ok"]==true && paged["journal_gaps"]==6 && paged["events"].toArray().size()==3);
    assert(paged["events"][1]["activity"]["journal_gaps"]==2);
}

void invalidCounters() {
    IncidentRing ring;
    ring.push(row(1,1000));
    ring.push(row(2,2000));
    for (const auto *key:{"journal_gaps","omitted"}) {
        for (const auto &invalid:QJsonArray{-1,"1",std::numeric_limits<qint64>::max()}) {
            const auto response=collectHistory(session(ring),1,Detail::Events,false,[&](qint64 cursor){
                auto page=historyPage(ring,"test",1,2*usPerSecond,cursor);
                auto rows=page.value("rows").toArray();
                for (int i=0;i<2;++i) {
                    auto sample=rows.at(i).toObject();
                    sample["activity"]=QJsonObject{{key,i ? invalid : QJsonValue(1)}};
                    rows[i]=sample;
                }
                page["rows"]=rows;
                return page;
            });
            assert(response["ok"]==false && !response.contains("events"));
        }
    }
}

void overflow() {
    IncidentRing ring;
    ring.push(row(10,1000));
    auto network=row(11,2000);
    network["network"]=QJsonObject{{"events",QJsonArray{"overflow","private"}}};
    ring.push(network);
    const auto loss=collect(ring,1,Detail::Events);
    assert(loss["complete"]==false && loss["overflow_samples"]==1 && loss["omitted_events"]==0);
    assert(loss["events"].toArray().size()==1 && !QJsonDocument(loss).toJson().contains("private"));
    assert(loss["events"][0]["activity"]["events"][0]["kind"]=="network_overflow");
    auto burst=row(12,3000);
    QJsonArray events{eventAt(burst,"overflow","PowerProfiles","private")};
    for (int i=0;i<2*limits::historyEventCount;++i)
        events.append(eventAt(burst,"energy_changed","D-Bus","private"));
    burst["events"]=events;
    ring.push(burst);
    const auto report=collect(ring,2,Detail::Summary);
    assert(report["complete"]==false && report["overflow_samples"]==2);
    assert(report["omitted_events"]==events.size()-limits::historyEventCount);

    auto mixed=row(13,4000);
    mixed["network"]=network["network"];
    mixed["journal_dropped"]=3;
    mixed["events"]=QJsonArray{eventAt(mixed,"network_overflow","network","private"),
                              eventAt(mixed,"overflow","journal","private")};
    ring.push(mixed);
    const auto combined=collect(ring,1,Detail::Events);
    assert(combined["overflow_samples"]==2 && combined["omitted_events"]==report["omitted_events"].toInteger()+3);
    assert(combined["events"][1]["activity"]["events"].toArray().size()==2);
}

void stutter() {
    for (bool existing:{false,true}) {
        IncidentRing ring;
        for (int i=1;i<=6;++i) {
            auto point=row(i+10,i*millisecondsPerSecond);
            point["fps"]=i>=5?30:100;
            point["worst_ms"]=i>=5?110:12;
            point["present"]="measured";
            auto quality=point["quality"].toObject();
            for (const auto *key:{"fps","worst_ms","present"})
                quality[key]=QJsonObject{{"state","valid"},{"source","XPresent"},
                    {"unit",expectedUnit(key)},{"mono_us",i*usPerSecond},{"age_ms",0}};
            point["quality"]=quality;
            if (i==5 && existing) point["events"]=QJsonArray{eventAt(point,"stutter","XPresent","private")};
            ring.push(point);
            if (i==5) {
                assert(ring.mark(0,0,i*usPerSecond,MarkSource::Stutter));
                ring.release();
            }
        }
        // The baseline lies outside the query. A marker release and another
        // slow interval cannot erase or duplicate the original onset.
        const auto report=collect(ring,1,Detail::Events);
        assert(report["complete"]==true && report["activity_samples"]==1 && report["events"].toArray().size()==1);
        const auto events=report["events"][0]["activity"]["events"].toArray();
        assert(events.size()==1 && events[0]["kind"]=="stutter" && events[0]["mono_us"]==5*usPerSecond);
        assert(events[0].toObject().size()==2 && !QJsonDocument(report).toJson().contains("private"));
        assert(collect(ring,1)["samples"][0]["activity"]["events"]==events);
        ring.push(row(17,5000,1));
        assert(collect(ring,1,Detail::Events)["events"].toArray().isEmpty());
    }
}
}
int main() {history();retention();displacedStart();journalGaps();invalidCounters();overflow();stutter();}
