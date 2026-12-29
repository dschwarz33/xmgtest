#include "console_metrics.hpp"
#include "telemetry.hpp"
#include "../driver/xne16a25.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <cassert>
#include <limits>

namespace {
using ktc::console::Statistics;
using ktc::console::compact;
constexpr auto stamp=4*ktc::usPerSecond;
constexpr auto fan1=KTC_DRIVER " fan1";
constexpr auto fan2=KTC_DRIVER " fan2";

QJsonObject base() {
    return {{"schema",ktc::telemetrySchema},{"mono_us",stamp},{"seq",7},{"segment",0},
        {"session_id","session"},{"time","2026-03-26T14:32:10.000Z"},{"boot_id","private"},
        {"events",QJsonArray{"private"}},{"energy",QJsonObject{{"profile","private"}}}};
}

void sensor(QJsonObject &row,const QString &key,QJsonValue value,int age=0,int cache=0) {
    auto quality=row.value("quality").toObject();
    quality[key]=QJsonObject{{"state","valid"},{"source","private"},{"unit",ktc::expectedUnit(key)},
        {"mono_us",stamp-qint64(age)*ktc::usPerMs},{"age_ms",age},{"cache_ms",cache}};
    row["quality"]=quality;
    if (key.startsWith("fans.")) {
        auto fans=row.value("fans").toObject();
        fans[key.sliced(QStringLiteral("fans.").size())]=value;
        row["fans"]=fans;
    } else row[key]=value;
}

void projection() {
    auto row=base();
    sensor(row,"cpu_c",72);
    sensor(row,"ccd1_c",67);
    sensor(row,"ccd2_c",56);
    sensor(row,"cpu_w",0);
    sensor(row,"gpu_w",28.5);
    sensor(row,"gpu_enforced_limit_w",95);
    sensor(row,"cpu_boost",false);
    sensor(row,"ac_online",true);
    sensor(row,"profile","balanced");
    sensor(row,"fan_mode","mainboard");
    sensor(row,"fan_errno",-11);
    sensor(row,"fans." KTC_DRIVER " fan1",0,0,KTC_CACHE_MS);
    sensor(row,"fans." KTC_DRIVER " fan2",KTC_MAX_RPM+1);
    sensor(row,"fans.private",3200);
    sensor(row,"fps",60);
    sensor(row,"worst_ms",50);
    sensor(row,"gpu_pct",101);
    row["gpu_c"]=59;
    const auto out=compact(row,0);
    assert(out["seq"]==7 && out["segment"]==0 && out["age_ms"]==0);
    assert(out["time"]==row["time"] && out["mono_us"]==stamp && out["session_id"]=="session");
    assert(out["cpu_c"]==72 && out["ccd1_c"]==67 && out["ccd2_c"]==56);
    assert(out["cpu_w"]==0 && out["cpu_gpu_w"]==28.5 && out["gpu_enforced_limit_w"]==95);
    assert(out["cpu_boost"]==false && out["ac_online"]==true && out["profile"]=="balanced");
    assert(out["fan_mode"]=="mainboard" && out["fan_errno"]==-11);
    assert(out["fans"][fan1]==0 && out["fans"][fan2].isNull());
    assert(out["fps"]==60 && out["worst_ms"]==50 && out["gpu_pct"].isNull() && out["gpu_c"].isNull());
    assert(!QJsonDocument(out).toJson().contains("private"));
    sensor(row,"cpu_epp","0");
    assert(compact(row,0)["cpu_epp"]=="0");
    sensor(row,"cpu_epp","balance_power");
    assert(compact(row,0)["cpu_epp"]=="balance_power");
    sensor(row,"cpu_epp","256");
    assert(compact(row,0)["cpu_epp"].isNull());
    for (const auto *key:{"profile","fan_mode","cpu_epp"}) sensor(row,key,"private");
    const auto filtered=compact(row,0);
    assert(filtered["profile"].isNull() && filtered["fan_mode"].isNull() && filtered["cpu_epp"].isNull());
    assert(!QJsonDocument(filtered).toJson().contains("private"));
}

void freshness() {
    auto row=base();
    sensor(row,"cpu_c",62,10);
    sensor(row,"cpu_w",29,10);
    sensor(row,"gpu_w",60);
    sensor(row,"profile","balanced");
    sensor(row,"fans." KTC_DRIVER " fan1",2300,0,KTC_CACHE_MS);
    constexpr auto fresh=ktc::curve::maxAgeMs;
    assert(compact(row,fresh-KTC_CACHE_MS).value("fans")[fan1]==2300);
    assert(compact(row,fresh-KTC_CACHE_MS+1).value("fans")[fan1].isNull());
    assert(compact(row,fresh-10)["cpu_c"]==62);
    const auto stale=compact(row,fresh-9);
    assert(stale["cpu_c"].isNull() && stale["gpu_w"]==60 && stale["cpu_gpu_w"].isNull());
    assert(compact(row,fresh+1)["profile"]=="balanced");
    assert(compact(row,-1)["cpu_c"].isNull() && compact(row,-1)["age_ms"].isNull());
    assert(compact(row,std::numeric_limits<qint64>::max())["profile"].isNull());
    row["mono_us"]=stamp-ktc::usPerMs;
    assert(compact(row,0)["cpu_c"].isNull());
    row["mono_us"]=stamp;
    row.remove("schema");
    assert(compact(row,0)["cpu_c"].isNull());
    row["schema"]=ktc::telemetrySchema+1;
    assert(compact(row,0)["cpu_c"].isNull());
}

void clocks() {
    auto row=base();
    for (const int mhz:{549,550,600,650,651,1000,1001}) {
        sensor(row,"cpu_mhz",mhz);
        sensor(row,"core_mhz",QJsonArray{QJsonValue(),mhz,4200});
        const auto out=compact(row,0);
        const bool near=mhz>=550 && mhz<=650;
        assert(out["cpu_near_600mhz"]==near && out["core_near_600mhz"]==near);
        assert(out["cpu_le_1000mhz"]==(mhz<=1000) && out["core_le_1000mhz"]==(mhz<=1000));
        assert(out["core_min_mhz"]==mhz);
    }
    sensor(row,"cpu_mhz",4400);
    sensor(row,"core_mhz",QJsonArray{0,"600",ktc::maxCoreMHz+1,430,600});
    const auto out=compact(row,0);
    assert(out["core_min_mhz"]==430 && out["core_near_600mhz"]==true && out["cpu_near_600mhz"]==false);
    const auto stale=compact(row,ktc::curve::maxAgeMs+1);
    assert(stale["core_min_mhz"].isNull() && stale["core_near_600mhz"].isNull());
    sensor(row,"cpu_mhz",0);
    sensor(row,"core_mhz",QJsonArray{0,-1,"600",ktc::maxCoreMHz+1});
    const auto missing=compact(row,0);
    assert(missing["cpu_le_1000mhz"].isNull() && missing["core_le_1000mhz"].isNull());
    QJsonArray excess;
    for (int i=0;i<=ktc::maxLogicalCpus;++i) excess.append(600);
    sensor(row,"core_mhz",excess);
    assert(compact(row,0)["core_min_mhz"].isNull());
}

void policy() {
    auto row=base();
    const QJsonObject entry{{"cpus","0 2"},{"id","policy0"},{"max_khz",4'300'000}};
    QJsonObject snapshot{{"mono_us",stamp},{"full_mono_us",stamp},{"coverage","complete"},
                         {"policies",QJsonArray{entry}}};
    row["cpu_policy"]=snapshot;
    const auto out=compact(row,0);
    assert(out["cpu0_limit_mhz"]==4300 && out["cpu_limit_mhz"].isNull());
    assert(compact(row,ktc::curve::maxAgeMs+1)["cpu0_limit_mhz"].isNull());
    sensor(row,"cpu_limit_mhz",3900);
    snapshot["coverage"]="partial";
    row["cpu_policy"]=snapshot;
    const auto partial=compact(row,0);
    assert(partial["cpu0_limit_mhz"].isNull() && partial["cpu_limit_mhz"]==3900);
    snapshot["coverage"]="complete";
    snapshot["state"]="stale";
    row["cpu_policy"]=snapshot;
    assert(compact(row,0)["cpu0_limit_mhz"].isNull());
}

void stats() {
    Statistics series;
    const auto empty=series.result();
    assert(empty["samples"]==0 && empty["cpu_w"].isNull() && empty["gpu_power_cap"].isNull());
    assert(empty["fans"][fan1].isNull() && empty["amd_flags"].isNull());
    auto row=base();
    sensor(row,"cpu_w",20);
    sensor(row,"cpu_mhz",600);
    sensor(row,"gpu_power_cap",false);
    sensor(row,"amd_status",0);
    sensor(row,"fans." KTC_DRIVER " fan1",2000);
    const auto first=compact(row,0);
    assert(first["amd_flags"].isArray() && first["amd_flags"].toArray().isEmpty());
    series.append(first);
    sensor(row,"cpu_w",0);
    sensor(row,"cpu_mhz",4000);
    sensor(row,"gpu_power_cap",true);
    sensor(row,"amd_status",2048);
    const auto second=compact(row,0);
    assert(second["amd_flags"].toArray()==QJsonArray{"EDC_CPU"});
    series.append(second);
    series.append(compact(base(),0));
    const auto result=series.result();
    assert(result["samples"]==3 && result["cpu_w"]["count"]==2);
    assert(result["cpu_w"]["min"]==0 && result["cpu_w"]["max"]==20 && result["cpu_w"]["mean"]==10);
    assert(result["gpu_power_cap"]["count"]==2 && result["gpu_power_cap"]["true_count"]==1);
    assert(result["cpu_near_600mhz"]["true_count"]==1 && result["core_near_600mhz"].isNull());
    assert(result["amd_flags"]["count"]==2 && result["amd_flags"]["detections"]["EDC_CPU"]==1);
    assert(result["fans"][fan1]["mean"]==2000 && result["fans"][fan2].isNull());
    assert(result["gpu_w"].isNull() && result["cpu_gpu_w"].isNull());
    constexpr int repetitions=1024;
    for (int i=0;i<repetitions;++i) {
        const auto label=QStringLiteral("private%1").arg(i);
        series.append({{label,i},{"fans",QJsonObject{{label,i}}},{"amd_flags",QJsonArray{label}},
                       {"amd_status",-1},{"cpu_w",false},{"gpu_power_cap",1}});
    }
    const auto finalState=series.result();
    assert(finalState["samples"]==3+repetitions && finalState["cpu_w"]==result["cpu_w"]);
    assert(finalState["gpu_power_cap"]==result["gpu_power_cap"] && finalState["amd_flags"]==result["amd_flags"]);
    assert(!QJsonDocument(finalState).toJson().contains("private"));
}
}

int main() {
    projection();
    freshness();
    clocks();
    policy();
    stats();
    return 0;
}
