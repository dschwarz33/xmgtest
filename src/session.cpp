#include "session.hpp"
#include "console_protocol.hpp"
#include "console_history.hpp"
#include "console_history_limits.h"
#include "self_monitor.hpp"
#include "sampleclock.hpp"
#include "watchsample.hpp"
#include <QScopedValueRollback>
#include "net_feed.hpp"
#include "net_data.hpp"
#include "sessionlimits.h"
#include "benchmark.hpp"
#include "reference.hpp"
#include "benchmarklimits.hpp"
#include "hud.hpp"
#include "present.hpp"
#include "sensors.hpp"
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusReply>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFuture>
#include <QUuid>
#include <QtConcurrentRun>
#include <sys/stat.h>
#include <unistd.h>
#include <QJsonDocument>
#include <QSet>
#include <QTimer>
#include <algorithm>
#include <cerrno>
#include <optional>
#include <limits>
namespace ktc {
namespace {
const QString service="de.ktc.Diagnostics1";
const QString object="/Telemetry";
using session_limits::methodTimeout;
using session_limits::maximumWatch;
QJsonObject failure(QString message) {return {{"ok",false},{"message",message}};}
bool bounds(int before,int after) {
    return before>=0 && before<=maxBeforeS && after>=0 && after<=maxAfterS;
}
QString markerWindow(int before,int after) {
    return QString::number(before)+','+QString::number(after);
}
bool validWindow(const QString &value,int &before,int &after) {
    const auto separator=value.indexOf(',');
    if (separator<=0) return false;
    before=QStringView(value).left(separator).toInt();
    after=QStringView(value).mid(separator+1).toInt();
    // A round trip rejects empty fields, signs, whitespace and overflow.
    return bounds(before,after) && value==markerWindow(before,after);
}
bool validIncident(const QString &incident) {
    const auto id=QUuid::fromString(incident);
    return !id.isNull() && id.toString(QUuid::WithoutBraces)==incident;
}
QJsonObject markResult(bool accepted,int before,int after) {
    if (!accepted) return failure("Keine Markierung möglich. Sitzung, Messwerte und belegte Vorfälle prüfen.");
    return {{"ok",true},{"message","Vorfallmarkierung bestätigt."},{"before_s",before},{"after_s",after}};
}
QJsonObject retryResult(bool accepted) {
    if (!accepted) return failure("Keine fehlgeschlagene Dienstaufnahme in dieser Sitzung.");
    return {{"ok",true},{"message","Erneuter Export beauftragt."}};
}
QDBusMessage requestFor(const QString &method,const QString &peer=service) {
    auto request=QDBusMessage::createMethodCall(peer,object,service,method);
    request.setAutoStartService(false);
    return request;
}

}
qint64 completedBootMs(const QJsonObject &sample,qint64 startedBootMs) {
    const auto begin=sample.value("begin_us").toInteger(-1);
    const auto end=sample.value("mono_us").toInteger(-1);
    if (startedBootMs<=0 || begin<=0 || end<begin) return -1;
    // Field age already includes the awake acquisition time. Do not subtract
    // suspend or delivery time, even if the GUI receives this row after resume.
    const auto duration=sample_clock::millis(end-begin);
    // Diagnosis converts the result back to microseconds before comparing the two clocks.
    constexpr auto maxMs=std::numeric_limits<qint64>::max()/usPerMs;
    return startedBootMs<=maxMs-duration ? startedBootMs+duration : -1;
}
qint64 sessionAgeMs(const QJsonObject &sample,qint64 recordedBootUs) {
    if (sample.isEmpty() || recordedBootUs<0) return -1;
    const auto stamp=sample.value("mono_us").toInteger(-1);
    if (stamp<=0 || clockBoundary(sample)) return -1;
    // Legacy callers may supply a receipt timestamp instead of an acquisition
    // timestamp. Its age is a lower bound, not a simultaneous clock pair.
    if (recordedBootUs>0) {
        const auto now=sample_clock::currentStamp();
        if (stamp>now.monoUs || recordedBootUs>now.bootUs) return -1;
        return sample_clock::millis(std::max(now.monoUs-stamp,now.bootUs-recordedBootUs));
    }
    const auto now=monotonicUs();
    return stamp>now ? -1 : (now-stamp)/usPerMs;
}
QJsonObject sessionStatus(const QJsonObject &sample,qint64 age) {
    return {{"api",apiVersion},{"mode","gui"},{"ready",sessionFresh(age)},
            {"age_ms",age>=0 ? QJsonValue(age) : QJsonValue()},
            {"sources",sample.value("sources").toObject()},
            {"seq",sample.value("seq").toInteger()},
            {"session_id",sample.value("session_id").toString()}};
}

namespace {
QString stateRoot() {
    const auto xdg=qEnvironmentVariable("XDG_STATE_HOME");
    if (!xdg.isEmpty() && !xdg.startsWith('/')) return {};
    const auto root=xdg.isEmpty()? QDir::homePath()+"/.local/state" : xdg;
    return QDir::cleanPath(root)+"/ktc/incidents";
}

// Never take output paths over D-Bus. Create private directories only when
// explicitly saving an incident. Reject links or shared application folders.
bool ensurePrivateRoot(const QString &root) {
    if (root.isEmpty()) return false;
    const auto app=QFileInfo(root).absolutePath();
    if (!QDir().mkpath(QFileInfo(app).absolutePath())) return false;
    for (const auto &dir:{app,root}) {
        const auto path=QFile::encodeName(dir);
        constexpr mode_t privateAccess=0700;
        if (::mkdir(path.constData(),privateAccess)!=0 && errno!=EEXIST) return false;
        struct stat st{};
        if (::lstat(path.constData(),&st)!=0 || !S_ISDIR(st.st_mode) ||
            st.st_uid!=::geteuid() || (st.st_mode&0777)!=privateAccess) return false;
    }
    return true;
}

struct Written {
    QString folder,error;
    bool complete;
};

// At most one immutable capture is in flight. Only the owning event loop
// releases the held incident, and only after successful publication.
class IncidentWriter {
public:
    explicit IncidentWriter(QString root):root_(std::move(root)) {}
    bool busy=false;
    int count=0;
    Written last{};
    void start(const IncidentRing &ring,QJsonObject host) {
        if (busy || ring.rows().empty()) return;
        busy=true;
        const bool complete=ring.ready() && !ring.interrupted();
        host["post_complete"]=complete;
        job_=QtConcurrent::run([rows=ring.rows(),host=std::move(host),complete,root=root_] {
            if (!ensurePrivateRoot(root))
                return Written{{},"Privater Aufnahmeordner fehlt oder ist unsicher.",false};
            const auto id=QUuid::createUuid().toString(QUuid::WithoutBraces);
            const auto name=QDateTime::currentDateTimeUtc().toString("yyyyMMdd_HHmmss_")+id;
            const auto path=QDir(root).filePath(name);
            return Written{path,saveBundle(rows,host,path),complete};
        });
    }

