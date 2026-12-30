#include "thermal_notice.hpp"
#include "limits.hpp"
#include "quality.hpp"
#include "telemetry.hpp"
#include <QJsonArray>

namespace ktc::thermal_notice {
namespace {
bool due(qint64 last,qint64 now) {
    return last<0 || now-last>=cooldown.count();
}
bool intelEvent(const QJsonObject &row,qint64 nowUs) {
    for (const auto &entry:row["events"].toArray()) {
        const auto e=entry.toObject();
        if (e["source"]!="intel_thermal" || e["kind"]!="thermal") continue;
        const auto stamp=e["mono_us"].toInteger(-1);
        const auto delta=e["delta"];
        if (stamp>0 && stamp<=row["mono_us"].toInteger() && (nowUs-stamp)/usPerMs<curve::maxAgeMs &&
            (delta.toInteger()>0 || delta.toString().toULongLong()>0)) return true;
    }
    return false;
}
}
bool Filter::Episode::advance(std::optional<bool> activeNow,qint64 at,bool gap) {
    if (gap || !activeNow) clearSince=-1;
    if (!activeNow) return false;
    if (!*activeNow) {
        if (clearSince<0) clearSince=at;
        if (at-clearSince>=clearPeriod.count()) active=false;
        return false;
    }
    clearSince=-1;
    if (active) return false;
    active=true;
    if (!due(lastAlert,at)) return false;
    lastAlert=at;
    return true;
}
Alerts Filter::observe(const QJsonObject &row,Options options,qint64 nowUs) {
    const auto stamp=row["mono_us"].toInteger(-1);
    if (stamp<=0 || stamp<=lastUs_ || stamp>nowUs || row["schema"]!=telemetrySchema) return {};
    const auto age=(nowUs-stamp)/usPerMs;
    if (age>=curve::maxAgeMs) return {};
    const bool gap=lastUs_<0 || (stamp-lastUs_)/usPerMs>=curve::maxAgeMs;
    lastUs_=stamp;
    const auto at=stamp/usPerMs;
    Alerts result;
    if (options.processor) {
        std::optional<bool> limit;
        if (quality::usable(row,"amd_status",age)) {
            limit=false;
            for (const auto &flag:amdFlags(quint32(row["amd_status"].toInteger())))
                if (flag.startsWith("THM_")) {limit=true;break;}
        }
        result.amd=amd_.advance(limit,at,gap);
        if (due(intelAlert_,at) && intelEvent(row,nowUs)) {
            result.intel=true;
            intelAlert_=at;
        }
    } else amd_={};
    if (options.graphics) {
        std::optional<bool> limit;
        if (quality::usable(row,"gpu_thermal",age)) limit=row["gpu_thermal"].toBool();
        result.nvidia=gpu_.advance(limit,at,gap);
    } else gpu_={};
    return result;
}
}
