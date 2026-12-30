#include "gaming_nm.hpp"
#include "gaming_nm_limits.h"
#include "net_passive_limits.h"
#include "sampleclock.hpp"
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusVariant>
#include <QDBusVirtualObject>
#include <QProcess>
#include <QScopeGuard>
#include <QStandardPaths>
#include <cassert>
#include <future>
#include <utility>

namespace {
using namespace ktc::gaming;
namespace radio=ktc::netdiag::passive;
namespace nm=ktc::gaming::nm_limits;
using Path=QDBusObjectPath;
using Paths=QList<Path>;
using Settings=QMap<QString,QVariantMap>;
using namespace std::chrono_literals;
constexpr int skip=77;
const QString base="/profiles/base", target="/profiles/game";
const QString adapter="/dev/wifi",ap="/ap/home";
const QString before="/active/base", playing="/active/game", handedBack="/active/restored";
const QString first="11111111-2222-4333-8444-555555555555",second="21111111-2222-4333-8444-555555555555";
const QByteArray ssid("Test\0WiFi",9);
const QByteArray bssid=QByteArray::fromHex("020304050607");

QVariant object(const QString &path) {
    return QVariant::fromValue(Path(path));
}

class Fake final : public QDBusVirtualObject {
public:
    bool duplicate=false, unsaved=false, usable=true, defaultRoute=true;
    bool pending=false,deny=false,wrongAck=false,stall=false;
    bool loseLinkOnRead=false;
    quint64 revision=1, sourceRevision=1;
    bool late=false;
    QDBusMessage lateReply;
    qint64 lastScan=ktc::sample_clock::bootMs();
    QString profile=base, active=before, requested,originalUuid=first;
    QString security="wpa-psk", profileName=nm::gamingName;
    QString deviceName="wifi0", apAddress="02:03:04:05:06:07";
    QByteArray targetSsid=ssid, targetBssid=bssid;
    int activations=0,enumerations=0,settingsReads=0;
    std::stop_source *cancel=nullptr;
    QString introspect(const QString &) const override { return {}; }