    void poll(IncidentRing &ring,bool wait=false) {
        if (!busy || (!wait && !job_.isFinished())) return;
        last=job_.result();
        busy=false;
        if (last.error.isEmpty()) {
            ++count;
            ring.release();
            previous=last.folder;
        }
    }
    QString previous;
private:
    QString root_;
    QFuture<Written> job_;
};
}
bool Marker::advertise() {
    auto bus=QDBusConnection::sessionBus();
    if (!bus.registerObject(object,this,QDBusConnection::ExportScriptableSlots)) return false;
    registered_=bus.registerService(service);
    if (!registered_) bus.unregisterObject(object);
    return registered_;
}
Marker::~Marker() {
    if (registered_) {
        auto bus=QDBusConnection::sessionBus();
        bus.unregisterService(service);
        bus.unregisterObject(object);
    }
}
bool Marker::MarkIncident(int before,int after) {
    return request && bounds(before,after) && request(before,after);
}
QString Marker::GetSnapshot() const {
    auto sample=current?netdiag::exportRow(current()):QJsonObject{};
    if (snapshotAge && !sample.isEmpty()) {
        const auto age=snapshotAge();
        if (!sessionFresh(age)) sample={};
        else sample["session_age_ms"]=age;
    }
    return QString::fromUtf8(QJsonDocument(sample).toJson(QJsonDocument::Compact));
}

QString Marker::HistoryFor(const QString &session,const QString &version,const QString &requestId,
                           int seconds,qlonglong endUs,qlonglong cursorUs,qlonglong issuedBootMs) const {
    if (!history || version!=KTC_VERSION || !console::validToken(requestId) ||
        !console::timely(issuedBootMs,sample_clock::bootMs()) || !matches(session)) return {};
    const auto *ring=history();
    if (!ring) return {};
    auto result=console::historyPage(*ring,session,seconds,endUs,cursorUs);
    result["request_id"]=requestId;
    result["session_id"]=session;
    result["version"]=KTC_VERSION;
    result["api"]=apiVersion;
    result["end_us"]=endUs;
    result["cursor_us"]=cursorUs;
    result["seconds"]=seconds;
    const auto bytes=QJsonDocument(result).toJson(QJsonDocument::Compact);
    return bytes.size()<=console::limits::pageBytes?QString::fromUtf8(bytes):QString{};
}

QString Marker::GetCapabilities() const {
    auto result=capabilities?capabilities():QJsonObject{};
    result["bound_actions"]=true;
    return QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Compact));
}

