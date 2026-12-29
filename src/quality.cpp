#include "quality.hpp"
#include "sensorlimits.h"
#include "telemetry.hpp"
#include <algorithm>
#include <cmath>

namespace ktc::quality {
namespace {
constexpr int peripheralAgeMs=6500;
constexpr int profileSlackMs=3000;
constexpr int backgroundBoardAgeMs=6000;
constexpr int frameIntervalMs=2*maxIntervalMs; // MangoHud aggregates over a full interval.
constexpr int minTemperatureC=-40, maxTemperatureC=150, fullPercent=100;

int lifetime(const QString &key,const QJsonObject &q) {
    const auto limit=maxAgeMs(key);
    // The observer asks for RPM before the tick. Display can retain a
    // validated reading through the next UI tick. Admission and control
    // independently require <= 1500 ms including the driver cache.
    const auto cap=q.contains("max_age_ms") ? q.value("max_age_ms").toInteger(-1)
                   : key.startsWith("fans.")?curve::maxAgeMs:limit;
    const auto cache=q.contains("cache_ms") ? q.value("cache_ms").toInteger(-1) : 0;
    const auto age=q.value("age_ms").toInteger(-1);
    if (cap<0 || cap>limit || age<0 || age>cap || cache<0 || cache>cap-age) return 0;
    // age_ms is rounded down. A reading remains usable through the last allowed ms.
    return int(cap-age-cache)+1;
}

bool validKind(const QString &key,const QJsonValue &value,const QString &unit) {
    if (key=="core_mhz" || key=="core_pct") {
        if (!value.isArray()) return false;
        const auto array=value.toArray();
        return std::any_of(array.constBegin(),array.constEnd(),[](auto item){return item.isDouble();});
    }
    if (unit=="bool") return value.isBool();
    if (unit=="text") return value.isString();
    if (!value.isDouble()) return false;
    const auto number=value.toDouble();
    if (!std::isfinite(number)) return false;
    if (unit=="°C") return number>=minTemperatureC && number<=maxTemperatureC;
    if (unit=="%") return number>=0 && (key=="gpu_fan_pct" || number<=fullPercent);
    if (unit=="bitmask") return value.toInteger(-1)>=0 && value.toInteger()<=UINT32_MAX;
    if (key=="cpu_mhz") return number>0 && number<=maxCoreMHz;
    return number>=0 || key=="fan_errno";
}

int validFor(const QString &key,const QJsonValue &value,const QJsonObject &q,qint64 sampleUs) {
    if (q.value("state")!="valid" || q.value("source").toString().isEmpty()) return 0;
    const auto stamp=q.value("mono_us").toInteger(-1);
    if (stamp<0 || sampleUs<stamp || q.value("age_ms").toInteger(-1)!=(sampleUs-stamp)/usPerMs) return 0;
    const auto unit=q.value("unit").toString();
    if (key=="throughput") {
        if (unit!="MiB/s" && unit!="GFLOP/s") return 0;
    } else if (key=="cpu_throughput") {
        if (unit!="MiB/s" || q.value("source")!="SHA-256") return 0;
    } else if (unit!=expectedUnit(key)) return 0;
    if (!validKind(key,value,unit)) return 0;
    return lifetime(key,q);
}
}

int maxAgeMs(const QString &key) {
    if (key.startsWith("fans.")) return curve::maxAgeMs+defaultIntervalMs;
    if (key.startsWith("extra.")) return peripheralAgeMs;
    if (key=="profile") return profileRefreshMs+profileSlackMs;
    if (key.startsWith("fan_") && !key.startsWith("fan_request")) return backgroundBoardAgeMs;
    if (key.startsWith("mango_")) return frameIntervalMs;
    return curve::maxAgeMs;
}

bool expired(const QString &key,const QJsonObject &metadata) {
    return lifetime(key,metadata)==0;
}

int remainingMs(const QJsonObject &sample,const QString &key) {
    const auto entry=sample.value("quality").toObject().value(key);
    // Legacy in-memory rows without a schema have no field metadata.
    if (entry.isUndefined()) return sample.contains("schema") ? 0 : maxAgeMs(key)+1;
    const auto dot=key.indexOf('.');
    const auto value=dot<0 ? sample.value(key) : sample.value(key.left(dot)).toObject().value(key.mid(dot+1));
    return validFor(key,value,entry.toObject(),sample.value("mono_us").toInteger(-1));
}

bool usable(const QJsonObject &sample,const QString &key,qint64 elapsedMs) {
    return elapsedMs>=0 && elapsedMs<remainingMs(sample,key);
}

QJsonObject liveView(const QJsonObject &sample,int &remainingMs) {
    if (remainingMs<=0 || remainingMs>curve::maxAgeMs) {remainingMs=0;return {};}
    const auto elapsed=curve::maxAgeMs-remainingMs;
    const auto metadata=sample.value("quality").toObject();
    if (metadata.isEmpty() && !sample.contains("schema")) return sample;
    const auto stamp=sample.value("mono_us").toInteger(-1);
    QJsonObject result;
    for (const auto *key:{"time","elapsed_ms","mono_us","schema","quality","energy_request","energy_transitions"})
        if (sample.contains(key)) result[key]=sample.value(key);
    // Structured snapshots have independent acquisition times. The live copy
    // cannot extend either the original sample deadline or the source TTL.
    const auto retain=[&](const QString &key,int limitMs) {
        const auto object=sample.value(key).toObject();
        const auto captured=object.value("mono_us").toInteger(-1);
        const auto cap=object.value("max_age_ms").toInt(limitMs);
        if (captured<=0 || captured>stamp || cap<=0 || cap>limitMs) return;
        const auto age=(stamp-captured)/usPerMs;
        if (age>cap-elapsed) return;
        remainingMs=std::min(remainingMs,cap-int(age)-elapsed+1);
        result[key]=object;
    };
    retain("energy",maxAgeMs("profile"));
    const auto policy=sample.value("cpu_policy").toObject();
    const auto full=policy["full_mono_us"].toInteger(-1),at=policy["mono_us"].toInteger(-1);
    if (policy["state"]!="stale" && full>0 && at>=full && at-full<=policy_limits::refreshPeriod.count())
        retain("cpu_policy",curve::maxAgeMs);
    QJsonObject fans,extra;
    for (auto it=metadata.constBegin();it!=metadata.constEnd();++it) {
        const auto key=it.key();
        const auto dot=key.indexOf('.');
        const auto group=dot<0 ? QString() : key.left(dot);
        const auto field=dot<0 ? key : key.mid(dot+1);
        const auto value=dot<0 ? sample.value(key) : sample.value(group).toObject().value(field);
        if (value.isNull() || value.isUndefined()) continue;
        const auto budget=validFor(key,value,it.value().toObject(),stamp)-elapsed;
        if (budget<=0) continue;
        remainingMs=std::min(remainingMs,budget);
        if (group=="fans") fans[field]=value;
        else if (group=="extra") extra[field]=value;
        else if (dot<0) result[key]=value;
    }
    result["fans"]=fans;
    result["extra"]=extra;
    return result;
}
}
