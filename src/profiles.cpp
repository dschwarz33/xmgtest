#include "profiles.hpp"
#include "energyobserver.hpp"
#include "profile_limits.h"
#include "sampleclock.hpp"
#include <QJsonArray>
#include <QUuid>
#include "control_limits.h"
#include "records.hpp"
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusVariant>
#include <algorithm>
#include <thread>

namespace ktc {
namespace {
using ppd::service;
using ppd::path;
const QString property = QStringLiteral("ActiveProfile");
const QStringList allowed{"balanced", "performance", "power-saver"};

QDBusMessage profileRequest(const QString &method,const QString &value={},const QString &destination=service) {
    auto request = QDBusMessage::createMethodCall(destination,path,"org.freedesktop.DBus.Properties",method);
    request.setAutoStartService(false);
    request << service << property;
    if (!value.isEmpty()) request << QVariant::fromValue(QDBusVariant(value));
    return request;
}
QString decodeProfile(const QDBusMessage &result) {
    if (result.type()!=QDBusMessage::ReplyMessage || result.arguments().size()!=1) return {};
    const auto value=result.arguments().front().value<QDBusVariant>().variant();
    if (value.metaType().id()!=QMetaType::QString || !allowed.contains(value.toString())) return {};
    return value.toString();
}
constexpr qint64 refreshUs=qint64(profileRefreshMs)*microsecondsPerSecond/millisecondsPerSecond;
}

void ProfilePoll::refresh() {
    // A rescan is not a service failure. Keep the old value and its original
    // timestamp until the new query succeeds, fails, or the old value expires.
    dueUs_=0;
    discard_=pending_.has_value();
}
void ProfilePoll::invalidate() {
    value_.clear();
    sampledUs_=dueUs_=0;
    discard_=pending_.has_value();
}
void ProfilePoll::poll(qint64 nowUs) {
    if (pending_) {
        // CLI and sampler threads have no Qt event loop. Inspect completion
        // directly and only read a finished reply, never wait on the sampler.
        if (!pending_->isFinished()) return;
        if (!discard_) {
            value_=decodeProfile(pending_->reply());
            // Conservative timestamp even when delivery or polling is delayed.
            // An unsuccessful reply also supersedes older readings. Zero is
            // reserved for the absence of a completed request.
            sampledUs_=startedUs_;
        }
        pending_.reset();
        discard_=false;
    }
    if (nowUs<dueUs_) return;
    startedUs_=nowUs;
    dueUs_=nowUs+refreshUs;
    pending_.emplace(QDBusConnection::systemBus().asyncCall(profileRequest("Get"),
                                                         int(control_limits::profileRequestTimeout.count())));
}

QString currentProfile(ProfileRead mode) {
    const auto timeout=mode==ProfileRead::DuringFanControl ? control_limits::fanProfileTimeout :
                                                            control_limits::profileRequestTimeout;
    return decodeProfile(QDBusConnection::systemBus().call(profileRequest("Get"),QDBus::Block,int(timeout.count())));
}

QString ppd::owner(const QDBusConnection &bus) {
    auto query=QDBusMessage::createMethodCall("org.freedesktop.DBus","/org/freedesktop/DBus",
                                              "org.freedesktop.DBus","GetNameOwner");
    query<<service;
    const auto reply=bus.call(query,QDBus::Block,int(profile_limits::ownerTimeout.count()));
    if (reply.type()!=QDBusMessage::ReplyMessage || reply.signature()!="s") return {};
    const auto value=reply.arguments().first().toString();
    return value.startsWith(':') ? value : QString{};
}
bool ppd::available(const QJsonObject &provider,const QString &name) {
    const auto list=provider["profiles"].toArray();
    return std::any_of(list.cbegin(),list.cend(),[&](const QJsonValue &p){return p["Profile"]==name;});
}

QJsonObject ppd::request(const QString &source,const QString &provider,const QString &previous,
                         const QString &target,const QString &id) {
    return {{"id",id.isEmpty()?QUuid::createUuid().toString(QUuid::WithoutBraces):id},
            {"source",source},{"owner",provider},{"target",target},{"previous",previous},
            {"mono_us",sample_clock::readUs(CLOCK_MONOTONIC)},{"status","requested"}};
}
QJsonObject ppd::outcome(QJsonObject ticket,bool ok,const QString &profile,const QString &message) {
    ticket["status"]=ok?"confirmed":"failed";
    ticket["reply_us"]=sample_clock::readUs(CLOCK_MONOTONIC);
    ticket["profile"]=profile.isEmpty()?QJsonValue(QJsonValue::Null):QJsonValue(profile);
    ticket["message"]=message;
    return ticket;
}

QJsonObject profiles(const QStringList &args) {
    using namespace control_limits;
    const bool query=args.isEmpty() || args==QStringList{"status"};
    const bool pinned=args.size()==guardedSetSize+profile_limits::identityFields;
    const bool guarded=(pinned || args.size()==guardedSetSize) &&
        args[fromOptionIndex]=="--from" && allowed.contains(args[fromValueIndex]);
    const auto expected=pinned?args[guardedSetSize]:QString{};
    const auto id=pinned?args[guardedSetSize+profile_limits::optionWidth]:QString{};
    const bool validPin=!pinned || (args[guardedSetSize-1]=="--owner" && expected.startsWith(':') &&
        args[guardedSetSize+profile_limits::optionWidth-1]=="--request" &&
        !QUuid(id).isNull() && QUuid(id).toString(QUuid::WithoutBraces)==id);
    if (!query && ((!guarded && args.size()!=profileSetSize) || args.first()!="set" || !validPin ||
                   !allowed.contains(args[targetIndex]) || args.last()!="--apply"))
        return {{"ok",false},{"message","Erwartet wird profile set balanced|performance|power-saver [--from PROFIL] --apply"}};
    const auto bus=QDBusConnection::systemBus();
    const auto provider=ppd::owner(bus);
    const auto read=[&](int timeoutMs) {
        const auto reply=bus.call(profileRequest("Get",{},provider),QDBus::Block,timeoutMs);
        if (!reply.service().isEmpty() && reply.service()!=provider) return QString{};
        return decodeProfile(reply);
    };
    const auto previous=!provider.isEmpty() && (!pinned || expected==provider) ?
        read(int(profileRequestTimeout.count())):QString{};
    const auto target=query?QString{}:args[targetIndex];
    auto ticket=ppd::request("manual",provider,previous,target,id);
    QJsonObject result{{"previous",previous},{"owner",provider}};
    const auto finish=[&](bool ok,const QString &active,const QString &message) {
        result["ok"]=ok;
        result["profile"]=active;
        result["changed"]=!active.isEmpty() && active!=previous;
        result["message"]=message;
        if (!query) result["request"]=ppd::outcome(ticket,ok,active,message);
        if (result.contains("accepted") && !result.contains("after")) result["after"]=energy::captureBefore();
        return result;
    };
    if (previous.isEmpty() || ppd::owner(bus)!=provider)
        return finish(false,{},"Fedora-Dienst nicht erreichbar oder gewechselt.");
    if (guarded && args[fromValueIndex]!=previous)
        return finish(false,previous,"Das Ausgangsprofil hat sich geändert. Bitte erneut auswählen.");
    if (query || previous==target) return finish(true,previous,"Aktives Profil: "+previous);

    // tuned-ppd clears every outstanding hold on Set. Refuse to replace a
    // competing request, including when the provider cannot report its list.
    const auto snapshot=energy::captureBefore();
    ticket["before"]=snapshot;
    const auto power=snapshot["energy"].toObject();
    if (power["owner"]!=provider || power["active"]!=previous || !ppd::available(power,target))
        return finish(false,{},"D-Bus-Anbieter, Ausgangsprofil oder Ziel nicht bestätigt.");
    if (!power["holds"].isArray() || !power["holds"].toArray().isEmpty())
        return finish(false,previous,"Temporäre Profilanforderungen aktiv oder unbekannt.");
    if (ppd::owner(bus)!=provider)
        return finish(false,{},"Fedora-Dienst gewechselt. Bitte erneut prüfen.");

    // The helper process runs outside the UI thread. Pin both Set and Get
    // to this unique name so a replacement service never receives a stale Set.
    const auto response=bus.call(profileRequest("Set",target,provider),QDBus::Block,
                                 int(profileRequestTimeout.count()));
    const bool accepted=response.type()==QDBusMessage::ReplyMessage && response.signature().isEmpty() &&
                        (response.service().isEmpty() || response.service()==provider);
    result["accepted"]=accepted;
    const auto started=sample_clock::bootMs();
    const auto budget=std::chrono::duration_cast<std::chrono::milliseconds>(profileVerifyTimeout).count();
    QString current;
    while (started>=0) {
        const auto remaining=budget-(sample_clock::bootMs()-started);
        if (remaining<=0 || remaining>budget) break;
        const auto observed=read(int(std::min<qint64>(remaining,profileRequestTimeout.count())));
        if (ppd::owner(bus)!=provider)
            return finish(false,{},"Fedora-Dienst während der Bestätigung gewechselt.");
        const auto elapsed=sample_clock::bootMs()-started;
        if (elapsed<0 || elapsed>=budget) break;
        current=observed;
        if (!accepted || current==target || current.isEmpty()) break;
        std::this_thread::sleep_for(profilePollDelay);
    }
    // Standalone CLI callers have no running GUI observer. Retain a
    // boundary sample separately from the verified ActiveProfile result.
    result["after"]=energy::captureBefore();
    if (ppd::owner(bus)!=provider)
        return finish(false,{},"Fedora-Dienst nach Profilwechsel gewechselt.");
    if (!accepted) return finish(false,current,"Profilwechsel ohne Bestätigung: "+response.errorName());
    if (current!=target) return finish(false,current,"Das zurückgelesene Profil weicht vom Ziel ab.");
    return finish(true,current,"Profil vom Dienst bestätigt: "+current);
}
}