// The console shares one owner-, version- and deadline-bound envelope. Only
// the local receiver can choose the destination of a retried incident export.
QString Marker::AppActionFor(const QString &session,const QString &version,const QString &requestId,
                             const QString &action,const QString &value,qlonglong issuedBootMs) {
    if (handling_ || version!=KTC_VERSION || !console::validToken(requestId) ||
        value.size()>console::limits::maxLineBytes) return {};
    int before=0,after=0;
    if (action=="mark") {
        if (!request || !validWindow(value,before,after)) return {};
    } else if (action=="retry") {
        if (!retry || !validIncident(value)) return {};
    } else if (!application || !console::validAction(action,value)) return {};
    QScopedValueRollback reservation(handling_,true);
    if (!matches(session) || !console::timely(issuedBootMs,sample_clock::bootMs())) return {};
    QJsonObject result;
    if (action=="mark") {
        // A user can arm a trace between GetCapabilities and this request.
        if (traceActive && traceActive())
            result=failure("Automatische Aufzeichnung aktiv. Markierung abgelehnt.");
        else result=markResult(MarkIncident(before,after),before,after);
    } else if (action=="retry") {
        result=retryResult(retry(value));
        result["incident_id"]=value;
    } else result=application(action,value);
    result["request_id"]=requestId;
    result["session_id"]=session;
    result["action"]=action;
    result["version"]=KTC_VERSION;
    result["api"]=apiVersion;
    return QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Compact));
}
bool Marker::RetryExport() { return retry && retry({}); }

bool Marker::matches(const QString &session) const {
    return !session.isEmpty() && current && current().value("session_id").toString()==session;
}
bool Marker::MarkIncidentFor(const QString &session,int before,int after) {
    return matches(session) && MarkIncident(before,after);
}
bool Marker::RetryExportFor(const QString &session) {
    return matches(session) && RetryExport();
}
bool Marker::RetryIncidentFor(const QString &session,const QString &incident) {
    return !incident.isEmpty() && matches(session) && retry && retry(incident);
}

