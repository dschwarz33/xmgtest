#include "energyobserver.hpp"
#include "energy_limits.h"
#include "energypolicy.hpp"
#include "telemetry.hpp"
#include "profiles.hpp"
#include "resources.hpp"
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusVariant>
#include <QDBusArgument>
#include <QDeadlineTimer>
#include <QFile>
#include <QDateTime>

namespace ktc::energy {
namespace {
// D-Bus queries share a deadline, even if a service restarts mid-read.
class Queries {
    QDeadlineTimer deadline{busBudget};
    QDBusConnection bus=QDBusConnection::systemBus();
public:
    QDBusMessage call(QString dest,QString path,QString iface,QString method,const QVariantList &args={}) {
        const auto left=deadline.remainingTime();
        if (left<=0 || dest.isEmpty()) return {};
        auto message=QDBusMessage::createMethodCall(dest,path,iface,method);
        message.setAutoStartService(false);
        message.setArguments(args);
        auto reply=bus.call(message,QDBus::Block,int(left));
        if (deadline.hasExpired() || reply.type()!=QDBusMessage::ReplyMessage ||
            (dest.startsWith(':') && !reply.service().isEmpty() && reply.service()!=dest)) return {};
        return reply;
    }
    QVariant daemon(const QString &method,const QString &name) {
        return call("org.freedesktop.DBus","/org/freedesktop/DBus","org.freedesktop.DBus",method,{name}).arguments().value(0);
    }
    QString owner(const QString &name) {
        const auto id=daemon("GetNameOwner",name).toString();
        return id.startsWith(':')?id:QString{};
    }
};
QJsonValue text(const QVariant &item) {
    if (item.metaType().id()!=QMetaType::QString || item.toString().size()>maxText) return {};
    return item.toString();
}
QJsonValue descriptions(const QVariant &list,bool holds) {
    if (!list.canConvert<QDBusArgument>()) return {};
    const auto arg=list.value<QDBusArgument>();
    if (arg.currentSignature()!="aa{sv}") return {};
    QJsonArray entries;
    arg.beginArray();
    while (!arg.atEnd()) {
        if (entries.size()>=maxItems) return {};
        QVariantMap values;
        arg>>values;
        const auto profile=text(values.value("Profile"));
        if (!profile.isString() || profile.toString().isEmpty()) return {};
        QJsonObject e{{"Profile",profile}};
        if (holds) {
            e["ApplicationId"]=text(values.value("ApplicationId"));
            e["Reason"]=text(values.value("Reason"));
        } else e["Driver"]=text(values.value("Driver"));
        entries.append(e);
    }
    arg.endArray();
    return entries;
}
QJsonObject provider(Queries &q,const QString &id) {
    if (!id.startsWith(':')) return {};
    const auto at=monotonicUs();
    const auto reply=q.call(id,ppd::path,"org.freedesktop.DBus.Properties","GetAll",{ppd::service});
    if (reply.signature()!="a{sv}") return {};
    const auto values=qdbus_cast<QVariantMap>(reply.arguments().front());
    const auto active=text(values.value("ActiveProfile"));
    if (active!="balanced" && active!="performance" && active!="power-saver" && active!="unknown") return {};
    return {{"owner",id},{"active",active},{"mono_us",at},
            {"profiles",descriptions(values.value("Profiles"),false)},
            {"holds",descriptions(values.value("ActiveProfileHolds"),true)},
            {"degraded",text(values.value("PerformanceDegraded"))},
            {"inhibited",text(values.value("PerformanceInhibited"))}};
}
QString process(Queries &q,const QString &id) {
    const auto pid=q.daemon("GetConnectionUnixProcessID",id).toUInt();
    if (!pid) return {};
    QFile comm("/proc/"+QString::number(pid)+"/comm");
    return comm.open(QIODevice::ReadOnly)?QString::fromUtf8(comm.read(maxText)).trimmed():QString{};
}
QString choose(QString candidates,const QString &available={}) {
    const auto values=candidates.split('|');
    if (values.isEmpty()) return {};
    for (const auto &v:values) if (!tuned::identifier(v)) return {};
    if (values.size()==1) return candidates;
    const auto supported=available.split(' ',Qt::SkipEmptyParts);
    for (const auto &v:values) if (supported.contains(v)) return v;
    return {};
}
}

QJsonObject readProvider(const QString &owner) {
    Queries q;
    auto state=provider(q,owner);
    if (state.isEmpty()) return {};
    if (state["active"]=="unknown") return {};
    state["provider"]=process(q,owner);
    return q.owner(ppd::service)==owner ? state : QJsonObject{};
}

QJsonObject readSystem() {
    Queries q;
    const auto id=q.owner(ppd::service);
    auto state=provider(q,id);
    if (state.isEmpty()) return {};
    state["provider"]=process(q,id);
    const auto tunedId=q.owner("com.redhat.tuned");
    if (!tunedId.isEmpty()) {
        const auto at=monotonicUs();
        const auto reply=q.call(tunedId,"/Tuned","com.redhat.tuned.control","active_profile");
        if (reply.signature()=="s" && q.owner("com.redhat.tuned")==tunedId) {
            state["tuned_owner"]=tunedId;
            state["tuned_mono_us"]=at;
            state["tuned"]=text(reply.arguments().front());
        }
    }
    // tuned-ppd reports "unknown" for an externally selected, unmapped
    // TuneD profile. Preserve that literal only alongside a verified name.
    // It is not a supported input to any Set or Hold request.
    if (state["active"]=="unknown" && (!tuned::identifier(state.value("tuned").toString()) ||
        state.value("tuned")=="unknown")) return {};
    const auto powerd=q.call("org.freedesktop.systemd1",
        "/org/freedesktop/systemd1/unit/nvidia_2dpowerd_2eservice","org.freedesktop.DBus.Properties","Get",
        {QStringLiteral("org.freedesktop.systemd1.Unit"),QStringLiteral("ActiveState")});
    state["powerd"]=text(powerd.arguments().value(0).value<QDBusVariant>().variant());
    if (q.owner(ppd::service)!=id) return {};
    state["end_us"]=monotonicUs();
    return state;
}

void verify(QJsonObject &state,const QJsonObject &policy,const QJsonValue &ac,const tuned::Snapshot &config) {
    state.remove("expected_tuned");
    state.remove("targets");
    state.remove("lineage");
    const auto pp=state.value("active").toString();
    bool usesTuned=false;
    for (const QJsonValue &profile:state.value("profiles").toArray())
        if (profile["Profile"]==pp && profile["Driver"]=="tuned") usesTuned=true;
    const auto expected=usesTuned && ac.isBool() ? (ac.toBool()?config.ac:config.battery).value(pp):QString{};
    const auto observed=state.value("tuned").toString();
    QJsonArray deviations;
    bool missing=expected.isEmpty() || observed.isEmpty();
    if (!missing && expected!=observed) deviations.append("TuneD");
    if (!expected.isEmpty()) state["expected_tuned"]=expected;
    const auto settings=config.effective.value(expected);
    const auto policies=expandedPolicies(policy);
    const auto compare=[&](const QString &key,const QString &want,const QJsonValue &value) {
        if (want.isEmpty() || !value.isString() || value.toString().isEmpty()) missing=true;
        else if (want!=value.toString()) deviations.append(key);
    };
    if (!missing && deviations.isEmpty() && !policies.isEmpty() && policy["coverage"]=="complete" &&
        policy["state"]!="stale") {
        const auto gov=settings.value("cpu/governor");
        const auto epp=choose(settings.value("cpu/energy_performance_preference"));
        const auto boost=settings.value("cpu/boost");
        const auto platform=choose(settings.value("acpi/platform_profile"));
        state["targets"]=QJsonObject{{"governor",gov},{"epp",epp},{"boost",boost},{"platform",platform}};
        state["lineage"]=QJsonArray::fromStringList(config.lineage.value(expected));
        for (const auto &v:policies) {
            const auto p=v.toObject();
            const auto name=p["id"].toString()+"/";
            if (p["cpus"]=="") continue;
            if (p["cpus"].toString().isEmpty() || p["driver"].toString().isEmpty()) {missing=true;continue;}
            compare(name+"governor",choose(gov,p["available_governors"].toString()),p["governor"]);
            compare(name+"epp",epp,p["epp"]);
            if ((boost!="1" && boost!="0") || !p["boost"].isBool()) missing=true;
            else if ((boost=="1")!=p["boost"].toBool()) deviations.append(name+"boost");
            if (!p["min_khz"].isDouble() || !p["max_khz"].isDouble()) missing=true;
        }
        if (settings.contains("acpi/platform_profile")) compare("platform_profile",platform,policy["platform_profile"]);
    } else missing=true;
    state["deviations"]=deviations;
    state["verification"]=pp.isEmpty()?"failed":!deviations.isEmpty()?"mismatch":missing?"partial":"verified";
}

QJsonObject captureBefore() {
    const auto start=monotonicUs();
    const auto config=tuned::inspect();
    QJsonObject resource,states;
    SystemResources{}.append(resource,states,false);
    const auto policies=EnergyPolicies{}.read();
    auto state=readSystem();
    if (!state.isEmpty()) state["age_ms"]=(monotonicUs()-state["mono_us"].toInteger())/usPerMs;
    verify(state,policies,resource["ac_online"],config);
    return {{"energy",state},{"cpu_policy",policies},{"ac_online",resource["ac_online"]},
            {"begin_us",start},{"mono_us",monotonicUs()},{"time",QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}};
}
}
