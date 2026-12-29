#include "appprofiles.hpp"
#include "sampleclock.hpp"
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusVariant>
#include <QDBusVirtualObject>
#include <QFile>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <cassert>
#include <future>

using namespace ktc::apps;
namespace {
class PowerProfiles final : public QDBusVirtualObject {
public:
    QString current="balanced";
    int holds=0,releases=0;
    bool deny=false,foreign=false,unsupported=false;
    int delayedReads=0;
    QString sender;
    QVariantMap own;
    QVariantMap properties() {
        QList<QVariantMap> requests;
        if (foreign) requests.append(QVariantMap{{"Profile","power-saver"},{"Reason","foreground"},{"ApplicationId","foreign"}});
        if (!own.isEmpty()) requests.append(own);
        QList<QVariantMap> profiles={QVariantMap{{"Profile","balanced"}}};
        if (!unsupported) profiles.append(QVariantMap{{"Profile","performance"}});
        if (!own.isEmpty() && !deny && delayedReads>0 && --delayedReads==0) current="performance";
        return {{"ActiveProfile",current},{"Profiles",QVariant::fromValue(profiles)},
                {"ActiveProfileHolds",QVariant::fromValue(requests)}};
    }
    QString introspect(const QString &) const override {return {};}
    bool handleMessage(const QDBusMessage &m,const QDBusConnection &bus) override {
        if (m.member()=="GetAll") return bus.send(m.createReply(QVariant::fromValue(properties())));
        if (m.member()=="Get")
            return bus.send(m.createReply(QVariant::fromValue(QDBusVariant(current))));
        if (m.member()=="HoldProfile") {
            ++holds;
            assert(!foreign && own.isEmpty());
            sender=m.service();
            own={{"Profile",m.arguments().first()},{"Reason",m.arguments().at(1)},{"ApplicationId",m.arguments().at(2)}};
            if (!deny && !delayedReads) current=m.arguments().first().toString();
            if (deny) current="power-saver";
            return bus.send(m.createReply(QVariant::fromValue(quint32(holds))));
        }
        if (m.member()=="ReleaseProfile") {
            assert(m.arguments().first().toUInt()==quint32(holds));
            assert(!own.isEmpty() && sender==m.service());
            own.clear();
            ++releases;
            current=foreign?"power-saver":"balanced";
            return bus.send(m.createReply());
        }
        return false;
    }
};
void spin(auto done) {
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(8);
    while (!done()) {
        assert(std::chrono::steady_clock::now()<deadline);
        QCoreApplication::processEvents(QEventLoop::AllEvents,10);
        std::this_thread::yield();
    }
}
void privateBus() {
    const auto daemon=QStandardPaths::findExecutable("dbus-daemon");
    if (daemon.isEmpty()) return;
    QProcess proc;
    proc.start(daemon,{"--session","--nofork","--nopidfile","--print-address=1"});
    assert(proc.waitForStarted());
    if (!proc.waitForReadyRead()) {
        const auto error=proc.readAllStandardError();
        if (error.contains("Failed to bind socket")) {
            fprintf(stderr,"Cannot start private D-Bus. Profile hold integration not run.\n");
            return;
        }
        assert(false);
    }
    const auto address=proc.readLine().trimmed();
    assert(address.startsWith("unix:"));
    assert(qputenv("DBUS_SYSTEM_BUS_ADDRESS",address));
    auto bus=QDBusConnection::connectToBus(QString::fromUtf8(address),"fake");
    qDBusRegisterMetaType<QList<QVariantMap>>();
    PowerProfiles fake;
    assert(bus.registerService("org.freedesktop.UPower.PowerProfiles"));
    assert(bus.registerVirtualObject("/org/freedesktop/UPower/PowerProfiles",&fake));
    const auto owner=bus.baseService();
    auto attempt=[&](QString before,Phase p=Phase::Checking,std::shared_ptr<const QLockFile> pin={}) {
        auto permit=std::make_shared<std::atomic<Phase>>(p);
        auto future=std::async(std::launch::async,acquire,"performance",before,permit,ktc::sample_clock::bootMs(),std::move(pin),owner);
        spin([&]{return future.wait_for(std::chrono::seconds(0))==std::future_status::ready;});
        return future.get();
    };
    assert(!attempt("power-saver").lease);
    assert(!attempt("balanced",Phase::Withdrawn).lease);
    assert(fake.holds==0);
    const auto lockFile=QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation)+"/ktc-cooling.lock";
    auto pin=std::make_shared<QLockFile>(lockFile);
    assert(!attempt("balanced",Phase::Checking,pin).lease);
    assert(pin->tryLock(0));
    assert(!attempt("balanced").lease);
    fake.foreign=true;
    assert(!attempt("balanced",Phase::Checking,pin).lease);
    fake.foreign=false;
    fake.unsupported=true;
    assert(!attempt("balanced",Phase::Checking,pin).lease);
    fake.unsupported=false;
    assert(fake.holds==0);
    const auto worker=[](auto task) {
        auto future=std::async(std::launch::async,std::move(task));
        spin([&]{return future.wait_for(std::chrono::seconds(0))==std::future_status::ready;});
        return future.get();
    };
    auto giveBack=[&](auto &result) {
        return worker([&]{return release(std::move(result.lease));});
    };
    fake.delayedReads=2;
    auto result=attempt("balanced",Phase::Checking,pin);
    pin.reset();
    if (!result.lease) fprintf(stderr,"%s\n",qPrintable(result.error));
    assert(result.lease && result.error.isEmpty() && result.confirmedUs>0);
    assert(fake.holds==1 && fake.current=="performance");
    auto released=giveBack(result);
    assert(released.error.isEmpty() && released.profile=="balanced" && released.confirmedUs>result.confirmedUs);
    assert(fake.releases==1);
    assert(fake.current=="balanced");
    fake.deny=true;
    assert(!attempt("balanced").lease);
    spin([&]{return fake.releases==2;});
    assert(fake.holds==2);
    fake.deny=false;
    result=attempt("balanced");
    assert(result.lease);
    // Manual setting cancels the hold, even when it selects the same value.
    fake.own.clear();
    released=giveBack(result);
    assert(fake.releases==2 && released.profile=="performance" && !released.error.isEmpty());
    fake.current="balanced";

