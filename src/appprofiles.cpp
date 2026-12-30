#include "language.hpp"
#include "appprofiles.hpp"
#include "control_limits.h"
#include "energyobserver.hpp"
#include "profile_limits.h"
#include "profiles.hpp"
#include <thread>
#include "sampleclock.hpp"
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLockFile>
#include <QSaveFile>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QUuid>
#include <algorithm>
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace ktc::apps {
namespace {
const QString fileName="/application-profiles.json";
QString badFile() {
    return ui::tr("Anwendungsprofile sind ungültig oder nicht privat. Automatik bleibt aus.",
                  "Application profiles are invalid or not private. Automation stays off.");
}
const QString poe="pathofexilesteam.exe";

bool holdable(const QString &name) {return name=="performance" || name=="power-saver";}
bool printable(const QString &s) {
    return s==s.trimmed() && std::all_of(s.cbegin(),s.cend(),[](QChar c){return c.isPrint();});
}
QString directory(bool create) {
    const auto root=QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
    if (root.isEmpty() || !QDir::isAbsolutePath(root)) return {};
    const auto dir=root+"/KeyTempControl";
    const auto bytes=QFile::encodeName(dir);
    if (create && (!QDir().mkpath(root) || (::mkdir(bytes.constData(),S_IRWXU) && errno!=EEXIST))) return {};
    struct stat state{};
    if (::lstat(bytes.constData(),&state)!=0)
        return !create && errno==ENOENT ? dir : QString{};
    if (!S_ISDIR(state.st_mode) || state.st_uid!=::geteuid() || (state.st_mode&(S_IWGRP|S_IWOTH))) return {};
    return dir;
}
QJsonObject encode(const Rule &r) {
    return {{"title",r.title},{"executable",r.executable},{"automatic",r.automatic},
            {"ac",r.ac},{"battery",r.battery},
            {"cooling",r.cooling?QJsonValue(curve::toJson(*r.cooling)):QJsonValue(QJsonValue::Null)}};
}
QString linkAt(int pid,const char *name) {
    char buffer[pathBytes];
    const auto size=::readlinkat(pid,name,buffer,sizeof(buffer));
    if (size<=0 || size>=pathBytes) return {};
    return QString::fromUtf8(buffer,size);
}
bool wineLoader(const QString &name) {
    return name=="wine" || name=="wine64" || name=="wine-preloader" || name=="wine64-preloader";
}
QDBusMessage request(const QString &owner,const QString &method) {
    auto message=QDBusMessage::createMethodCall(owner,ppd::path,ppd::service,method);
    message.setAutoStartService(false);
    return message;
}
}

QString profileDirectory(bool create) {return directory(create);}
QString key(QString name) {
    if (name.endsWith(".exe",Qt::CaseInsensitive)) name=name.toLower();
    return name=="pathofexile_x64steam.exe" ? poe : name;
}
bool validExecutable(const QString &name) {
    return !name.isEmpty() && name.size()<=maxExecutable && name!="." && name!=".." &&
        printable(name) && !name.contains('/') && !name.contains('\\') &&
        !name.contains('*') && !name.contains('?');
}
QString validate(const Rules &rules) {
    if (rules.size()>maxRules) return ui::tr("Zu viele Anwendungsprofile.","Too many application profiles.");
    QSet<QString> names,apps;
    for (const auto &r:rules) {
        if (r.title.isEmpty() || r.title.size()>maxTitle || !printable(r.title) ||
            names.contains(r.title.toCaseFolded())) return ui::tr("Bitte einen eindeutigen Profilnamen eingeben.","Enter a unique profile name.");
        names.insert(r.title.toCaseFolded());
        const auto id=key(r.executable);
        if ((r.automatic || !r.executable.isEmpty()) && !validExecutable(r.executable))
            return ui::tr("Nur den exakten Dateinamen der Anwendung eingeben.","Only enter the exact executable filename.");
        if (r.automatic && apps.contains(id)) return ui::tr("Für diese Anwendung ist bereits eine Regel aktiv.","A rule is already active for this application.");
        if (r.automatic) apps.insert(id);
        if ((!r.ac.isEmpty() && !holdable(r.ac)) || (!r.battery.isEmpty() && !holdable(r.battery)))
            return ui::tr("Dieses Energieprofil ist nicht verfügbar.","This power profile is unavailable.");
        if (r.cooling && !curve::valid(*r.cooling)) return ui::tr("Lüfterwerte müssen mit der Temperatur steigen oder gleich bleiben.","Fan speeds must increase or stay constant as temperature rises.");
        if (!r.cooling && r.ac.isEmpty() && r.battery.isEmpty()) return ui::tr("Bitte ein Energieprofil oder eine Kühlkurve wählen.","Choose a power profile or a fan curve.");
    }
    return {};
}

std::optional<Rules> load(QString &error) {
    error=badFile();
    const auto dir=directory(false);
    if (dir.isEmpty()) return {};
    Rules rules;
    const int fd=::open(QFile::encodeName(dir+fileName).constData(),O_RDONLY|O_CLOEXEC|O_NONBLOCK|O_NOFOLLOW);
    if (fd<0) {
        if (errno!=ENOENT) return {};
        error.clear();
        return rules;
    }
    const auto close=qScopeGuard([fd]{::close(fd);});
    struct stat state{};
    QFile file;
    if (::fstat(fd,&state) || !S_ISREG(state.st_mode) || state.st_uid!=::geteuid() ||
        state.st_nlink!=1 || (state.st_mode&(S_IRWXG|S_IRWXO)) || state.st_size>maxBytes ||
        !file.open(fd,QIODevice::ReadOnly)) return {};
    const auto bytes=file.read(maxBytes+1);
    if (bytes.size()>maxBytes || bytes.size()!=state.st_size || file.error()!=QFileDevice::NoError) return {};
    const auto doc=QJsonDocument::fromJson(bytes).object();
    if (doc.keys()!=QStringList{"rules","version"} || doc["version"].toInt()!=schema || !doc["rules"].isArray()) return {};
    const auto array=doc["rules"].toArray();
    if (array.size()>maxRules) return {};
    for (const auto &value:array) {
        const auto obj=value.toObject();
        Rule rule{obj["title"].toString(),obj["executable"].toString(),obj["ac"].toString(),
                  obj["battery"].toString(),obj["automatic"].toBool(),curve::fromJson(obj["cooling"].toObject())};
        // Round-trip equality rejects missing, unknown and wrongly typed fields.
        if (encode(rule)!=obj) return {};
        rules.append(rule);
    }
    error=validate(rules);
    if (!error.isEmpty()) return {};
    return rules;
}

QString save(const Rules &previous,const Rules &rules) {
    auto error=validate(rules);
    if (!error.isEmpty()) return error;
    const auto dir=directory(true);
    if (dir.isEmpty()) return badFile();
    QLockFile lock(dir+fileName+".lock");
    if (!lock.tryLock(0)) return ui::tr("Anwendungsprofile werden gerade bearbeitet.","Another editor is changing application profiles.");
    const auto old=load(error);
    if (!old) return error;
    if (*old!=previous) return ui::tr("Anwendungsprofile wurden extern geändert. Bitte neu laden.","Application profiles changed externally. Reload to continue.");
    QJsonArray array;
    for (const auto &r:rules) array.append(encode(r));
    const auto data=QJsonDocument(QJsonObject{{"version",schema},{"rules",array}}).toJson(QJsonDocument::Compact);
    QSaveFile file(dir+fileName);
    if (data.size()>maxBytes || !file.open(QIODevice::WriteOnly) ||
        !file.setPermissions(QFile::ReadOwner|QFile::WriteOwner) || file.write(data)!=data.size() || !file.commit())
        return ui::tr("Anwendungsprofile konnten nicht gespeichert werden.","Could not save application profiles.");
    return {};
}

QString identify(QString exe,QByteArray args,QString cwd) {
    auto leaf=exe.section('/',-1);
    if (wineLoader(leaf)) {
        // Restrict argument parsing to Wine. A filename passed to an editor,
        // shell, indexer or browser must never activate a game profile.
        const auto first=args.indexOf('\0');
        if (first<=0) return {};
        exe=QString::fromUtf8(args.constData(),first).replace('\\','/');
        leaf=exe.section('/',-1);
        if (wineLoader(leaf) || leaf=="Main") {
            const auto second=args.indexOf('\0',first+1);
            if (second<=first+1) return {};
            exe=QString::fromUtf8(args.constData()+first+1,second-first-1).replace('\\','/');
            leaf=exe.section('/',-1);
        }
        if (!leaf.endsWith(".exe",Qt::CaseInsensitive)) return {};
    }
    const auto id=key(leaf);
    if (id==poe && !exe.contains("/Path of Exile 2/",Qt::CaseInsensitive) &&
        !(cwd+'/').contains("/Path of Exile 2/",Qt::CaseInsensitive)) return {};
    return id;
}

bool Scan::current(qint64 nowMs) const {
    return complete && startedMs>=0 && nowMs>=startedMs && nowMs-startedMs<scanPeriod.count();
}
static Scan collect(QSet<QString> wanted,bool enumerate) {
    Scan result;
    result.startedMs=sample_clock::bootMs();
    auto *dir=::opendir("/proc");
    if (!dir) return result;
    const auto close=qScopeGuard([dir]{::closedir(dir);});
    const int proc=::dirfd(dir);
    if (proc<0) return result;
    int count=0;
    while (enumerate || !wanted.isEmpty()) {
        errno=0;
        const auto *entry=::readdir(dir);
        if (!entry) {result.complete=errno==0;return result;}
        if (entry->d_name[0]<'0' || entry->d_name[0]>'9') continue;
        if (++count>processLimit) return result;
        // Pin this pid directory until all reads complete, including during
        // rapid PID reuse. Never walk a path supplied by the detected process.
        const int pid=::openat(proc,entry->d_name,O_DIRECTORY|O_PATH|O_CLOEXEC|O_NOFOLLOW);
        if (pid<0) continue;
        const auto closePid=qScopeGuard([pid]{::close(pid);});
        struct stat state{};
        if (::fstat(pid,&state)!=0 || state.st_uid!=::geteuid()) continue;
        const auto exe=linkAt(pid,"exe");
        if (exe.isEmpty()) continue;
        QByteArray args;
        const auto leaf=exe.section('/',-1);
        const bool wine=wineLoader(leaf);
        if (wine) {
            const int fd=::openat(pid,"cmdline",O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);
            if (fd<0) continue;
            const auto closeArgs=qScopeGuard([fd]{::close(fd);});
            args.resize(pathBytes);
            const auto n=::read(fd,args.data(),pathBytes);
            if (n<=0) continue;
            args.resize(n);
        }
        const auto id=identify(exe,args,(wine || key(leaf)==poe)?linkAt(pid,"cwd"):QString{});
        if (enumerate ? validExecutable(id) : wanted.remove(id)) result.found.insert(id);
    }
    result.complete=true;
    return result;
}
Scan scan(QSet<QString> wanted) {return collect(std::move(wanted),false);}
Scan running() {return collect({},true);}
int choose(const Rules &rules,const QSet<QString> &found,const QSet<QString> &suppressed) {
    for (int i=0;i<rules.size();++i) {
        const auto &rule=rules[i];
        const auto id=key(rule.executable);
        if (rule.automatic && found.contains(id) && !suppressed.contains(id)) return i;
    }
    return -1;
}

// A private D-Bus sender lives exactly as long as its lease. Disconnect is
// the fallback on crash, timeout, service loss, or abandoned completion.
// Never send a cookie from a destructor. It might already have been revoked.
class Lease final {
public:
    const QString name=QUuid::createUuid().toString(QUuid::WithoutBraces);
    QString owner,target,previous,reason;
    quint32 cookie=0;
    std::atomic_bool releasing=false;
    ~Lease() { QDBusConnection::disconnectFromBus(name); }
};

bool ownHold(const QJsonObject &provider,const std::shared_ptr<Lease> &lease) {
    if (!lease || provider["owner"]!=lease->owner) return false;
    const auto holds=provider["holds"].toArray();
    return std::any_of(holds.cbegin(),holds.cend(),[&](const QJsonValue &item) {
        return item["Profile"]==lease->target && item["Reason"]==lease->reason &&
               item["ApplicationId"]==profile_limits::application;
    });
}
namespace {
QString unconfirmed() {
    return ui::tr("Fedora-Profil, Dienst oder temporäre Anforderungen nicht bestätigt.",
                  "Fedora profile, provider or temporary requests unconfirmed.");
}
bool exclusive(const QJsonObject &power,const std::shared_ptr<Lease> &lease) {
    const auto holds=power["holds"];
    return holds.isArray() && (lease ? holds.toArray().size()==1 && ownHold(power,lease)
                                     : holds.toArray().isEmpty());
}
Result startHold(const QString &target,const QString &expected,const Permit &permit,qint64 startedMs,
                 const std::shared_ptr<const QLockFile> &pin,const QString &owner,const std::atomic_bool *stop) {
    if (!holdable(target) || (expected!="balanced" && !holdable(expected)) || !owner.startsWith(':') || !permit)
        return {{},unconfirmed()};
    const auto runtime=QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (runtime.isEmpty()) return {{},ui::tr("Sitzungsverzeichnis fehlt.","Session directory unavailable.")};
    QLockFile gate(runtime+"/ktc-cooling.lock");
    gate.setStaleLockTime(0);
    // Borrow only a live pin from the owner. Never trust a PID or pathname.
    if (pin ? !pin->isLocked() : !gate.tryLock(0)) return {{},ui::tr("Messlauf oder Lüftersteuerung aktiv. Profil bleibt unverändert.","A measurement or fan controller is active. Profile unchanged.")};
    auto lease=std::make_shared<Lease>();
    lease->owner=owner;
    lease->target=target;
    lease->previous=expected;
    auto ticket=ppd::request(stop?"comparison":"application",owner,expected,target,lease->name);
    lease->reason="XMG Thermik "+lease->name;
    const auto bus=QDBusConnection::connectToBus(QDBusConnection::SystemBus,lease->name);
    const auto snapshot=energy::captureBefore();
    ticket["before"]=snapshot;
    energy::publishRequest(ticket);
    QString current;
    const auto fail=[&](const QString &error)->Result {
        ticket["after"]=energy::captureBefore();
        energy::publishRequest(ppd::outcome(ticket,false,current,error));
        return {{},error};
    };
    const auto initial=snapshot["energy"].toObject();
    if (!bus.isConnected() || initial["owner"]!=owner || !ppd::available(initial,target) ||
        initial["active"]!=expected || !exclusive(initial,{}) || ppd::owner(bus)!=owner)
        return fail(unconfirmed());
    const auto currentRequest=[&] {
        return (!stop || !stop->load()) && Scan{startedMs,{},true}.current(sample_clock::bootMs());
    };
    auto checking=Phase::Checking;
    if (!currentRequest() || !permit->compare_exchange_strong(checking,Phase::Committed))
        return fail(ui::tr("Anfrage zurückgezogen oder abgelaufen.","Request withdrawn or expired."));
    auto hold=request(owner,"HoldProfile");
    hold<<target<<lease->reason<<QString::fromLatin1(profile_limits::application);
    const auto reply=bus.call(hold,QDBus::Block,int(control_limits::profileRequestTimeout.count()));
    if (reply.type()!=QDBusMessage::ReplyMessage || reply.signature()!="u" ||
        (!reply.service().isEmpty() && reply.service()!=owner))
        return fail(ui::tr("Temporäres Profil unbestätigt. ","Temporary request unconfirmed. ")+reply.errorName());
    lease->cookie=reply.arguments().first().toUInt();
    if (!lease->cookie) return fail(unconfirmed());

    // No second HoldProfile when settings lag. Wait only for the service
    // response. CPU/TuneD verification remains a separate observer phase.
    while (currentRequest() && permit->load()==Phase::Committed) {
        const auto power=energy::readProvider(owner);
        if (power["owner"]!=owner || ppd::owner(bus)!=owner || !currentRequest()) break;
        current=power["active"].toString();
        if (exclusive(power,lease) && current==target) {
            const auto confirmedUs=power["mono_us"].toInteger(-1);
            if (confirmedUs<=ticket["mono_us"].toInteger() || permit->load()!=Phase::Committed) break;
            ticket["after"]=energy::captureBefore();
            if (!currentRequest() || permit->load()!=Phase::Committed) break;
            const auto observed=ticket.value("after")["energy"].toObject();
            if (!exclusive(observed,lease) || observed["active"]!=target) break;
            energy::publishRequest(ppd::outcome(ticket,true,current,{}));
            return {std::move(lease),{},confirmedUs};
        }
        if (!power["holds"].isArray() || (!exclusive(power,lease) && !power["holds"].toArray().isEmpty()) ||
            (current!=target && current!=expected)) break;
        std::this_thread::sleep_for(control_limits::profilePollDelay);
    }
    auto failed=fail(unconfirmed());
    (void)release(std::move(lease));
    return failed;
}
}

Result acquire(const QString &target,const QString &expected,const Permit &permit,qint64 startedMs,
               std::shared_ptr<const QLockFile> pin,const QString &owner) {
    return startHold(target,expected,permit,startedMs,pin,owner,nullptr);
}
Result acquireForComparison(const QString &owner,std::shared_ptr<const QLockFile> pin,const std::atomic_bool &stop) {
    const auto permit=std::make_shared<std::atomic<Phase>>(Phase::Checking);
    return startHold("performance","balanced",permit,sample_clock::bootMs(),pin,owner,&stop);
}
QString checkComparison(const QString &owner,const std::shared_ptr<Lease> &lease) {
    if (!owner.startsWith(':') || (lease && (lease->owner!=owner || lease->releasing.load()))) return unconfirmed();
    const auto bus=lease?QDBusConnection(lease->name):QDBusConnection::systemBus();
    const auto power=energy::readProvider(owner);
    if (power["owner"]!=owner || power["active"]!=(lease?"performance":"balanced") ||
        !exclusive(power,lease) || ppd::owner(bus)!=owner || (lease && lease->releasing.load())) return unconfirmed();
    return {};
}

ReleaseResult release(std::shared_ptr<Lease> lease) {
    if (!lease || !lease->cookie || lease->releasing.exchange(true)) return {{},unconfirmed()};
    auto ticket=ppd::request("release",lease->owner,lease->target,lease->previous);
    ticket["before"]=energy::captureBefore();
    const auto prior=ticket.value("before")["energy"].toObject();
    if (prior["owner"]==lease->owner) ticket["previous"]=prior["active"];
    energy::publishRequest(ticket);
    bool accepted=false;
    {
        const QDBusConnection bus(lease->name);
        // Both identity and caller-specific marker must still match. A
        // manually cancelled hold can disappear without changing the profile.
        if (bus.isConnected() && ownHold(prior,lease) && ppd::owner(bus)==lease->owner) {
            auto message=request(lease->owner,"ReleaseProfile");
            message<<lease->cookie;
            const auto reply=bus.call(message,QDBus::Block,int(control_limits::profileRequestTimeout.count()));
            accepted=reply.type()==QDBusMessage::ReplyMessage && reply.signature().isEmpty() &&
                     (reply.service().isEmpty() || reply.service()==lease->owner);
        }
    }
    QDBusConnection::disconnectFromBus(lease->name);
    const auto observedOwner=ppd::owner(QDBusConnection::systemBus());
    ReleaseResult result;
    if (!observedOwner.isEmpty()) {
        ticket["after"]=energy::captureBefore();
        const auto after=ticket.value("after")["energy"].toObject();
        if (after["owner"]==observedOwner && ppd::owner(QDBusConnection::systemBus())==observedOwner) {
            result.profile=after["active"].toString();
            result.confirmedUs=after["mono_us"].toInteger(-1);
            accepted=accepted && observedOwner==lease->owner && after["holds"].isArray() && !ownHold(after,lease);
        } else accepted=false;
    }
    if (!accepted || result.profile.isEmpty() || result.confirmedUs<=ticket["mono_us"].toInteger())
        result.error=ui::tr("Rückgabe nicht bestätigt oder extern geändert.","Release unconfirmed or externally changed.");
    energy::publishRequest(ppd::outcome(ticket,result.error.isEmpty(),result.profile,result.error));
    return result;
}
}