    QVariant propertyValue(const QString &path,const QString &iface,const QString &key) const {
        if (path==radio::managerPath && iface==radio::manager) {
            if (key=="PrimaryConnection") return object(active);
            if (key=="ActivatingConnection") return object(pending ? "/active/pending" : "/");
        }
        if (path==active && iface==nm::active) {
            if (key=="Type") return nm::wifi;
            if (key=="Devices") return QVariant::fromValue(Paths{Path(adapter)});
            if (key=="Connection") return object(profile);
            if (key=="State") return nm::activeState;
            if (key=="Default") return defaultRoute;
            if (key=="Default6") return false;
            if (key=="Uuid") return profile==base ? originalUuid : second;
        }
        if (path==adapter && iface==radio::device) {
            if (key=="State") return usable ? nm::deviceState : quint32(30);
            if (key=="ActiveConnection") return object(active);
            if (key=="Interface") return deviceName;
        }
        if (path==adapter && iface==radio::wireless) {
            if (key=="LastScan") return lastScan;
            if (key=="ActiveAccessPoint") return object(ap);
        }
        if (path==ap && iface==radio::accessPoint) {
            if (key=="HwAddress") return apAddress;
            if (key=="Ssid") return ssid;
        }
        if (iface==nm::profile && key=="VersionId")
            return path==base ? sourceRevision : revision;
        if ((path==base || path==target) && iface==nm::profile && key=="Unsaved")
            return path==target && unsaved;
        assert(false && "Unplanned or broad property read");
        return {};
    }
    bool handleMessage(const QDBusMessage &m,const QDBusConnection &bus) override {
        const auto args=m.arguments();
        const auto reply=[&](const QVariant &arg) {return bus.send(m.createReply(arg));};
        if (m.interface()=="org.freedesktop.DBus.Properties" && m.member()=="Get") {
            assert(args.size()==2);
            if (stall && args[1]=="PrimaryConnection") return true;
            return reply(QVariant::fromValue(QDBusVariant(
                propertyValue(m.path(),args[0].toString(),args[1].toString()))));
        }
        if (m.member()=="ListConnections" && m.interface()==nm::settings) {
            ++enumerations;
            Paths list{Path(base),Path(target)};
            if (duplicate) list.push_back(Path("/profiles/duplicate"));
            return reply(QVariant::fromValue(list));
        }
        if (m.member()=="GetSettings" && m.interface()==nm::profile) {
            ++settingsReads;
            if (cancel) cancel->request_stop();
            if (loseLinkOnRead) usable=false;
            const bool gaming=m.path()!=base;
            Settings data{{"connection",{{"id",gaming ? profileName : "Home"},
                                           {"uuid",gaming ? second : originalUuid},{"type",nm::wifi}}},
                          {nm::wifi,{{"ssid",gaming ? targetSsid : ssid}}},
                          {"802-11-wireless-security",{{"key-mgmt",gaming ? security : "wpa-psk"}}}};
            if (gaming && !targetBssid.isEmpty()) data[nm::wifi]["bssid"]=targetBssid;
            if (!gaming) data["connection"]["interface-name"]="wifi0";
            return reply(QVariant::fromValue(data));
        }
        if (m.member()=="ActivateConnection" && m.interface()==radio::manager) {
            ++activations;
            assert(m.path()==radio::managerPath && args.size()==3 && m.signature()=="ooo");
            assert(args[1].value<Path>().path()==adapter && args[2].value<Path>().path()==ap);
            requested=args[0].value<Path>().path();
            assert(requested==target || requested==base);
            if (deny) return bus.send(m.createErrorReply(QDBusError::AccessDenied,"denied"));
            if (wrongAck) return reply(playing);
            if (late) {
                lateReply=m.createReply(object(playing));
                return true;
            }
            // The acknowledgement alone must never confirm the connection.
            return reply(object(requested==target ? playing : handedBack));
        }
        assert(false && "Unexpected call, scan or secret request");
        return false;
    }
};

// The virtual service belongs to the test's main thread. The calling side
// runs on a separate worker, so synchronous replies exercise a real bus.
template<class Work>
auto worker(Work work) {
    auto task=std::async(std::launch::async,std::move(work));
    const auto expires=std::chrono::steady_clock::now()+5s;
    while (task.wait_for(0s)!=std::future_status::ready) {
        assert(std::chrono::steady_clock::now()<expires);
        QCoreApplication::processEvents(QEventLoop::AllEvents,10);
        std::this_thread::yield();
    }
    return task.get();
}

void exercise(QDBusConnection &bus,const QString &address) {
    Fake fake;
    assert(bus.registerService(radio::manager));
    assert(bus.registerVirtualObject("/",&fake,QDBusConnection::SubPath));
    Network net;
    const auto read=[&]{return worker([&]{return net.read();});};
    const auto activate=[&](const Wifi &expected,bool restore=false,const QString &original=base,
                            std::stop_token token={}) {
        return worker([&]{return net.activate(expected,restore,original,token);});
    };

    auto w=read();
    assert(w.available && w.connected && w.eligible && !w.gaming);
    assert(w.owner==bus.baseService() && w.active==before && w.device==adapter && w.profile==base);
    assert(w.target==target && w.lastScanMs==fake.lastScan && fake.enumerations==1);
    const auto fresh=read();
    assert(fresh.ticket!=w.ticket && activate(w).isEmpty() && fake.activations==0);
    fake.lastScan=-1;
    assert(read().lastScanMs==-1 && fake.enumerations==1);
    fake.lastScan=ktc::sample_clock::bootMs()+60000;
    assert(read().lastScanMs==-1);
    fake.usable=false;
    assert(!read().connected && fake.enumerations==1);
    fake.usable=true;
    fake.defaultRoute=false;
    assert(!read().connected && fake.enumerations==1);
    fake.defaultRoute=true;
    fake.pending=true;
    assert(!read().connected);
    fake.pending=false;
    fake.active="/";
    assert(!read().connected);
    fake.active=before;
    fake.duplicate=true;
    assert(!read().eligible);
    fake.duplicate=false;
    fake.targetBssid={};
    ++fake.revision;
    assert(!read().eligible);
    fake.targetBssid=QByteArray::fromHex("020304050609");
    ++fake.revision;
    assert(!read().eligible);
    fake.targetBssid=bssid;
    fake.targetSsid="Test";
    ++fake.revision;
    assert(!read().eligible);
    fake.targetSsid=ssid;
    fake.unsaved=true;
    ++fake.revision;
    assert(!read().eligible);
    fake.unsaved=false;
    fake.security="sae";
    ++fake.revision;
    assert(!read().eligible);
    fake.security="wpa-psk";
    fake.profileName="gaming-wlan";
    ++fake.revision;
    assert(!read().eligible);
    fake.profileName=nm::gamingName;
    ++fake.revision;

    w=read();
    assert(w.eligible);
    // Do not trust a cached target during a write even if the revision
    // notification is late or missing.
    fake.duplicate=true;
    assert(activate(w).isEmpty());
    fake.duplicate=false;
    fake.active="/active/manual";
    assert(activate(w).isEmpty());
    fake.active=before;
    fake.loseLinkOnRead=true;
    assert(activate(w).isEmpty());
    fake.loseLinkOnRead=false;
    fake.usable=true;
    ++fake.sourceRevision;
    assert(activate(w).isEmpty());
    // Drop the stale cache, then capture the edited profile's current identity.
    assert(!read().eligible);
    w=read();
    assert(w.eligible);
    ++fake.revision;
    assert(activate(w).isEmpty());
    assert(!read().eligible);
    fake.revision=0;
    assert(!read().eligible);
    ++fake.revision;
    std::stop_source stop;
    w=read();
    fake.cancel=&stop;
    assert(activate(w,false,{},stop.get_token()).isEmpty() && stop.stop_requested());
    fake.cancel=nullptr;
    const int reads=fake.settingsReads;
    assert(activate(w,false,{},stop.get_token()).isEmpty() && fake.settingsReads==reads);
    assert(fake.activations==0);

    fake.deny=true;
    assert(activate(read()).isEmpty() && fake.activations==1);
    fake.deny=false;
    fake.wrongAck=true;
    assert(activate(read()).isEmpty() && fake.activations==2);
    fake.wrongAck=false;
    w=read();
    assert(activate(w)==playing && fake.requested==target);
    assert(activate(w).isEmpty() && fake.activations==3);
    assert(!read().gaming);
    fake.profile=target;
    fake.active=playing;
    fake.defaultRoute=false; // DHCP is pending.
    const auto waiting=read();
    assert(waiting.available && waiting.active==playing && !waiting.connected);
    fake.defaultRoute=true;
    fake.loseLinkOnRead=true; // DHCP changed state mid-snapshot.
    const auto changed=read();
    assert(changed.available && changed.active==playing && !changed.connected && !changed.eligible);
    fake.loseLinkOnRead=false;
    fake.usable=true;
    w=read();
    assert(w.connected && w.eligible && w.gaming && w.active==playing);
    // The device object survives a rename, but only Gaming is unbound.
    fake.deviceName="wifi1";
    assert(activate(w,true).isEmpty() && !read().eligible && fake.activations==3);
    fake.deviceName="wifi0";
    w=read();
    assert(w.gaming);
    assert(activate(w,true,target).isEmpty());
    assert(activate(w,true)==handedBack && fake.activations==4 && fake.requested==base);
    assert(activate(read(),true).isEmpty());
    fake.profile=base;
    fake.active=handedBack;
    w=read();
    assert(w.connected && w.eligible && !w.gaming);
    // The return receipt is read-only and cannot confer ownership of a later
    // manual connection on this device, even with the same Gaming profile.
    fake.profile=target;
    fake.active="/active/manual";
    w=read();
    assert(w.gaming && activate(w,true).isEmpty() && fake.activations==4);
    fake.profile=base;
    fake.active="/active/next";

    assert(activate(read())==playing);
    fake.profile=target;
    fake.active=playing;
    w=read();
    assert(w.gaming);
    ++fake.sourceRevision; // In-place DNS/routing edit, same UUID and path.
    assert(activate(w,true).isEmpty() && !read().eligible);
    --fake.sourceRevision;
    w=read();
    ++fake.revision;
    assert(activate(w,true).isEmpty() && !read().eligible);
    --fake.revision;
    fake.originalUuid="31111111-2222-4333-8444-555555555555";
    ++fake.revision;
    assert(activate(read(),true).isEmpty());
    fake.originalUuid=first;
    fake.active="/active/manual";
    ++fake.revision;
    assert(activate(read(),true).isEmpty());
    assert(fake.activations==5);

    fake.profile=base;
    fake.active=before;
    fake.late=true;
    w=read();
    assert(activate(w).isEmpty() && fake.activations==6);
    assert(activate(w).isEmpty() && fake.activations==6);
    fake.late=false;
    assert(bus.send(fake.lateReply));
    fake.active=playing;
    fake.profile=target;
    w=read();
    assert(w.gaming && activate(w,true).isEmpty() && fake.activations==6);
    fake.stall=true;
    assert(!read().available);
    fake.stall=false;
    fake.profile=base;
    fake.active=before;

    // An acknowledgement precedes DHCP. Only a connected snapshot can
    // consume the return receipt, and both revisions must still match.
    auto expectedActivations=fake.activations;
    const auto requestReturn=[&] {
        assert(activate(read())==playing);
        ++expectedActivations;
        fake.profile=target;
        fake.active=playing;
        const auto game=read();
        assert(game.gaming && activate(game,true)==handedBack);
        ++expectedActivations;
        assert(activate(read(),true).isEmpty());
        assert(fake.activations==expectedActivations);
        fake.profile=base;
        fake.active=handedBack;
        fake.defaultRoute=false;
        assert(!read().connected);
        fake.defaultRoute=true;
    };
    const auto expectConflict=[&] {
        const auto conflict=read();
        assert(conflict.connected && !conflict.eligible && !conflict.ticket);
        assert(activate(conflict).isEmpty());
    };
    requestReturn();
    ++fake.sourceRevision;
    expectConflict();
    requestReturn();
    ++fake.revision;
    expectConflict();
    requestReturn();
    // The new AP and edited target would be mutually compatible if considered
    // in isolation. They do not match the previously accepted request.
    fake.apAddress="02:03:04:05:06:09";
    fake.targetBssid=QByteArray::fromHex("020304050609");
    ++fake.revision;
    expectConflict();
    requestReturn();
    w=read();
    assert(w.connected && w.eligible && !w.gaming && w.active==handedBack);
    requestReturn();
    w=read();
    assert(w.connected && w.eligible && !w.gaming && w.active==handedBack);
    assert(fake.activations==expectedActivations);
    // The local picker lists only saved profiles for this exact access
    // point. Selecting one pins its UUID, not its name or the display index.
    const auto choices=[] {return worker([]{return Network::choices();});};
    auto choicesNow=choices();
    assert(choicesNow.size()==1 && choicesNow.first().id.isNull() &&
           choicesNow.first().name==nm::gamingName && choicesNow.first().savedId==QUuid(second) && !choicesNow.first().active);
    fake.profileName="Other saved Wi-Fi";
    ++fake.revision;
    choicesNow=choices();
    assert(choicesNow.size()==1 && choicesNow.first().id==QUuid(second));
    assert(!read().eligible);
    Network custom{QUuid(second)};
    const auto selected=[&]{return worker([&]{return custom.read();});};
    const auto switchTo=[&](const Wifi &current,bool restore=false){
        return worker([&]{return custom.activate(current,restore,base);});
    };
    assert(selected().eligible);
    fake.unsaved=true;
    assert(choices().isEmpty() && !selected().eligible);
    fake.unsaved=false;
    fake.targetBssid={};
    ++fake.revision;
    assert(choices().isEmpty() && !selected().eligible);
    fake.apAddress="02:03:04:05:06:07";
    fake.targetBssid=bssid;
    ++fake.revision;
    fake.duplicate=true;
    assert(choices().isEmpty() && !selected().eligible);
    fake.duplicate=false;
    fake.security="sae";
    ++fake.revision;
    assert(choices().isEmpty() && !selected().eligible);
    fake.security="wpa-psk";
    ++fake.revision;
    auto customSnap=selected();
    assert(customSnap.eligible);
    ++fake.revision;
    assert(switchTo(customSnap).isEmpty() && fake.activations==expectedActivations);
    assert(!selected().eligible); // Discard the stale cached revision.
    assert(switchTo(selected())==playing && fake.requested==target);
    fake.profile=target;
    fake.active=playing;
    choicesNow=choices();
    assert(choicesNow.size()==1 && choicesNow.first().active);
    assert(switchTo(selected(),true)==handedBack && fake.requested==base);
    fake.profile=base;
    fake.active=handedBack;
    assert(selected().eligible && !selected().gaming);
    expectedActivations+=2;
    assert(fake.activations==expectedActivations);
    fake.profileName=nm::gamingName;
    ++fake.revision;
    w=read();
    assert(w.eligible);

    Fake replacement;
    auto next=QDBusConnection::connectToBus(address,"replacement");
    assert(next.registerVirtualObject("/",&replacement,QDBusConnection::SubPath));
    assert(bus.unregisterService(radio::manager));
    assert(next.registerService(radio::manager));
    assert(activate(w).isEmpty() && !replacement.activations && fake.activations==expectedActivations);
    assert(read().owner==next.baseService());
    assert(next.unregisterService(radio::manager));
    assert(!read().available);
    QDBusConnection::disconnectFromBus("replacement");
    bus.unregisterObject("/",QDBusConnection::UnregisterTree);
}
}

