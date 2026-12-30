#include "gaming_nm.hpp"
#include "gaming_nm_limits.h"
#include "net_passive_detail.hpp"
#include "net_passive_limits.h"
#include "sampleclock.hpp"

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusVariant>
#include <QSet>
#include <QUuid>
#include <algorithm>
#include <optional>

namespace ktc::gaming {
namespace {
namespace nm=nm_limits;
namespace radio=netdiag::passive;
using Path=QDBusObjectPath;
using Paths=QList<Path>;
using Settings=QMap<QString,QVariantMap>;

bool present(const QString &path) {
    return path.startsWith('/') && path!="/";
}
QString pathOf(const QVariant &v) {
    return v.value<Path>().path();
}
QString text(const QVariant &v) {
    return v.metaType().id()==QMetaType::QString ? v.toString() : QString{};
}
QByteArray bytes(const QVariant &v) {
    return v.metaType().id()==QMetaType::QByteArray ? v.toByteArray() : QByteArray{};
}
QByteArray address(const QVariant &v) {
    const auto value=text(v).toLatin1().toLower();
    const auto decoded=QByteArray::fromHex(value);
    if (decoded.size()!=nm::addressBytes || decoded.toHex(':')!=value ||
        decoded==QByteArray(nm::addressBytes,'\0') || (decoded.front() & 1)) return {};
    return decoded;
}

// Blocking only on the dedicated gaming worker. One boot-time deadline covers
// the entire snapshot so a large or slow settings provider cannot extend it.
struct Reader {
    QDBusConnection bus=QDBusConnection::systemBus();
    std::stop_token stop;
    qint64 started=sample_clock::bootMs();
    QString owner;

    explicit Reader(std::stop_token token={}):stop(token) {}

    QVariant call(const QString &dest,const QString &path,const QString &iface,const QString &method,
                  const QVariantList &args,const QString &signature,bool write=false) const {
        if (dest.isEmpty() || !present(path) || !bus.isConnected()) return {};
        auto message=QDBusMessage::createMethodCall(dest,path,iface,method);
        message.setAutoStartService(false);
        message.setArguments(args);
        const auto now=sample_clock::bootMs();
        const auto remaining=nm::snapshotBudget.count()-(now-started);
        if (started<0 || now<started || remaining<=0 || stop.stop_requested()) return {};
        const auto timeout=write ? nm::activationBudget.count() : remaining;
        const auto reply=bus.call(message,QDBus::Block,int(timeout));
        // Once sent, do not discard an acknowledgement on cancellation.
        const auto end=sample_clock::bootMs();
        if ((!write && (end<now || end-started>nm::snapshotBudget.count() || stop.stop_requested())) ||
            reply.type()!=QDBusMessage::ReplyMessage || reply.signature()!=signature ||
            reply.arguments().size()!=1 || !radio::matchingSender(dest,reply.service())) return {};
        return reply.arguments().first();
    }

