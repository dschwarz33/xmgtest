#include "stutter.hpp"
#include "telemetry.hpp"
#include <cassert>

namespace {
using namespace ktc;
QJsonObject frame(int seq,int fps=100,double gap=12,int periodMs=defaultIntervalMs) {
    const qint64 at=seq*periodMs*usPerMs;
    QJsonObject row{{"seq",seq},{"mono_us",at},{"boot_id","boot"},{"session_id","test"},
                    {"segment",0},{"time","2026-12-12T22:15:34.123Z"},{"present","measured"},
                    {"fps",fps},{"worst_ms",gap},{"cpu_mhz",605},{"cpu_c",71},{"cpu_w",29},
                    {"gpu_c",68},{"gpu_w",123},{"gpu_thermal",false},{"amd_status",2048}};
    QJsonObject quality;
    for (const auto &key:row.keys()) {
        const bool game=key=="present" || key=="fps" || key=="worst_ms";
        quality[key]=QJsonObject{{"state","valid"},{"source",game?"XPresent":"fixture"},
                                 {"unit",expectedUnit(key)},{"age_ms",0},{"mono_us",at}};
    }
    row["quality"]=quality;
    return row;
}
void changeQuality(QJsonObject &row,const QString &key,const QString &field,const QJsonValue &value) {
    auto all=row["quality"].toObject();
    auto q=all[key].toObject();
    q[field]=value;
    all[key]=q;
    row["quality"]=all;
}

StutterDetector warm(int fps=100,int periodMs=defaultIntervalMs) {
    StutterDetector detector;
    for (int i=1;i<=4;++i)
        assert(detector.push(frame(i,fps,double(millisecondsPerSecond)/fps,periodMs)).isEmpty());
    return detector;
}

void thresholds() {
    // A jittery one-second timer still gives an unbiased median of the previous four rates.
    StutterDetector detector;
    const int rates[]={110,98,80,102,46};
    Samples rows;
    QJsonObject event;
    for (int i=0;i<5;++i) {
        rows.push_back(frame(i+1,rates[i],i==4?26.175:14,1002));
        event=detector.push(rows.back());
        if (i<4) assert(event.isEmpty());
    }
    assert(event["kind"]=="stutter" && event["source"]=="XPresent" && event["reason"]=="fps_drop");
    assert(event["boot_id"]=="boot" && event["time"]==rows.back()["time"] && event["mono_us"]==rows.back()["mono_us"]);
    assert(event["baseline_fps"]==100 && event["fps"]==46 && event["worst_ms"]==26.175);
    assert(event["cpu_mhz"]==605 && event["gpu_w"]==123 && event["cpu_w"]==29 && event["gpu_c"]==68);
    assert(event["gpu_thermal"]==false && event["gpu_power_cap"].isNull());
    assert(event["amd_flags"].toArray().contains("EDC_CPU"));
    const auto report=gameplaySummary(rows);
    assert(report==detector.summary());
    assert(report["valid_intervals"]==5 && report["evaluated_intervals"]==1);
    assert(report["incidents"]==1 && report["with_low_clock"]==1 && report["with_valid_clock"]==1);
    assert(report["examples"].toArray().first().toObject()==event);
    assert(warm().push(frame(5,100,50))["reason"]=="frame_gap");
    assert(warm().push(frame(5,60,25))["reason"]=="fps_drop");
    assert(warm().push(frame(5,61,25)).isEmpty());
    assert(warm().push(frame(5,60,24.99)).isEmpty());
    assert(warm().push(frame(5,100,49.99)).isEmpty());
    assert(warm(20).push(frame(5,20,51)).isEmpty());
    assert(warm(40).push(frame(5,40,62.49)).isEmpty());
    assert(warm(40).push(frame(5,40,62.5))["reason"]=="frame_gap");
    assert(warm(50).push(frame(5,30,39.99)).isEmpty());
    assert(warm(50).push(frame(5,30,40))["reason"]=="fps_drop");
    assert(warm(100,minIntervalMs).push(frame(5,30,90,minIntervalMs)).isEmpty());
    assert(gameplaySummary({})["incidents"].isNull());
    assert(warm().summary()["incidents"].isNull());
    assert(gameplaySummary({frame(1),frame(2),frame(3),frame(4),frame(5)})["incidents"]==0);
}

void breaks() {
    auto continued=warm();
    auto blank=frame(5);
    blank["present"]="no_events";
    blank["fps"]=QJsonValue::Null;
    blank["worst_ms"]=QJsonValue::Null;
    assert(continued.push(blank).isEmpty());
    assert(continued.push(frame(6,60,710)).isEmpty());
    assert(continued.summary()["gaps_after_no_events"]==1);
    assert(continued.summary()["max_gap_after_no_events_ms"]==710);
    assert(continued.summary()["incidents"].isNull());
    const auto reset=[](const QJsonObject &bad) {
        auto detector=warm();
        assert(detector.push(bad).isEmpty());
        assert(detector.push(frame(6,40,110)).isEmpty());
        assert(detector.summary()["evaluated_intervals"]==0);
    };
    for (const auto *status:{"no_focused_poe2","focus_changed","no_events","attached","unavailable"}) {
        auto row=frame(5,40,100);
        row["present"]=status;
        reset(row);
    }
    for (const auto *field:{"present","fps","worst_ms"}) {
        for (const auto *key:{"state","source","unit","age_ms"}) {
            auto row=frame(5,40,100);
            changeQuality(row,field,key,QString(key)=="age_ms"?QJsonValue(curve::maxAgeMs+1):QJsonValue("stale"));
            reset(row);
        }
    }
    for (const auto *key:{"session_id","boot_id","segment","seq","mono_us","skipped_gui"}) {
        auto row=frame(5,40,100);
        row[key]=9;
        if (QString(key).endsWith("_id")) row[key]="changed";
        reset(row);
    }
    reset(frame(5,40,100,1000));
    reset(frame(5,0,100));
    reset(frame(5,40,0));
    reset({});
}

void evidenceAndRecovery() {
    auto bad=frame(5,45,80);
    changeQuality(bad,"cpu_mhz","state","stale");
    changeQuality(bad,"gpu_c","age_ms",curve::maxAgeMs+1);
    bad["amd_status"]=-1;
    bad["gpu_thermal"]=0;
    auto detector=warm();
    const auto event=detector.push(bad);
    for (const auto *key:{"cpu_mhz","gpu_c","gpu_thermal","amd_status","cpu_limit_mhz"})
        assert(event[key].isNull());
    assert(detector.summary()["with_low_clock"].isNull());
    assert(detector.push(frame(6,45,80)).isEmpty());
    assert(detector.push(frame(7)).isEmpty());
    assert(detector.push(frame(8,45,80)).isEmpty());
    assert(detector.summary()["incidents"]==1);
    for (int i=9;i<36;i+=3) {
        assert(detector.push(frame(i)).isEmpty());
        assert(detector.push(frame(i+1)).isEmpty());
        auto row=frame(i+2,90,75);
        row["cpu_mhz"]=lowClockMHz;
        assert(!detector.push(row).isEmpty());
    }
    const auto report=detector.summary();
    assert(report["incidents"]==10 && report["examples"].toArray().size()==5);
    assert(report["with_low_clock"]==0 && report["with_valid_clock"]==9);
}
}

int main() { thresholds(); breaks(); evidenceAndRecovery(); }
