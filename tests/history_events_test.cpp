#include "console_metrics.hpp"
#include "history_events.hpp"
#include "history_events_limits.h"
#include "telemetry.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <cassert>
#include <limits>

namespace {
using ktc::console::compact;
using ktc::console::historyEvents;

QJsonObject probe() {
    return {{"schema",ktc::telemetrySchema},{"mono_us",100},{"boot_id","private-boot"},
            {"session_id","private-session"},{"segment",0},{"seq",7},{"events",QJsonArray{}}};
}
QJsonObject project(const QJsonObject &row) {
    return historyEvents(row,compact(row,0));
}
void reading(QJsonObject &row,const QString &key,const QString &source,const QJsonValue &value) {
    auto quality=row.value("quality").toObject();
    quality[key]=QJsonObject{{"state","valid"},{"source",source},{"unit",ktc::expectedUnit(key)},
                             {"mono_us",row["mono_us"]},{"age_ms",0}};
    row["quality"]=quality;
    row[key]=value;
}
void flagsAndQuality() {
    auto row=probe();
    assert(project(row).isEmpty());
    reading(row,"cpu_c","hwmon/CPU",90);
    reading(row,"gpu_c","NVML",85);
    reading(row,"cpu_mhz","CPPC/L3",600);
    reading(row,"core_mhz","CPPC",QJsonArray{600,4300});
    reading(row,"gpu_power_cap","NVML",true);
    reading(row,"gpu_power_brake","NVML",true);
    reading(row,"gpu_thermal","NVML",true);
    reading(row,"fan_errno","ktc_xmg/ABI1",-11);
    reading(row,"amd_status","amd_metrics",1);
    row["diagnoses"]=ktc::evidence(row);
    row["events"]=row.value("diagnoses");
    const auto out=project(row);
    const auto flags=out["flags"].toArray();
    for (const auto *name:{"cpu_warm","gpu_warm","cpu_near_600mhz","core_near_600mhz",
        "cpu_le_1000mhz","core_le_1000mhz","gpu_power_cap","gpu_power_brake","gpu_thermal",
        "amd_status_nonzero","amd_SPL","fan_error"}) assert(flags.contains(name));
    assert(!out.contains("omitted") && out["events"].toArray().size()==7);
    // Repeated evidence remains a flag even when the edge is no longer present.
    row["events"]=QJsonArray{};
    assert(!project(row).contains("events") && project(row)["flags"].toArray()==flags);
    auto quality=row["quality"].toObject();
    quality["cpu_c"]=QJsonObject{{"state","stale"}};
    quality["gpu_c"]=QJsonObject{{"state","error"}};
    quality["gpu_power_cap"]=QJsonObject{{"state","stale"}};
    row["quality"]=quality;
    reading(row,"cpu_mhz","CPPC/L3",1000);
    row["diagnoses"]=ktc::evidence(row);
    const auto changed=project(row).value("flags").toArray();
    for (const auto *name:{"cpu_warm","gpu_warm","cpu_near_600mhz","gpu_power_cap"})
        assert(!changed.contains(name));
    for (const auto *name:{"cpu_c_stale","gpu_c_error","cpu_le_1000mhz","core_near_600mhz"})
        assert(changed.contains(name));
    auto mismatch=compact(row,0);
    mismatch["seq"]=8;
    assert(historyEvents(row,mismatch).isEmpty());
}

QJsonObject entry(const QString &kind,const QString &source,qint64 stamp) {
    return {{"boot_id","private-boot"},{"kind",kind},{"source",source},{"mono_us",stamp},
            {"message","private-message"},{"raw","private-log"},{"raw_b64","private-log"},
            {"cursor","private-cursor"},{"owner","private-owner"},{"request","private-ticket"},
            {"field","private-field"},{"value","private-value"},{"network_segment",1}};
}
void mixedSources() {
    auto row=probe();
    auto other=entry("kernel_io","journal",40);
    other["boot_id"]="other";
    row["events"]=QJsonArray{entry("kernel_acpi","journal",93),other,entry("kernel","journal",0),
        entry("kernel","journal",101),entry("network_roam","network",95),
        entry("network_private","network",35),entry("kernel_private","journal",30),
        entry("kernel","private",8),entry("energy_changed","D-Bus",22),
        entry("scaling_max_freq","cpufreq",86),entry("overflow","monitor",100)};
    row["skipped_gui"]=3;
    row["gui_events_lost"]=7;
    row["journal_dropped"]=2;
    row["skipped_intervals"]=1;
    row["journal_gaps"]=8;
    const auto out=project(row);
    const auto events=out["events"].toArray();
    assert(events.size()==5 && out["omitted"]==6);
    assert(events.at(0)["mono_us"]==93 && events.at(0)["kind"]=="kernel_acpi");
    assert(events.at(1)["mono_us"]==95 && events.at(1)["kind"]=="network_roam");
    assert(!events.at(1).toObject().contains("field"));
    assert(events.at(2)["mono_us"]==22 && events.at(2)["kind"]=="energy_changed");
    assert(events.at(3)["mono_us"]==86 && events.at(3)["kind"]=="scaling_max_freq");
    assert(events.at(4)["mono_us"]==100 && events.at(4)["source"]=="monitor");
    assert(out["skipped_gui"]==3 && out["gui_events_lost"]==7 && out["journal_dropped"]==2);
    assert(out["skipped_intervals"]==1 && !out.contains("journal_gaps"));
    assert(!QJsonDocument(out).toJson().contains("private"));
}

void lossHints() {
    using namespace ktc::console::limits;
    auto row=probe();
    row["network"]=QJsonObject{{"events",QJsonArray{"private","overflow"}}};
    const auto nested=project(row);
    assert(nested["overflow"]==true && !nested.contains("omitted"));
    assert(nested["events"].toArray().size()==1 && nested["events"][0]["kind"]=="network_overflow");
    assert(nested["events"][0]["mono_us"]==100 && !QJsonDocument(nested).toJson().contains("private"));
    row["events"]=QJsonArray{entry("network_overflow","network",57)};
    const auto both=project(row);
    assert(both["overflow"]==true && !both.contains("omitted"));
    assert(both["events"].toArray().size()==1 && both["events"][0]["mono_us"]==57);
    row.remove("network");
    QJsonArray burst{entry("overflow","PowerProfiles",22)};
    for (qsizetype i=0;i<historyScanCount;++i) burst.append(entry("kernel","journal",80));
    row["events"]=burst;
    const auto clipped=historyEvents(row,compact(row,0),true);
    assert(clipped["overflow"]==true && clipped["omitted"]==burst.size()+1-historyEventCount);
    assert(clipped["events"].toArray().size()==historyEventCount);
    assert(clipped["events"].toArray().last()["kind"]=="stutter");
    burst[0]=entry("overflow","private",22);
    row["events"]=burst;
    assert(!project(row).contains("overflow"));
}

void bounds() {
    using namespace ktc::console::limits;
    auto row=probe();
    QJsonArray burst;
    for (int i=1;i<=100;++i) burst.append(entry("kernel_hardware","journal",i));
    row["events"]=burst;
    const auto latest=project(row);
    assert(latest["events"].toArray().size()==historyEventCount);
    assert(latest["events"].toArray().first()["mono_us"]==101-historyEventCount);
    assert(latest["omitted"]==100-historyEventCount);
    for (qsizetype i=0;i<historyScanCount;++i) burst.append(QJsonValue::Null);
    row["events"]=burst;
    const auto bad=project(row);
    assert(!bad.contains("events") && bad["omitted"]==burst.size());
    const auto big=std::numeric_limits<qint64>::max();
    row["mono_us"]=big;
    reading(row,"amd_status","amd_metrics",qint64(std::numeric_limits<quint32>::max()));
    for (const auto *key:{"skipped_intervals","skipped_gui","gui_events_lost","journal_dropped"})
        row[key]=big;
    auto item=entry("external","NVML",big);
    item["field"]="gpu_power_brake";
    for (qsizetype i=0;i<historyEventCount;++i) burst.append(item);
    row["events"]=burst;
    const auto bounded=project(row);
    assert(bounded["events"].toArray().size()==historyEventCount);
    assert(QJsonDocument(bounded).toJson(QJsonDocument::Compact).size()<=historyEventBytes);
}
}
int main() {
    flagsAndQuality();
    mixedSources();
    lossHints();
    bounds();
}