namespace {
QJsonObject readSession(bool snapshot,const QString &peer=service,SessionDeadline deadline={}) {
    const auto issued=sample_clock::bootMs();
    const int timeout=deadline.timeoutMs(issued);
    if (!timeout) return failure("Zeitbudget der Sitzung abgelaufen.");
    QDBusReply<QString> reply=QDBusConnection::sessionBus().call(
        requestFor(snapshot?"GetSnapshot":"GetCapabilities",peer),QDBus::Block,timeout);
    if (!reply.isValid()) return failure("Sitzung nicht erreichbar. "+reply.error().name());
    if (reply.value().size()>maxRowBytes) return failure("Antwort zu lang.");
    auto data=QJsonDocument::fromJson(reply.value().toUtf8()).object();
    // QDBus and CLOCK_MONOTONIC deadlines may pause while suspended.
    const auto received=sample_clock::bootMs();
    if (!console::timely(issued,received) || !deadline.timeoutMs(received)) return failure("Sitzungsantwort abgelaufen.");
    if (snapshot) {
        // Bound time in transit conservatively for producers with suspend-aware age.
        // Legacy snapshots only provide the monotonic sample timestamp.
        const auto age=data.value("session_age_ms").toInteger(-1);
        const bool expired=data.contains("session_age_ms") &&
            (!sessionFresh(age) || received-issued>maxIntervalMs-age);
        if (data["schema"]!=telemetrySchema || data["session_id"].toString().isEmpty() ||
            data["seq"].toInteger()<1 || expired || !sessionFresh(sessionAgeMs(data,0)))
            return failure("Keine aktuelle Messung verfügbar.");
        if (age>=0) data["session_age_ms"]=age+(received-issued);
        return {{"ok",true},{"sample",data},{"message","Momentaufnahme empfangen."}};
    }
    if (data["api"]!=apiVersion || !data["sources"].isObject() || !data["ready"].isBool())
        return failure("Unbekannte Dienstschnittstelle.");
    return {{"ok",true},{"capabilities",data},{"message","Sitzungsstatus empfangen."}};
}

QJsonObject sendRetry(const SessionTarget *target) {
    // A bound GUI request must never fall back to a different capture when
    // the peer predates per-incident addressing. The CLI targets the current one.
    if (target && (!target->valid() || target->incident.isEmpty()))
        return failure("Vorfall nicht bestätigt.");
    auto msg=target?requestFor("RetryIncidentFor",target->owner):requestFor("RetryExport");
    if (target) msg<<target->id<<target->incident;
    QDBusReply<bool> reply=QDBusConnection::sessionBus().call(msg,QDBus::Block,int(methodTimeout.count()));
    if (!reply.isValid()) return failure("Keine Exportbestätigung. "+reply.error().name());
    return retryResult(reply.value());
}
QJsonObject sendMark(const SessionTarget *target,int before,int after) {
    if (target && !target->valid()) return failure("Sitzung nicht bestätigt.");
    if (!bounds(before,after)) return failure("Ungültiges Zeitfenster.");
    auto msg=target?requestFor("MarkIncidentFor",target->owner):requestFor("MarkIncident");
    if (target) msg<<target->id;
    msg<<before<<after;
    QDBusReply<bool> reply=QDBusConnection::sessionBus().call(msg,QDBus::Block,int(methodTimeout.count()));
    if (!reply.isValid()) return failure("Kein erreichbarer Empfänger oder keine Bestätigung. "+reply.error().name());
    return markResult(reply.value(),before,after);
}
enum class Inspection { Live, Self, Health };
SessionView inspect(Inspection mode,SessionDeadline deadline={}) {
    SessionView view;
    // Qt method replies do not reliably expose the sender. Resolve the
    // unique name before either read and keep it for the eventual action.
    auto lookup=QDBusMessage::createMethodCall("org.freedesktop.DBus","/org/freedesktop/DBus",
                                               "org.freedesktop.DBus","GetNameOwner");
    lookup<<service;
    auto &response=view.response;
    const auto issued=sample_clock::bootMs();
    const int timeout=deadline.timeoutMs(issued);
    if (!timeout) {
        response=failure("Zeitbudget der Sitzung abgelaufen.");
        return view;
    }
    const QDBusReply<QString> peer=QDBusConnection::sessionBus().call(lookup,QDBus::Block,timeout);
    const auto received=sample_clock::bootMs();
    if (!peer.isValid() || !peer.value().startsWith(':') || !console::timely(issued,received) ||
        !deadline.timeoutMs(received)) {
        response=failure("Keine aktive Diagnosesitzung.");
        return view;
    }
    const auto owner=peer.value();
    const auto capabilities=[&] {
        view.capabilitiesIssuedMs=sample_clock::bootMs();
        return readSession(false,owner,deadline);
    };
    response=capabilities();
    if (!response["ok"].toBool()) return view;
    const auto caps=response["capabilities"].toObject();
    // A stalled sensor loop may still report its health. Never grant a command target here.
    if (mode==Inspection::Self || (mode==Inspection::Health && !caps["ready"].toBool())) return view;
    const auto snapshot=readSession(true,owner,deadline);
    if (!snapshot["ok"].toBool()) {
        response=snapshot;
        if (mode==Inspection::Health && !caps["session_id"].toString().isEmpty()) {
            // The producer can stall between calls. Only the same unique owner,
            // session and software revision may confirm that transition.
            const auto retry=capabilities();
            const auto updated=retry["capabilities"].toObject();
            if (retry["ok"]==true && updated["ready"]==false && updated["session_id"]==caps["session_id"] &&
                updated["host"]["software"]==caps["host"]["software"] && updated["seq"].toInteger()>=caps["seq"].toInteger())
                response=retry;
        }
        return view;
    }
    const auto sample=snapshot["sample"].toObject();
    if (sample["session_id"]!=caps["session_id"] || sample["seq"].toInteger()<caps["seq"].toInteger()) {
        response=failure("Sitzung gewechselt. Warte auf aktuelle Messwerte.");
        return view;
    }
    response["sample"]=sample;
    if (mode==Inspection::Live && caps["bound_actions"].toBool() && caps["ready"].toBool())
        view.target={owner,sample["session_id"].toString(),caps["incident_id"].toString()};
    return view;
}
}
SessionView inspectSession() {return inspect(Inspection::Live);}
SessionView inspectSessionWithin(SessionDeadline deadline) {return inspect(Inspection::Live,deadline);}
SessionView inspectHealth(HealthDetail detail) {
    return inspect(detail==HealthDetail::Self?Inspection::Self:Inspection::Health);
}