    QString currentOwner() const {
        const auto id=call("org.freedesktop.DBus","/org/freedesktop/DBus","org.freedesktop.DBus",
                           "GetNameOwner",{radio::manager},"s").toString();
        return id.startsWith(':') ? id : QString{};
    }
    QVariant get(const QString &path,const QString &iface,const QString &key) const {
        return call(owner,path,"org.freedesktop.DBus.Properties","Get",{iface,key},"v")
                  .value<QDBusVariant>().variant();
    }
    QString primary() const {
        return pathOf(get(radio::managerPath,radio::manager,"PrimaryConnection"));
    }
    bool idle() const {
        return pathOf(get(radio::managerPath,radio::manager,"ActivatingConnection"))=="/";
    }
    quint64 version(const QString &path) const {
        const auto v=get(path,nm::profile,"VersionId");
        return v.metaType().id()==QMetaType::ULongLong ? v.toULongLong() : 0;
    }
    bool saved(const QString &path) const {
        const auto unsaved=get(path,nm::profile,"Unsaved");
        return unsaved.metaType().id()==QMetaType::Bool && !unsaved.toBool();
    }
    bool hasState(const QString &path,const QString &iface,quint32 expected) const {
        const auto v=get(path,iface,"State");
        return v.metaType().id()==QMetaType::UInt && v.toUInt()==expected;
    }
    bool isDefault(const QString &path) const {
        const auto has=[&](const QString &key) {
            const auto v=get(path,nm::active,key);
            return v.metaType().id()==QMetaType::Bool && v.toBool();
        };
        return has("Default") || has("Default6");
    }
};

struct Profile {
    QString path,name;
    QUuid uuid;
    quint64 revision=0;
    QByteArray ssid,bssid;
    QString interfaceName,keyManagement;
    bool operator==(const Profile &) const=default;
    bool matches(const QByteArray &network,const QByteArray &ap,const QString &device) const {
        return !uuid.isNull() && ssid==network && (bssid.isEmpty() || bssid==ap) &&
               (interfaceName.isEmpty() || interfaceName==device);
    }
};

Profile parse(const QString &path,const Settings &data) {
    const auto group=data.value("connection");
    const auto wifi=data.value(nm::wifi);
    const auto mode=text(wifi.value("mode"));
    Profile result;
    result.path=path;
    result.name=text(group.value("id"));
    result.uuid=QUuid(text(group.value("uuid")));
    result.ssid=bytes(wifi.value("ssid"));
    result.bssid=bytes(wifi.value("bssid"));
    result.interfaceName=text(group.value("interface-name"));
    result.keyManagement=text(data.value("802-11-wireless-security").value("key-mgmt"));
    if (text(group.value("type"))!=nm::wifi || (!mode.isEmpty() && mode!="infrastructure") ||
        result.ssid.isEmpty() || result.ssid.size()>nm::maxSsidBytes ||
        (wifi.contains("bssid") && result.bssid.size()!=nm::addressBytes)) return {};
    return result;
}

struct Catalog {
    QString owner;
    Profile current,target,original;
    bool operator==(const Catalog &) const=default;
};

// GetSettings excludes secrets. Keep only the handful of compatibility
// fields of our candidates. Never enumerate nearby radios or request a scan.
Catalog resolve(const Reader &reader,const QString &current,const QString &original,
                const QUuid &selected,QList<Profile> *candidates) {
    const auto raw=reader.call(reader.owner,nm::settingsPath,nm::settings,"ListConnections",{},"ao");
    const auto paths=qdbus_cast<Paths>(raw);
    if (paths.isEmpty() || paths.size()>nm::maxProfiles) return {};
    Catalog out;
    QSet<QString> seen;
    QSet<QUuid> identities;
    for (const auto &p:paths) {
        const auto path=p.path();
        if (!present(path) || seen.contains(path)) return {};
        seen.insert(path);
        const auto version=reader.version(path);
        const auto data=qdbus_cast<Settings>(reader.call(reader.owner,path,nm::profile,"GetSettings",{},"a{sa{sv}}"));
        const auto name=text(data.value("connection").value("id"));
        if (name.isEmpty()) return {};
        const auto id=QUuid(text(data.value("connection").value("uuid")));
        if (!id.isNull()) {
            if (identities.contains(id)) return {};
            identities.insert(id);
        }
        const bool chosen=selected.isNull()?name==nm::gamingName:id==selected;
        if (!chosen && !candidates && path!=current && path!=original) continue;
        auto candidate=parse(path,data);
        candidate.revision=version;
        if (candidates && !candidate.bssid.isEmpty()) candidates->append(candidate);
        if (chosen && !candidates) {
            if (!out.target.path.isEmpty() || candidate.bssid.size()!=nm::addressBytes) return {};
            out.target=candidate;
        }
        if (path==current) out.current=candidate;
        if (path==original) out.original=candidate;
    }
    out.owner=reader.owner;
    return out;
}

// A settings path and a UUID can survive in-place edits (including unrelated
// fields such as DNS and routes). Pin both profiles to NM's per-profile serial.
bool unchanged(const Reader &reader,const Profile &p) {
    return p.revision && reader.version(p.path)==p.revision && reader.saved(p.path);
}

bool safeLabel(const QString &label) {
    return !label.isEmpty() && label.size()<=nm::maxLabel && label==label.trimmed() &&
        std::all_of(label.cbegin(),label.cend(),[](QChar c){return c.isPrint();});
}

struct Snapshot {
    Wifi wifi;
    Catalog catalog;
    QString ap;
    qint64 started=-1;
};
struct Receipt {
    QString owner,device,active;
    Profile original,target;
    bool identifies(const Wifi &w) const {
        return w.owner==owner && w.active==active;
    }
};

bool same(const Wifi &a,const Wifi &b) {
    return a.available && b.available && a.connected && b.connected && a.eligible && b.eligible &&
           a.owner==b.owner && a.device==b.device && a.active==b.active &&
           a.profile==b.profile && a.target==b.target && a.gaming==b.gaming;
}
}

struct Network::State {
    QUuid selected;
    Snapshot last;
    quint64 serial=0;
    std::optional<Receipt> claim;
    // Consuming a claim revokes write permission immediately. Keep only the
    // expected result until the first connected snapshot of the return path.
    std::optional<Receipt> pendingReturn;

