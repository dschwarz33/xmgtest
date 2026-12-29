#include "history_events.hpp"
#include "history_events_limits.h"
#include "limits.hpp"
#include "net_data.hpp"
#include "telemetry.hpp"
#include <QJsonArray>
#include <algorithm>
#include <initializer_list>
#include <limits>

namespace ktc::console {
namespace {
bool matches(const QString &name,std::initializer_list<const char *> options) {
    return std::any_of(options.begin(),options.end(),[&](const auto *option){return name==option;});
}

// Only allow the producer's fixed vocabulary. Never derive names from log text.
bool known(const QString &kind,const QString &source,const QString &field) {
    if (kind=="overflow") return matches(source,{"sampler","monitor","journal","PowerProfiles"});
    if (kind=="marker") return matches(source,{"user","CPPC/L3","XPresent"});
    if (source=="journal")
        return matches(kind,{"kernel","kernel_hardware","kernel_memory","kernel_gpu","kernel_acpi",
                             "kernel_thermal","kernel_io"});
    if (source=="network" && kind.startsWith("network_")) {
        // Reuse the network module's allowlist rather than trusting a prefix.
        const auto code=kind.sliced(QStringLiteral("network_").size());
        const auto clean=netdiag::anonymize({{"events",QJsonArray{code}}});
        return !clean["events"].toArray().isEmpty();
    }
    if (source=="runner") return matches(kind,{"benchmark_step","benchmark_phase","benchmark_abort"});
    if (source=="PowerProfiles") return kind=="profile" || kind=="energy_request";
    if (source=="D-Bus") return kind=="energy_changed";
    if (source=="cpufreq") return kind=="scaling_max_freq";
    if (source=="ktc_xmg") return kind=="control";
    if (source=="power_supply") return kind=="power_supply";
    if (source=="clock") return kind=="resume" || kind=="clock_error";
    if (source=="XPresent") return kind=="stutter";
    if (source=="intel_thermal") return kind=="thermal";
    if (source=="amd_metrics") return field=="amd_status" && matches(kind,{"thermal","power","current","signal"});
    if (source=="CPPC/L3") return kind=="low_clock" && field=="cpu_mhz";
    if (source=="hwmon/CPU") return kind=="warm" && field=="cpu_c";
    if (source=="NVML") return (kind=="warm" && field=="gpu_c") ||
                               (kind=="power" && field=="gpu_power_cap") ||
                               (kind=="thermal" && field=="gpu_thermal") ||
                               (kind=="external" && field=="gpu_power_brake");
    return false;
}

void entries(const QJsonObject &row,bool stutter,QJsonObject &activity) {
    const auto events=row["events"].toArray();
    const auto boot=row["boot_id"].toString();
    const auto end=row["mono_us"].toInteger();
    bool networkHintOnly=row["network"]["events"].toArray().contains("overflow");
    bool overflow=networkHintOnly;
    QJsonArray out;
    // Reserve room for detector onsets. A raw event with the same identity
    // and the ring's observation refer to just one event.
    if (stutter) out.append(QJsonObject{{"kind","stutter"},{"mono_us",end}});
    auto total=events.size()+out.size();
    // The monitor prepends deferred events. Prefer the most recent deliveries
    // and preserve their producer order, which need not be chronological.
    const auto first=std::max<qsizetype>(0,events.size()-limits::historyScanCount);
    for (auto i=events.size();i>0;--i) {
        // Even when the display budget is exhausted, a valid overflow in
        // the bounded producer queue must mark the entire delivery as lossy.
        const bool full=i<=first || out.size()>=limits::historyEventCount;
        if (full && overflow && !networkHintOnly && !stutter) break;
        const auto event=events.at(i-1).toObject();
        const auto code=event["kind"];
        const bool loss=code=="overflow" || code=="network_overflow";
        if (full && !loss && !(stutter && code=="stutter")) continue;
        const auto stamp=event["mono_us"].toInteger(-1);
        if (stamp<=0 || stamp>end || boot.isEmpty() || event["boot_id"]!=boot) continue;
        const auto kind=code.toString(),source=event["source"].toString(),field=event["field"].toString();
        if (kind.size()>limits::historyCodeChars || !known(kind,source,field)) continue;
        if (loss) overflow=true;
        if (kind=="network_overflow") networkHintOnly=false;
        if (stutter && kind=="stutter" && stamp==end) {
            --total;
            continue;
        }
        if (full) continue;
        QJsonObject item{{"kind",kind},{"mono_us",stamp}};
        if (kind=="overflow") item["source"]=source;
        if (kind!="marker" && matches(source,{"amd_metrics","NVML","hwmon/CPU","CPPC/L3"}))
            item["field"]=field;
        out.prepend(item);
    }
    // Feed::append reports queue loss on the carrier sample, separately
    // from per-publication events. Its time is the observation of the loss.
    if (networkHintOnly) {
        if (out.size()==limits::historyEventCount) out.removeFirst();
        out.append(QJsonObject{{"kind","network_overflow"},{"mono_us",end}});
        ++total;
    }
    if (overflow) activity["overflow"]=true;
    if (!out.isEmpty()) activity["events"]=out;
    if (total>out.size()) activity["omitted"]=total-out.size();
}

QJsonArray flags(const QJsonObject &row,const QJsonObject &sample) {
    QJsonArray out;
    for (const auto *key:{"cpu_near_600mhz","core_near_600mhz","cpu_le_1000mhz","core_le_1000mhz",
                          "gpu_thermal","gpu_power_cap","gpu_power_brake"})
        if (sample[key]==true) out.append(key);
    if (sample["fan_errno"].toInteger()!=0) out.append("fan_error");
    const auto bits=sample["amd_status"].toInteger();
    if (bits>0 && bits<=std::numeric_limits<quint32>::max()) {
        out.append("amd_status_nonzero");
        for (const auto &name:amdFlags(static_cast<quint32>(bits))) out.append("amd_"+name);
    }
    // Telemetry::complete already evaluated the project's temperature thresholds.
    // Use its per-sample evidence, not a queued warm event from a previous row.
    const auto notes=row["diagnoses"].toArray();
    bool cpu=false,gpu=false;
    for (qsizetype i=0;i<std::min(notes.size(),limits::historyScanCount);++i) {
        const auto note=notes.at(i).toObject();
        if (note["kind"]!="warm" || note["boot_id"]!=row["boot_id"] || note["mono_us"]!=row["mono_us"]) continue;
        const auto key=note["field"].toString();
        if ((key!="cpu_c" && key!="gpu_c") || !sample[key].isDouble() || sample[key]!=note["value"]) continue;
        if (key=="cpu_c") cpu=true;
        else gpu=true;
    }
    if (cpu) out.append("cpu_warm");
    if (gpu) out.append("gpu_warm");
    const auto quality=row["quality"].toObject();
    for (const auto *key:{"cpu_c","gpu_c","cpu_mhz","cpu_w","gpu_w","fan_mode"}) {
        const auto state=quality[key].toObject()["state"].toString();
        if (state=="error" || state=="stale") out.append(QString::fromLatin1(key)+'_'+state);
    }
    return out;
}
}

QJsonObject historyEvents(const QJsonObject &original,const QJsonObject &compact,bool stutter) {
    if (original["schema"]!=telemetrySchema || original["mono_us"].toInteger()<=0) return {};
    for (const auto *key:{"session_id","segment","seq","mono_us"})
        if (original[key]!=compact[key]) return {};
    QJsonObject out;
    const auto active=flags(original,compact);
    if (!active.isEmpty()) out["flags"]=active;
    entries(original,stutter,out);
    for (const auto *key:{"skipped_intervals","skipped_gui","gui_events_lost","journal_dropped","deferred_journal_dropped"}) {
        const auto count=original[key].toInteger();
        if (count>0) out[key]=count;
    }
    return out;
}
}
