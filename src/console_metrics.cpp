#include "console_metrics.hpp"
#include "console_metrics_limits.h"
#include "energypolicy.hpp"
#include "limits.hpp"
#include "quality.hpp"
#include "telemetry.hpp"
#include "../driver/xne16a25.h"

#include <QJsonArray>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace ktc::console {
namespace {
using namespace Qt::StringLiterals;
const std::array measurements{
    u"cpu_c"_s,u"ccd1_c"_s,u"ccd2_c"_s,u"amd_soc_c"_s,u"cpu_mhz"_s,u"cpu_pct"_s,u"cpu_w"_s,u"cpu_limit_mhz"_s,
    u"gpu_c"_s,u"gpu_pct"_s,u"gpu_mhz"_s,u"gpu_w"_s,u"gpu_instant_w"_s,u"gpu_limit_w"_s,u"gpu_enforced_limit_w"_s,
    u"gpu_requested_limit_w"_s,u"gpu_configured_limit_w"_s,u"gpu_default_limit_w"_s,u"gpu_fan_pct"_s,
    u"ram_used_mib"_s,u"gpu_used_mib"_s,u"gpu_allocated_mib"_s,u"battery_pct"_s,
    u"fan_errno"_s,u"fan_readback1_pct"_s,u"fan_readback2_pct"_s,u"fps"_s,u"worst_ms"_s
};
const std::array derived{u"cpu_gpu_w"_s,u"core_min_mhz"_s,u"cpu0_limit_mhz"_s};
const std::array indicators{u"cpu_boost"_s,u"gpu_thermal"_s,u"gpu_power_brake"_s,u"gpu_power_cap"_s,u"ac_online"_s};
const std::array clockIndicators{u"cpu_near_600mhz"_s,u"cpu_le_1000mhz"_s,u"core_near_600mhz"_s,u"core_le_1000mhz"_s};
const std::array fanNames{QStringLiteral(KTC_DRIVER " fan1"),QStringLiteral(KTC_DRIVER " fan2")};

// Do not forward arbitrary D-Bus or sysfs strings to the console. Numeric
// EPP readings are canonical decimal bytes, including a real preference 0.
QJsonValue preference(const QJsonValue &value) {
    if (value=="default" || value=="performance" || value=="balance_performance" ||
        value=="balance_power" || value=="power") return value;
    const auto text=value.toString();
    bool ok=false;
    const auto number=text.toUInt(&ok);
    if (ok && number<=std::numeric_limits<quint8>::max() && text==QString::number(number)) return value;
    return {};
}

bool nearLow(double mhz) {
    return mhz>=limits::nearLowMHz && mhz<=limits::nearHighMHz;
}

void addClocks(QJsonObject &out,const QJsonArray &cores) {
    const auto cpu=out.value("cpu_mhz");
    out["cpu_near_600mhz"]=cpu.isDouble()?QJsonValue(nearLow(cpu.toDouble())):QJsonValue();
    out["cpu_le_1000mhz"]=cpu.isDouble()?QJsonValue(cpu.toDouble()<=lowClockMHz):QJsonValue();

    // CPPC already excludes inactive threads. The slowest active thread
    // need not be the one inside the 600 MHz band.
    QJsonValue minimum;
    bool anyNear=false;
    if (cores.size()<=maxLogicalCpus) {
        for (const auto &core:cores) {
            const auto mhz=core.toDouble();
            if (!(mhz>0 && mhz<=maxCoreMHz)) continue;
            if (minimum.isNull() || mhz<minimum.toDouble()) minimum=mhz;
            anyNear|=nearLow(mhz);
        }
    }
    out["core_min_mhz"]=minimum;
    out["core_near_600mhz"]=minimum.isDouble()?QJsonValue(anyNear):QJsonValue();
    out["core_le_1000mhz"]=minimum.isDouble()?QJsonValue(minimum.toDouble()<=lowClockMHz):QJsonValue();
}

QJsonValue policyLimit(const QJsonObject &sample,qint64 ageMs) {
    if (ageMs<0 || ageMs>=curve::maxAgeMs || !sample.contains("cpu_policy")) return {};
    int remainingMs=curve::maxAgeMs-static_cast<int>(ageMs);
    // Keep the policy freshness and coverage rules shared with the dashboard.
    const QJsonObject input{{"schema",telemetrySchema},{"mono_us",sample.value("mono_us")},
                            {"cpu_policy",sample.value("cpu_policy")}};
    const auto live=quality::liveView(input,remainingMs);
    return cpuLimitMHz(live.value("cpu_policy").toObject(),0);
}
}