int main(int argc,char **argv) {
    assert(qputenv("DBUS_SYSTEM_BUS_ADDRESS","unix:path=/nonexistent-gaming-nm-test"));
    QCoreApplication app(argc,argv);
    const auto daemon=QStandardPaths::findExecutable("dbus-daemon");
    if (daemon.isEmpty()) return skip;
    QProcess proc;
    proc.start(daemon,{"--session","--nofork","--nopidfile","--print-address=1"});
    assert(proc.waitForStarted());
    const auto cleanup=qScopeGuard([&]{
        if (proc.state()!=QProcess::NotRunning) {
            proc.terminate();
            assert(proc.waitForFinished());
        }
    });
    if (!proc.waitForReadyRead()) {
        if (proc.readAllStandardError().contains("Failed to bind socket")) return skip;
        assert(false);
    }
    const auto address=proc.readLine().trimmed();
    assert(address.startsWith("unix:"));
    assert(qputenv("DBUS_SYSTEM_BUS_ADDRESS",address));
    qDBusRegisterMetaType<Settings>();
    auto bus=QDBusConnection::connectToBus(QString::fromUtf8(address),"test-nm");
    assert(bus.isConnected());
    exercise(bus,QString::fromUtf8(address));
    QDBusConnection::disconnectFromBus("test-nm");
}
