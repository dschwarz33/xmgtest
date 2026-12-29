#include "energypolicy.hpp"
#include "sensorlimits.h"
#include "telemetry.hpp"

#include <QDir>
#include <QFile>
#include <QHash>
#include <QJsonDocument>
#include <QMap>
#include <QSet>
#include <atomic>
#include <type_traits>
#include <algorithm>
#include <utility>

namespace ktc {
namespace {
using namespace policy_limits;
using namespace Qt::StringLiterals;

// No consumer can clear a pending request for a different sampler.
constinit std::atomic<quint64> revision{};
static_assert(decltype(revision)::is_always_lock_free);

// Preserve missing attributes as null and retain per-field errno where the
// probe can explain why a value is missing. A valid false is not a failure.
qint64 stampUs(energy::Clock::time_point value) {
    return std::chrono::duration_cast<std::chrono::microseconds>(value.time_since_epoch()).count();
}

QString coverage(energy::Coverage value) {
    switch (value) {
    case energy::Coverage::complete:return u"complete"_s;
    case energy::Coverage::partial:return u"partial"_s;
    case energy::Coverage::changed:return u"changed"_s;
    case energy::Coverage::unavailable:return u"unavailable"_s;
    }
    return {};
}

template<class T>
QJsonValue field(QJsonObject &errors,const QString &key,const energy::Reading<T> &reading) {
    if (!reading.value) {
        if (reading.error) errors[key]=reading.error.value();
        return QJsonValue::Null;
    }
    if constexpr (std::is_same_v<T,std::string>) return QString::fromStdString(*reading.value).simplified();
    else if constexpr (std::is_same_v<T,bool>) return *reading.value;
    else if constexpr (std::is_same_v<T,energy::CPUs>) {
        QStringList ids;
        for (auto cpu:*reading.value) ids.push_back(QString::number(cpu));
        return ids.join(' '_L1);
    } else return qint64(*reading.value);
}

QJsonValue token(const QString &fileName) {
    QFile file(fileName);
    if (!file.open(QIODevice::ReadOnly|QIODevice::Unbuffered)) return QJsonValue::Null;
    const auto bytes=file.read(sensor_limits::attributeBytes+1);
    const auto text=bytes.trimmed();
    if (text.isEmpty() || bytes.size()>sensor_limits::attributeBytes ||
        std::any_of(text.begin(),text.end(),[](char c){return c<=' ' || c>'~';})) return QJsonValue::Null;
    return QString::fromLatin1(text);
}

int indexOf(const QString &name) {
    bool ok=false;
    const auto prefix="policy"_L1;
    if (name.size()<=prefix.size()) return -1;
    const auto value=QStringView(name).mid(prefix.size()).toInt(&ok);
    if (!ok || value<0 || unsigned(value)>=maxCpuIds || name!=prefix+QString::number(value)) return -1;
    return value;
}

QJsonValue cpuField(const QJsonArray &policies,int cpu,const QString &key) {
    if (cpu<0 || cpu>=maxLogicalCpus) return QJsonValue::Null;
    const auto name=QString::number(cpu);
    QJsonValue match=QJsonValue::Undefined;
    for (const auto &entry:policies) {
        const auto row=entry.toObject();
        if (!row.value("cpus").toString().split(' '_L1).contains(name)) continue;
        if (!match.isUndefined()) return QJsonValue::Null;
        match=row.value(key);
    }
    return match.isUndefined()?QJsonValue(QJsonValue::Null):match;
}

// Store repeated settings once per row. Each row remains self-contained so
// marks and replay slices need no earlier profile event to reconstruct state.
QJsonObject compact(QJsonObject snapshot) {
    const auto entries=snapshot.take("policies").toArray();
    struct Group { QJsonObject fields; QJsonArray members; };
    QList<Group> groups;
    QHash<QByteArray,qsizetype> byValue;
    for (const auto &entry:entries) {
        auto row=entry.toObject();
        const auto tuple=QJsonArray{row.take("id"),row.take("cpus"),row.take("max_mono_us")};
        const auto key=QJsonDocument(row).toJson(QJsonDocument::Compact);
        const auto index=byValue.value(key,groups.size());
        if (index==groups.size()) {
            byValue.insert(key,index);
            groups.append({row,{}});
        }
        groups[index].members.append(tuple);
    }
    QJsonArray packed;
    for (auto &group:groups) {
        group.fields["members"]=group.members;
        packed.append(group.fields);
    }
    snapshot["groups"]=packed;
    return snapshot;
}

QJsonValue platform(const QString &root) {
    const QDir directory(root+u"/class/platform-profile"_s);
    const auto devices=directory.entryList({u"platform-profile-*"_s},QDir::Dirs);
    if (devices.size()>1) return QJsonValue::Null;
    return token(devices.isEmpty()?root+u"/firmware/acpi/platform_profile"_s:
                 directory.filePath(devices.front()+u"/profile"_s));
}
}

void requestFullPolicies() noexcept {
    revision.fetch_add(1,std::memory_order_release);
}

EnergyPolicies::EnergyPolicies(const QString &sysfsRoot):root_(sysfsRoot) {}

QJsonObject EnergyPolicies::read() {
    auto result=sample(true);
    result.remove("_previous_us");
    result.remove("_changes");
    result.remove("_unknown");
    return result;
}

QJsonObject EnergyPolicies::sample(bool force) {
    // Capture the revision before I/O: a concurrent request belongs to the
    // next sample even if that request arrives during this directory scan.
    const auto generation=revision.load(std::memory_order_acquire);
    const bool reuse=previous_ && !force && generation==revision_;
    const auto base=root_+u"/devices/system/cpu"_s;
    auto current=energy::sample(QFile::encodeName(base).constData(),reuse?&*previous_:nullptr);
    if (current.fullBegin==current.begin) {
        platform_=platform(root_);
        current.end=energy::Clock::now();
    }
    QJsonObject errors;
    QJsonObject snapshot{{"mono_us",stampUs(current.begin)},{"full_mono_us",stampUs(current.fullBegin)},
                         {"end_us",stampUs(current.end)},{"coverage",coverage(current.coverage)},
                         {"online",field(errors,"online",current.online)},
                         {"boost",field(errors,"boost",current.globalBoost)},
                         {"amd_pstate",field(errors,"amd_pstate",current.amdMode)},
                         {"platform_profile",platform_}};
    if (current.enumerationError) errors["enumeration"]=current.enumerationError.value();
    if (!errors.isEmpty()) snapshot["errors"]=errors;
    QJsonArray entries;
    for (const auto &p:current.policies) {
        QJsonObject faults;
        QJsonObject entry{{"id","policy"+QString::number(p.id)},{"cpus",field(faults,"cpus",p.onlineMembers)},
                          {"driver",field(faults,"driver",p.driver)},{"governor",field(faults,"governor",p.governor)},
                          {"available_governors",field(faults,"available_governors",p.availableGovernors)},
                          {"boost",field(faults,"boost",p.boost)},{"epp",field(faults,"epp",p.epp)},
                          {"min_khz",field(faults,"min_khz",p.minKHz)},{"max_khz",field(faults,"max_khz",p.maxKHz)},
                          {"max_mono_us",stampUs(p.capBegin)},{"cpuinfo_max_khz",field(faults,"cpuinfo_max_khz",p.cpuInfoMaxKHz)}};
        if (!faults.isEmpty()) entry["errors"]=faults;
        entries.append(entry);
    }
    snapshot["policies"]=entries;
    // Legacy fixtures and older drivers can expose only the cpu0 alias.
    snapshot["cpu0_epp"]=entries.isEmpty()?token(base+u"/cpu0/cpufreq/energy_performance_preference"_s):
                                          cpuField(entries,0,u"epp"_s);
    if (previous_) {
        const auto diff=energy::compareCaps(*previous_,current);
        if (diff.sameTopology) {
            snapshot["_previous_us"]=stampUs(previous_->begin);
            QJsonArray changed,unknown;
            for (const auto &id:diff.unknown) unknown.append("policy"+QString::number(id));
            for (const auto &change:diff.changes) {
                const auto pos=std::lower_bound(current.policies.begin(),current.policies.end(),change.policyId,
                    [](const auto &p,unsigned value){return p.id<value;})-current.policies.begin();
                const auto &prior=previous_->policies.at(pos);
                const auto after=entries.at(pos).toObject();
                changed.append(QJsonObject{{"policy",after["id"]},{"cpus",after["cpus"]},
                    {"mono_us",after["max_mono_us"]},{"interval_start_us",stampUs(prior.capBegin)},
                    {"old_khz",qint64(change.previous)},{"new_khz",qint64(change.current)}});
            }
            snapshot["_changes"]=changed;
            snapshot["_unknown"]=unknown;
        }
    }
    previous_=std::move(current);
    revision_=generation;
    return snapshot;
}

QJsonArray expandedPolicies(const QJsonObject &snapshot) {
    // Show surviving fields from partial snapshots. Verification and ceiling
    // comparisons require complete coverage independently of this display.
    if (snapshot.value("state")=="stale") return {};
    if (snapshot.value("policies").isArray()) {
        const auto rows=snapshot.value("policies").toArray();
        if (rows.size()>maxLogicalCpus) return {};
        QSet<int> seen;
        for (const QJsonValue &row:rows) {
            const auto index=indexOf(row["id"].toString());
            if (index<0 || seen.contains(index)) return {};
            seen.insert(index);
        }
        return rows;
    }
    QMap<int,QJsonObject> ordered;
    const auto groups=snapshot.value("groups").toArray();
    for (const auto &entry:groups) {
        auto fields=entry.toObject();
        const auto members=fields.take("members").toArray();
        if (members.isEmpty() || members.size()>maxLogicalCpus-ordered.size()) return {};
        for (const auto &value:members) {
            const auto tuple=value.toArray();
            if (tuple.size()!=memberSize) return {};
            const auto index=indexOf(tuple.at(0).toString());
            if (index<0 || ordered.contains(index)) return {};
            fields["id"]=tuple.at(0);
            fields["cpus"]=tuple.at(1);
            fields["max_mono_us"]=tuple.at(2);
            ordered.insert(index,fields);
        }
    }
    QJsonArray rows;
    for (const auto &row:std::as_const(ordered)) rows.append(row);
    return rows;
}

QJsonValue cpuLimitMHz(const QJsonObject &snapshot,int cpu) {
    if (snapshot.value("coverage")!="complete") return QJsonValue::Null;
    const auto value=cpuField(expandedPolicies(snapshot),cpu,u"max_khz"_s).toInteger(-1);
    if (value<=0 || value>ceilingKHz) return QJsonValue::Null;
    return double(value)/energy::kHzPerMHz;
}

void PolicyHistory::append(QJsonObject &row,QJsonArray &events,const QJsonObject &snapshot) {
    const auto boot=row.value("boot_id").toString(),session=row.value("session_id").toString();
    const auto segment=row.value("segment").toInteger(-1),seq=row.value("seq").toInteger(-1);
    const auto end=row.value("mono_us").toInteger(-1),stamp=snapshot.value("mono_us").toInteger(-1);
    const auto full=snapshot.value("full_mono_us").toInteger(-1);
    const auto current=snapshot.value("policies").toArray();
    auto stored=compact(snapshot);
    const auto previous=stored.take("_previous_us").toInteger(-1);
    const auto changes=stored.take("_changes").toArray(),unknown=stored.take("_unknown").toArray();
    const auto finished=snapshot.value("end_us").toInteger(-1);
    const bool fresh=stamp>0 && finished>=stamp && finished<=end && end-stamp<=qint64(curve::maxAgeMs)*usPerMs &&
                     full>0 && stamp>=full && stamp-full<=refreshPeriod.count();
    const bool contiguous=fresh && !boot.isEmpty() && !session.isEmpty() && segment>=0 && seq>1 &&
        boot==boot_ && session==session_ && segment==segment_ && seq-1==seq_ &&
        previous>0 && previous==stamp_ && stamp>stamp_ && stamp-stamp_<=historyGap.count() &&
        !row.contains("skipped_intervals");
    if (contiguous) {
        stored["cap_comparison"]=unknown.isEmpty()?"complete":"partial";
        if (!unknown.isEmpty()) stored["unknown_caps"]=unknown;
        for (const auto &change:changes) {
            auto event=change.toObject();
            event["kind"]="scaling_max_freq";
            event["source"]="cpufreq";
            event["boot_id"]=boot;
            event["message"]=QStringLiteral("%1 · CPU-Obergrenze %2 → %3 kHz")
                .arg(event["policy"].toString()).arg(event["old_khz"].toInteger()).arg(event["new_khz"].toInteger());
            events.append(event);
        }
    }
    if (!snapshot.isEmpty()) {
        stored["state"]=!fresh?"stale":current.isEmpty()?"unavailable":
            snapshot.value("coverage")=="complete"?"valid":"partial";
        stored["age_ms"]=stamp>0 && stamp<=end?QJsonValue((end-stamp)/usPerMs):QJsonValue();
        row["cpu_policy"]=stored;
    }
    boot_=boot;
    session_=session;
    segment_=segment;
    seq_=seq;
    stamp_=fresh?stamp:-1;
}
}