QJsonObject compact(const QJsonObject &sample,qint64 ageMs) {
    QJsonObject out;
    // Unversioned legacy rows cannot attest to freshness.
    const bool current=sample.value("schema").toInteger(-1)==telemetrySchema && ageMs>=0;
    for (const auto *key:{"session_id","time"}) {
        const auto value=sample.value(key);
        out[key]=value.isString()?value:QJsonValue();
    }
    for (const auto *key:{"seq","segment","mono_us"}) {
        const auto value=sample.value(key);
        out[key]=value.toInteger(-1)>=0?value:QJsonValue();
    }
    out["age_ms"]=ageMs>=0?QJsonValue(ageMs):QJsonValue();
    const auto read=[&](const QString &key) {
        return current && quality::usable(sample,key,ageMs)?sample.value(key):QJsonValue();
    };
    for (const auto &key:measurements) out[key]=read(key);
    for (const auto &key:indicators) out[key]=read(key);
    const auto mode=read(u"fan_mode"_s);
    out["fan_mode"]=mode=="program" || mode=="mainboard" || mode=="recovery" || mode=="external"?mode:QJsonValue();
    const auto profile=read(u"profile"_s);
    out["profile"]=profile=="power-saver" || profile=="balanced" || profile=="performance"?profile:QJsonValue();
    out["cpu_epp"]=preference(read(u"cpu_epp"_s));
    const auto mask=read(u"amd_status"_s);
    out["amd_status"]=mask;
    out["amd_flags"]=mask.isDouble()?QJsonValue(QJsonArray::fromStringList(
        amdFlags(static_cast<quint32>(mask.toInteger())))):QJsonValue();
    const auto cpu=out.value("cpu_w"),gpu=out.value("gpu_w");
    const auto sum=cpu.toDouble()+gpu.toDouble();
    out["cpu_gpu_w"]=cpu.isDouble() && gpu.isDouble() && std::isfinite(sum)?QJsonValue(sum):QJsonValue();
    out["cpu0_limit_mhz"]=current?policyLimit(sample,ageMs):QJsonValue();
    addClocks(out,read(u"core_mhz"_s).toArray());
    QJsonObject fans;
    const auto input=sample.value("fans").toObject();
    for (const auto &name:fanNames) {
        const auto rpm=input.value(name);
        fans[name]=current && quality::usable(sample,QStringLiteral("fans.")+name,ageMs) &&
                   rpm.toInteger(-1)>=0 && rpm.toInteger()<=KTC_MAX_RPM?rpm:QJsonValue();
    }
    out["fans"]=fans;
    return out;
}

void Statistics::Range::add(QJsonValue value) {
    if (!value.isDouble() || !std::isfinite(value.toDouble())) return;
    const auto number=value.toDouble();
    min=count?std::min(min,number):number;
    max=count?std::max(max,number):number;
    ++count;
    mean=std::lerp(mean,number,1.0/static_cast<double>(count));
}

QJsonValue Statistics::Range::summary() const {
    if (!count) return {};
    return QJsonObject{{"count",count},{"min",min},{"max",max},{"mean",mean}};
}

void Statistics::append(const QJsonObject &row) {
    if (samples_==std::numeric_limits<qint64>::max()) return;
    ++samples_;
    for (const auto &key:measurements) numbers_[key].add(row.value(key));
    for (const auto &key:derived) numbers_[key].add(row.value(key));
    const auto fans=row.value("fans").toObject();
    for (const auto &key:fanNames) fans_[key].add(fans.value(key));
    const auto count=[&](const QString &key) {
        const auto value=row.value(key);
        if (!value.isBool()) return;
        auto &signal=signals_[key];
        ++signal.count;
        if (value.toBool()) ++signal.positive;
    };
    for (const auto &key:indicators) count(key);
    for (const auto &key:clockIndicators) count(key);
    // Decode the bounded bitmask again instead of retaining arbitrary input labels.
    const auto mask=row.value("amd_status").toInteger(-1);
    if (mask>=0 && mask<=std::numeric_limits<quint32>::max()) {
        ++amdCount_;
        for (const auto &flag:amdFlags(static_cast<quint32>(mask))) ++detections_[flag];
    }
}

QJsonObject Statistics::result() const {
    QJsonObject out{{"samples",samples_}};
    for (const auto &key:measurements) out[key]=numbers_.value(key).summary();
    for (const auto &key:derived) out[key]=numbers_.value(key).summary();
    QJsonObject fans;
    for (const auto &key:fanNames) fans[key]=fans_.value(key).summary();
    out["fans"]=fans;
    const auto summary=[&](const QString &key) {
        const auto signal=signals_.value(key);
        if (!signal.count) return QJsonValue();
        return QJsonValue(QJsonObject{{"count",signal.count},{"true_count",signal.positive}});
    };
    for (const auto &key:indicators) out[key]=summary(key);
    for (const auto &key:clockIndicators) out[key]=summary(key);
    QJsonObject hits;
    for (auto it=detections_.cbegin();it!=detections_.cend();++it) hits[it.key()]=it.value();
    out["amd_flags"]=amdCount_?QJsonValue(QJsonObject{{"count",amdCount_},{"detections",hits}}):QJsonValue();
    return out;
}
}