    Snapshot inspect(Reader &reader,bool fresh,QList<ProfileChoice> *choices=nullptr) const {
        Snapshot out;
        auto &w=out.wifi;
        out.started=reader.started;
        reader.owner=reader.currentOwner();
        if (reader.owner.isEmpty()) return out;
        w.owner=reader.owner;
        w.active=reader.primary();
        w.available=!w.active.isEmpty();
        if (!present(w.active)) return out;
        if (text(reader.get(w.active,nm::active,"Type"))!=nm::wifi) return out;
        const auto devices=qdbus_cast<Paths>(reader.get(w.active,nm::active,"Devices"));
        if (devices.size()!=1) return out;
        w.device=devices.first().path();
        w.profile=pathOf(reader.get(w.active,nm::active,"Connection"));
        if (!present(w.device) || !present(w.profile)) return out;
        const auto scan=reader.get(w.device,radio::wireless,"LastScan");
        if (scan.metaType().id()==QMetaType::LongLong && scan.toLongLong()>=0 &&
            scan.toLongLong()<=sample_clock::bootMs()) w.lastScanMs=scan.toLongLong();

        const auto connected=[&] {
            return reader.hasState(w.device,radio::device,nm::deviceState) &&
                   reader.hasState(w.active,nm::active,nm::activeState) &&
                   reader.isDefault(w.active) && reader.idle() &&
                   pathOf(reader.get(w.device,radio::device,"ActiveConnection"))==w.active;
        };
        if (!connected()) return out;
        out.ap=pathOf(reader.get(w.device,radio::wireless,"ActiveAccessPoint"));
        if (!present(out.ap)) return out;
        const auto hardware=address(reader.get(out.ap,radio::accessPoint,"HwAddress"));
        const auto ssid=bytes(reader.get(out.ap,radio::accessPoint,"Ssid"));
        const auto link=text(reader.get(w.device,radio::device,"Interface"));
        const auto uuid=QUuid(text(reader.get(w.active,nm::active,"Uuid")));
        if (hardware.isEmpty() || ssid.isEmpty() || ssid.size()>nm::maxSsidBytes ||
            link.isEmpty() || uuid.isNull()) return out;
        // The steady state needs only the current profiles' version counters.
        // Discover the unique target afresh immediately before each command.
        const auto &cache=last.catalog;
        const bool owned=claim && claim->identifies(w);
        const bool confirming=pendingReturn && pendingReturn->identifies(w);
        const auto base=owned ? claim->original.path : QString{};
        QList<Profile> candidates;
        if (!fresh && !confirming && cache.owner==w.owner && cache.current.path==w.profile &&
            cache.original.path==base && !cache.target.path.isEmpty())
            out.catalog=cache;
        else
            out.catalog=resolve(reader,w.profile,base,selected,choices?&candidates:nullptr);
        const auto &current=out.catalog.current;
        const auto &target=out.catalog.target;
        const bool usable=current.uuid==uuid && current.matches(ssid,hardware,link) && unchanged(reader,current);
        const auto fits=[&](const Profile &p) {
            return usable && p.matches(ssid,hardware,link) && !p.bssid.isEmpty() &&
                   current.keyManagement==p.keyManagement &&
                   (current.path==p.path || unchanged(reader,p));
        };
        QList<ProfileChoice> display;
        if (choices && usable) {
            QSet<QString> labels,duplicates;
            for (const auto &candidate:candidates) {
                if (labels.contains(candidate.name)) duplicates.insert(candidate.name);
                labels.insert(candidate.name);
            }
            for (const auto &candidate:candidates) {
                if (duplicates.contains(candidate.name) || !safeLabel(candidate.name) || !fits(candidate)) continue;
                display.append({candidate.name==nm::gamingName?QUuid{}:candidate.uuid,
                                candidate.name,candidate.path==current.path,candidate.uuid});
            }
        }
        const bool compatible=fits(target) &&
            (!owned || (claim->device==w.device && claim->target==target && current==target &&
                        claim->original==out.catalog.original && claim->original.matches(ssid,hardware,link) &&
                        unchanged(reader,claim->original))) &&
            (!confirming || (pendingReturn->device==w.device && pendingReturn->original==current &&
                             pendingReturn->target==target));
        // A DHCP transition can race a read. Never mix samples; preserve the
        // provider identity while the caller waits for the accepted request.
        if (!connected() || pathOf(reader.get(w.device,radio::wireless,"ActiveAccessPoint"))!=out.ap ||
            reader.primary()!=w.active || reader.currentOwner()!=w.owner) {
            Snapshot transition;
            transition.wifi.owner=reader.currentOwner();
            if (transition.wifi.owner==w.owner) {
                transition.wifi.active=reader.primary();
                transition.wifi.available=!transition.wifi.active.isEmpty();
            }
            return transition;
        }
        if (choices) *choices=std::move(display);
        w.connected=true;
        if (compatible) {
            w.target=target.path;
            w.eligible=true;
            w.gaming=w.profile==w.target;
        }
        return out;
    }
};

Network::Network(QUuid selected):d(std::make_unique<State>()) {d->selected=selected;}
QList<ProfileChoice> Network::choices() {
    Reader reader;
    QList<ProfileChoice> result;
    (void)State{}.inspect(reader,true,&result);
    return result;
}
Network::~Network()=default;
Wifi Network::read() {
    Reader reader;
    d->last=d->inspect(reader,false);
    if (d->pendingReturn && d->pendingReturn->identifies(d->last.wifi) && d->last.wifi.connected)
        d->pendingReturn.reset();
    if (!d->last.wifi.eligible) d->last.catalog={};
    else d->last.wifi.ticket=++d->serial;
    return d->last.wifi;
}

QString Network::activate(const Wifi &expected,bool restore,const QString &originalProfile,std::stop_token stop) {
    const auto &previous=d->last;
    const auto now=sample_clock::bootMs();
    if (!expected.ticket || expected.ticket!=previous.wifi.ticket || stop.stop_requested() ||
        previous.started<0 || now<previous.started ||
        now-previous.started>nm::maxSnapshotAge.count() || !same(expected,previous.wifi) ||
        restore!=expected.gaming) return {};
    Reader reader(stop);
    const auto current=d->inspect(reader,true);
    const auto &w=current.wifi;
    if (!same(w,expected) || current.ap!=previous.ap || current.catalog!=previous.catalog) return {};
    QString destination=w.target;
    if (restore) {
        if (!d->claim) return {};
        const auto &claim=*d->claim;
        if (w.owner!=claim.owner || w.device!=claim.device || w.active!=claim.active ||
            current.catalog.target!=claim.target || current.catalog.original!=claim.original ||
            originalProfile!=claim.original.path) return {};
        destination=originalProfile;
    }

    // One dispatch per observation. A missing reply is ambiguous, not a
    // reason to retry. NM has no compare-and-swap ActivateConnection method.
    d->last={};
    d->claim.reset();
    d->pendingReturn.reset();
    const auto requested=pathOf(reader.call(w.owner,radio::managerPath,radio::manager,"ActivateConnection",
        {QVariant::fromValue(Path(destination)),QVariant::fromValue(Path(w.device)),
         QVariant::fromValue(Path(current.ap))},"o",true));
    if (!present(requested) || requested==w.active) return {};
    if (restore)
        d->pendingReturn=Receipt{w.owner,w.device,requested,current.catalog.original,current.catalog.target};
    else
        d->claim=Receipt{w.owner,w.device,requested,current.catalog.current,current.catalog.target};
    return requested;
}
}