    std::atomic_bool stop=true;
    assert(!worker([&]{return acquireForComparison(owner,{},stop);}).lease);
    assert(fake.holds==3);
    stop=false;
    auto verify=[&] {return worker([&]{return checkComparison(owner,result.lease);});};
    assert(verify().isEmpty());
    result=worker([&]{return acquireForComparison(owner,{},stop);});
    assert(result.lease && verify().isEmpty());
    fake.foreign=true;
    assert(!verify().isEmpty());
    released=giveBack(result);
    assert(fake.releases==3 && fake.foreign && released.profile=="power-saver");
    fake.foreign=false;
    fake.current="balanced";

    // A replacement service can reuse the cookie. Neither the old unique
    // recipient nor the replacement may receive ReleaseProfile in this case.
    result=attempt("balanced");
    assert(result.lease);
    auto next=QDBusConnection::connectToBus(QString::fromUtf8(address),"replacement");
    PowerProfiles second;
    assert(next.registerVirtualObject("/org/freedesktop/UPower/PowerProfiles",&second));
    assert(bus.unregisterService("org.freedesktop.UPower.PowerProfiles"));
    assert(next.registerService("org.freedesktop.UPower.PowerProfiles"));
    assert(!verify().isEmpty());
    released=giveBack(result);
    assert(!released.error.isEmpty() && fake.releases==3 && second.releases==0);
    assert(!attempt("balanced").lease && !second.holds);
    QDBusConnection::disconnectFromBus("replacement");
    QDBusConnection::disconnectFromBus("fake");
    proc.terminate();
    assert(proc.waitForFinished());
}
}

int main(int argc,char **argv) {
    QTemporaryDir temp;
    assert(temp.isValid());
    assert(qputenv("XDG_CONFIG_HOME",temp.path().toUtf8()));
    assert(qputenv("XDG_RUNTIME_DIR",temp.path().toUtf8()));
    // Do not allow the test to fall back to the host system bus.
    assert(qputenv("DBUS_SYSTEM_BUS_ADDRESS","unix:path=/invalid"));
    QCoreApplication app(argc,argv);
    const auto id=key("PathOfExileSteam.exe");
    const auto args=QByteArray("wine64")+'\0'+"Z:\\Steam\\Path of Exile 2\\PathOfExile_x64Steam.exe"+'\0';
    assert(identify("/bin/wine64-preloader",args)==id);
    assert(identify("/bin/wine",QByteArray("PathOfExileSteam.exe")+'\0',"/x/Path of Exile 2")==id);
    assert(identify("/bin/wine",QByteArray("PathOfExileSteam.exe")+'\0',"/x/Path of Exile").isEmpty());
    assert(identify("/bin/editor",args)=="editor");
    assert(identify("/bin/wine",args.chopped(1)).isEmpty());
    assert(identify("/bin/WineGame")!="winegame");
    assert(identify("/bin/wine",args.chopped(1)+".bak"+'\0')!=id);
    const auto ours=QFileInfo(QCoreApplication::applicationFilePath()).fileName();
    const auto found=scan({ours});
    assert(found.current(ktc::sample_clock::bootMs()) && found.found.contains(ours));
    assert(!found.current(found.startedMs-1) && !found.current(found.startedMs+scanPeriod.count()));
    QString error;
    auto initial=load(error);
    assert(initial && initial->isEmpty() && error.isEmpty());
    Rule game{"Spielen","PathOfExileSteam.exe","performance","power-saver",true,ktc::curve::early()};
    game.cooling->predictive=true;
    const Rule another{"Andere","other-app","","",true,ktc::curve::quiet()};
    Rules rules{game,another};
    assert(choose(rules,{id,"other-app"},{})==0);
    assert(choose(rules,{id,"other-app"},{id})==1);
    assert(choose(rules,{id},{id})==-1);
    auto invalid=game;
    invalid.automatic=false;
    assert(choose({invalid},{id},{})==-1);
    invalid.automatic=true;
    invalid.title="Doppelt";
    invalid.executable="PathOfExile_x64Steam.exe";
    assert(!validate({game,invalid}).isEmpty());
    invalid.ac="turbo";
    assert(!validate({invalid}).isEmpty());
    invalid=game;
    invalid.cooling->fan1[0]=0;
    assert(!validate({invalid}).isEmpty());
    for (const auto &name:{"","../hidden","run*","file\nname","X:\\run.exe"}) {
        invalid=game;
        invalid.executable=name;
        assert(!validate({invalid}).isEmpty());
    }
    assert(save({},rules).isEmpty());
    assert(load(error)==rules && error.isEmpty());
    assert(!save({},{}).isEmpty() && load(error)==rules);
    assert(save(rules,{}).isEmpty());
    QFile file(temp.path()+"/KeyTempControl/application-profiles.json");
    assert(file.open(QIODevice::WriteOnly));
    file.write(R"({"version":1,"rules":[{"title":"Ill-typed","automatic":"true"}]})");
    file.close();
    assert(!load(error) && !error.isEmpty());
    assert(!save({},rules).isEmpty());
    privateBus();
}