QJsonObject fetchHistoryPage(const SessionTarget &target,int seconds,qint64 endUs,qint64 cursorUs,
                             SessionDeadline deadline) {
    const auto id=console::token();
    const auto issued=sample_clock::bootMs();
    const int timeout=deadline.timeoutMs(issued);
    if (!target.valid() || !timeout) return failure("Ungültiges oder abgelaufenes Verlaufsziel.");
    auto msg=requestFor("HistoryFor",target.owner);
    msg<<target.id<<QStringLiteral(KTC_VERSION)<<id<<seconds<<endUs<<cursorUs<<issued;
    const QDBusReply<QString> reply=QDBusConnection::sessionBus().call(msg,QDBus::Block,timeout);
    if (!reply.isValid() || reply.value().size()>console::limits::pageBytes)
        return failure("Verlauf nicht erreichbar oder zu groß.");
    const auto data=QJsonDocument::fromJson(reply.value().toUtf8()).object();
    if (data["request_id"]!=id || data["session_id"]!=target.id || data["api"]!=apiVersion ||
        data["version"]!=KTC_VERSION || data["end_us"]!=endUs || data["cursor_us"]!=cursorUs ||
        data["seconds"]!=seconds || !console::timely(issued,sample_clock::bootMs()) || !deadline.timeoutMs())
        return failure("Verlaufsantwort abgelaufen oder unbestätigt.");
    return data;
}
QJsonObject snapshotFor(const SessionTarget &target) {
    if (!target.valid()) return failure("Ungültige Sitzung.");
    const auto response=readSession(true,target.owner);
    if (response["ok"]==true && response["sample"].toObject()["session_id"]!=target.id)
        return failure("Messsitzung gewechselt.");
    return response;
}
namespace {
QJsonObject sendConsole(const SessionTarget &target,const QString &action,const QString &value) {
    if (!target.valid()) return failure("Ungültige Sitzung.");
    const auto id=console::token();
    const auto issued=sample_clock::bootMs();
    if (issued<=0) return failure("Zeitprüfung fehlgeschlagen.");
    auto msg=requestFor("AppActionFor",target.owner);
    msg<<target.id<<QStringLiteral(KTC_VERSION)<<id<<action<<value<<issued;
    const QDBusReply<QString> reply=QDBusConnection::sessionBus().call(msg,QDBus::Block,int(methodTimeout.count()));
    const auto data=reply.isValid() && reply.value().size()<=console::limits::maxReplyBytes
        ?QJsonDocument::fromJson(reply.value().toUtf8()).object():QJsonObject{};
    if (data["request_id"]!=id || data["action"]!=action || data["api"]!=apiVersion ||
        data["version"]!=KTC_VERSION || data["session_id"]!=target.id ||
        (action=="retry" && data["incident_id"]!=value) ||
        (action=="mark" && data["ok"]==true &&
         markerWindow(data["before_s"].toInt(-1),data["after_s"].toInt(-1))!=value) ||
        !data["ok"].isBool() || !console::timely(issued,sample_clock::bootMs())) {
        return {{"ok",false},{"reason","unconfirmed"},{"message","Konsolenauftrag unbestätigt. Status vor weiteren Schritten prüfen."}};
    }
    return data;
}
}
QJsonObject appActionFor(const SessionTarget &target,const QString &action,const QString &value) {
    if (!console::validAction(action,value)) return failure("Ungültiger App-Auftrag.");
    return sendConsole(target,action,value);
}
QJsonObject consoleMarkFor(const SessionTarget &target,int before,int after) {
    if (!bounds(before,after)) return failure("Ungültiges Zeitfenster.");
    return sendConsole(target,"mark",markerWindow(before,after));
}
QJsonObject consoleRetryFor(const SessionTarget &target) {
    if (!validIncident(target.incident)) return failure("Vorfall nicht bestätigt.");
    return sendConsole(target,"retry",target.incident);
}
QJsonObject markFor(const SessionTarget &target,int before,int after) {
    return sendMark(&target,before,after);
}
QJsonObject retryFor(const SessionTarget &target) {return sendRetry(&target);}
QJsonObject sessionCommand(const QStringList &args) {
    if (args.size()==1) {
        if (args.first()=="retry") return sendRetry(nullptr);
        if (args.first()=="snapshot") return readSession(true);
        if (args.first()=="status") return readSession(false);
    }
    return failure("ktc session status|snapshot|retry");
}
QJsonObject markCommand(const QStringList &args) {
    bool ok1=true,ok2=true;
    const int before=args.isEmpty()?defaultBeforeS:args.value(0).toInt(&ok1);
    const int after=args.isEmpty()?defaultAfterS:args.value(1).toInt(&ok2);
    if ((!args.isEmpty() && args.size()!=2) || !ok1 || !ok2 || !bounds(before,after))
        return failure("ktc mark [VORLAUF NACHLAUF] in Sekunden. Maximal 300 und 120.");
    return sendMark(nullptr,before,after);
}
QJsonObject watchCommand(QStringList args,const std::atomic_bool &stop) {
    bool poe=false,hud=false,persistent=false;
    int seconds=0;
    QString dest;
    QSet<QString> keys;
    while (!args.isEmpty()) {
        const auto key=args.takeFirst();
        if (keys.contains(key)) return failure("Doppelte Option.");
        keys.insert(key);
        if (key=="--poe2") poe=true;
        else if (key=="--hud") hud=true;
        else if (key=="--service") persistent=true;
        else if (key=="--on-low-clock" || key=="--on-stutter") continue;
        else if (key=="--output" && !args.isEmpty()) {
            dest=args.takeFirst();
            if (dest.isEmpty() || QFileInfo::exists(dest) || QFileInfo(dest).isSymLink())
                return failure("Einen neuen Zielordner wählen.");
        } else if (key=="--seconds" && !args.isEmpty()) {
            seconds=args.takeFirst().toInt();
            if (seconds<1 || seconds>maximumWatch.count()) return failure("Ungültige Beobachtungsdauer.");
        } else return failure("Unbekannte Option für ktc watch.");
    }
    const bool autoClock=keys.contains("--on-low-clock");
    const bool autoStutter=keys.contains("--on-stutter");
    if (autoStutter && !poe) return failure("--on-stutter benötigt --poe2.");
    if ((autoClock || autoStutter) && dest.isEmpty()) return failure("Automatische Einzelaufnahme benötigt --output.");
    if (persistent && !dest.isEmpty()) return failure("--service und --output schließen sich aus.");
    if (persistent && stateRoot().isEmpty()) return failure("XDG_STATE_HOME muss ein absoluter Pfad sein.");
    Marker endpoint;
    if (!endpoint.advertise()) return failure("Sitzungsbus fehlt oder ein Empfänger für ktc mark läuft bereits.");
    // The bus reservation precedes every network observer, including watch --service.
    netdiag::Feed network;
    std::optional<HudPublisher> publisher;
    const auto hudError=[] {
        return QStringLiteral("HUD-Status nicht verfügbar. Laufzeitverzeichnis oder Belegung prüfen.");
    };
    if (hud) {
        publisher.emplace();
        if (!publisher->ready() && !persistent) return failure(hudError());
    }
    const auto meta=hostInfo();
    Telemetry collector(true);
    collector.pollProfile();
    collector.primeBoard();
    collector.prefetchBoard(0);
    Sensors sensors(std::chrono::seconds(1),Sensors::Mode::Observe);
    std::optional<Present> game;
    if (poe) game.emplace();
    IncidentRing ring;
    SelfMonitor self;
    IncidentWriter writer(stateRoot());
    detail::WatchSample frame;
    const auto &last=frame.row();
    const auto start=monotonicUs();
    QTimer timer;
    auto canMark=[&] {
        return !stop && (persistent || !dest.isEmpty()) && !writer.busy && ring.rows().empty()
            && frame.fresh();
    };
    endpoint.request=[&](int before,int after) {
        writer.poll(ring);
        if (!canMark() || !frame.mark(ring,before,after)) return false;
        if (persistent && ring.ready()) writer.start(ring,meta);
        return true;
    };
    endpoint.history=[&]() -> const IncidentRing * {return stop?nullptr:&ring;};
    endpoint.current=[&]{return frame.current();};
    endpoint.snapshotAge=[&]{return frame.ageMs();};
    endpoint.traceActive=[autoClock,autoStutter]{return autoClock || autoStutter;};
    endpoint.capabilities=[&] {
        writer.poll(ring);
        auto data=sessionStatus(last,frame.ageMs());
        data["mode"]=persistent?"service":"watch";
        data["host"]=meta;
        data["self"]=self.report(ring,data["age_ms"].toInteger(-1));
        data["poe2"]=poe;
        data["on_low_clock"]=autoClock;
        data["on_stutter"]=autoStutter;
        if (poe) data["gameplay"]=ring.gameplay();
        data["hud_requested"]=hud;
        data["hud"]=publisher && publisher->ready();
        if (publisher && !publisher->ready()) data["hud_error"]=hudError();
        data["buffered"]=qint64(ring.size());
        data["can_mark"]=canMark();
        data["can_retry"]=!stop && persistent && !writer.busy && !writer.last.error.isEmpty() && ring.ready();
        if (ring.ready()) data["incident_id"]=ring.incidentId();
        data["writing"]=writer.busy;
        data["pending"]=ring.pending();
        data["saved_count"]=writer.count;
        data["last_folder"]=writer.previous;
        data["last_error"]=writer.last.error;
        if (writer.count && writer.last.error.isEmpty()) data["post_complete"]=writer.last.complete;
        return data;
    };
    endpoint.retry=[&](const QString &incident) {
        writer.poll(ring);
        if (stop || !persistent || writer.busy || writer.last.error.isEmpty() || !ring.ready())
            return false;
        // No event dispatch between validating the held capture and reserving
        // the writer. A completed previous job may have just released it.
        if (!incident.isEmpty() && ring.incidentId()!=incident) return false;
        writer.start(ring,meta);
        return true;
    };
    auto tick=[&] {
        const auto started=sample_clock::currentStamp();
        const auto now=started.valid()?started.monoUs:monotonicUs();
        writer.poll(ring);
        if (stop || (!persistent && ring.ready()) || (seconds && now-start>=seconds*usPerSecond)) {
            QCoreApplication::quit();
            return;
        }
        const auto profile=collector.pollProfile();
        auto row=makeSample(sensors.read(),profile,(now-start)/usPerMs);
        collector.readBoard(row);
        if (game) game->append(row);
        collector.complete(row,now);
        network.append(row);
        if (frame.accept(std::move(row),sample_clock::millis(started.bootUs),ring)) {
            auto readers=sensors.readerHealth();
            readers["board"]=collector.boardReaderHealth();
            self.observe(last,readers);
            if (autoStutter && !ring.stutter().isEmpty())
                frame.mark(ring,defaultBeforeS,defaultAfterS,MarkSource::Stutter);
            else if (autoClock && ring.sustainedLowClock())
                frame.mark(ring,defaultBeforeS,defaultAfterS,MarkSource::LowClock);
        }
        if (publisher) publisher->publish(frame.current(),frame.recordedBootUs());
        if (!persistent && ring.ready()) QCoreApplication::quit();
        if (persistent && ring.ready() && writer.last.error.isEmpty())
            writer.start(ring,meta);
    };
    QObject::connect(&timer,&QTimer::timeout,&timer,tick);
    timer.setTimerType(Qt::PreciseTimer);
    timer.start(millisecondsPerSecond);
    QTimer lead;
    lead.setSingleShot(true);
    lead.setTimerType(Qt::PreciseTimer);
    QObject::connect(&lead,&QTimer::timeout,&timer,[&]{collector.prefetchBoard(Telemetry::leadMs*usPerMs);});
    QObject::connect(&timer,&QTimer::timeout,&lead,[&]{lead.start(std::max(0,timer.remainingTime()-Telemetry::leadMs));});
    lead.start(millisecondsPerSecond-Telemetry::leadMs);
    QTimer::singleShot(Telemetry::leadMs,&timer,tick);
    QCoreApplication::exec();
    timer.stop();
    self.shutdown();
    network.shutdown();
    endpoint.request={};
    endpoint.history={};
    endpoint.current={};
    endpoint.capabilities={};
    endpoint.snapshotAge={};
    endpoint.traceActive={};
    endpoint.retry={};
    QJsonObject result{{"ok",true},{"message","Beobachtung beendet. Kein Vorfall gespeichert."},
                       {"buffered",qint64(ring.size())},{"last",last}};
    if (poe) result["gameplay"]=ring.gameplay();
    if (publisher && !publisher->ready()) result["hud_error"]=hudError();
    if (persistent) {
        if (!ring.rows().empty() && !writer.busy && writer.last.error.isEmpty())
            writer.start(ring,meta);
        writer.poll(ring,true);
        result["saved_count"]=writer.count;
        result["last_folder"]=writer.previous;
        if (!writer.last.error.isEmpty()) {
            result["ok"]=false;
            result["message"]=writer.last.error;
        } else if (writer.count>0) {
            result["post_complete"]=writer.last.complete;
            result["message"]=writer.last.complete?"Dienstaufnahme gespeichert.":
                "Dienstaufnahme mit unvollständigem Nachlauf gespeichert.";
        }
        return result;
    }
    if (!ring.rows().empty()) {
        auto host=meta;
        const bool complete=ring.ready() && !ring.interrupted();
        host["post_complete"]=complete;
        const auto error=saveBundle(ring.rows(),host,dest);
        if (!error.isEmpty()) return failure(error);
        result["folder"]=QFileInfo(dest).absoluteFilePath();
        result["post_complete"]=complete;
        result["message"]=complete?"Vorfall gespeichert.":"Vorfall mit unvollständigem Nachlauf gespeichert.";
    }
    return result;
}
QJsonObject analyze(const QString &name,const QStringList &args) {
    if (name=="compare" && args.size()>=3 && args.first()=="--reference") {
        // The optional second reference precedes all current run files.
        const bool withDegraded=args.at(2)=="--degraded";
        const auto firstRun=withDegraded ? 4 : 2;
        if (args.size()<=firstRun || args.size()-firstRun>benchmark_limits::maxGroupSize)
            return failure("Ein bis 256 neue Messläufe angeben.");
        const auto stored=readReference(args[1]);
        if (stored["ok"]!=true) return stored;
        QJsonArray runs;
        qint64 remaining=16*1024*1024;
        QJsonObject request{{"reference",stored["reference"]},{"paired",stored["paired"]}};
        QJsonObject degraded;
        if (withDegraded) {
            degraded=readReference(args.at(3));
            if (degraded["ok"]!=true) return degraded;
            request["degraded"]=degraded["reference"];
        }
        for (const auto &file:args.mid(firstRun)) {
            const auto row=readObject(file);
            remaining-=QJsonDocument(row).toJson(QJsonDocument::Compact).size();
            if (row.isEmpty() || remaining<0) return failure("Ungültige oder zu große Ergebnisdateien.");
            runs.append(row);
        }
        request["current"]=runs;
        auto comparison=compareRuns(request);
        if (withDegraded) {
            comparison["degraded_id"]=degraded["version_id"];
            comparison["degraded_note"]=degraded["reason"];
        }
        comparison["reference_id"]=stored["version_id"];
        comparison["reference_note"]=stored["reason"];
        return comparison;
    }
    if (name=="compare" && args.size()==1) return compareRuns(readObject(args.first()));
    if (name=="replay" && args.size()==1) return describeCaptureFile(args.first());
    if (name=="benchmark" && args.size()==2) {
        const auto data=replay(args.first());
        if (!data.error.isEmpty()) return failure(data.error);
        auto protocol=readObject(args.last());
        protocol["host"]=data.host;
        return benchmark(protocol,data.rows);
    }
    return failure("Aufnahme oder Protokoll fehlt. Siehe ktc help.");
}
}
