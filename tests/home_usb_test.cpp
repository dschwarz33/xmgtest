#include "home_usb.hpp"
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusVirtualObject>
#include <QDir>
#include <QFile>
#include <QFutureWatcher>
#include <QTemporaryDir>
#include <QtConcurrentRun>
#include <cassert>

namespace {
using namespace ktc::home;
using Interfaces=QMap<QString,QVariantMap>;
using Objects=QMap<QDBusObjectPath,Interfaces>;
const QString root="/org/freedesktop/UDisks2";
const QString disk=root+"/block_devices/sdz",partition=disk+"1",drive=root+"/drives/example";
const QString fs="org.freedesktop.UDisks2.Filesystem",block="org.freedesktop.UDisks2.Block";
const QString controller="org.freedesktop.UDisks2.Drive",mount="/run/media/example/Stick";

class Fake final:public QDBusVirtualObject {
public:
    bool mounted=false,power=true,sibling=false,other=false,system=false,usb=true,ignoreChange=false;
    bool present=true;
    QString error,failAt,sequenceFile;
    QStringList actions;
    void sequence(const QByteArray &value) {
        QFile file(sequenceFile);
        assert(file.open(QIODevice::WriteOnly|QIODevice::Truncate));
        assert(file.write(value)==value.size());
    }
    QString introspect(const QString &) const override {return {};}
    Objects inventory() const {
        if (!present) return {};
        const auto driveId=QVariant::fromValue(QDBusObjectPath(drive));
        const auto points=[](bool active) {
            QByteArrayList paths;
            if (active) paths.append(mount.toUtf8()+'\0');
            return QVariantMap{{"MountPoints",QVariant::fromValue(paths)}};
        };
        Objects result;
        result[QDBusObjectPath(drive)][controller]={{"ConnectionBus",usb?"usb":"ata"},{"SiblingId","shared"},{"CanPowerOff",power}};
        result[QDBusObjectPath(disk)][block]={{"Drive",driveId},{"Device",QByteArray("/dev/sdz")+'\0'}};
        auto &part=result[QDBusObjectPath(partition)];
        part[block]={{"Drive",driveId},{"Device",QByteArray("/dev/sdz1")+'\0'},{"IdUsage","filesystem"},
                     {"IdUUID","1234"},{"IdType","vfat"},{"HintSystem",system},{"HintIgnore",false}};
        part[fs]=points(mounted);
        if (other) {
            auto &extra=result[QDBusObjectPath(disk+"2")];
            extra[block]={{"Drive",driveId},{"Device",QByteArray("/dev/sdz2")+'\0'}};
            extra[fs]=points(true);
        }
        if (sibling) result[QDBusObjectPath(drive+"2")][controller]={{"SiblingId","shared"}};
        return result;
    }
    bool handleMessage(const QDBusMessage &m,const QDBusConnection &bus) override {
        if (m.member()=="GetManagedObjects") {
            assert(m.path()==root && m.interface()=="org.freedesktop.DBus.ObjectManager");
            return bus.send(m.createReply(QVariant::fromValue(inventory())));
        }
        assert(m.signature()=="a{sv}" && qdbus_cast<QVariantMap>(m.arguments().first()).isEmpty());
        actions<<m.member();
        if (m.member()==failAt) return bus.send(m.createErrorReply(error,"test error"));
        if (m.member()=="PowerOff") {
            assert(!mounted && !other && !sibling && m.path()==drive && m.interface()==controller);
            if (failAt!="keep") present=false;
        } else {
            assert(m.path()==partition && m.interface()==fs);
            if (m.member()=="Mount") {
                assert(!mounted);
                mounted=!ignoreChange;
                return bus.send(m.createReply(mount));
            }
            assert(m.member()=="Unmount" && mounted);
            mounted=ignoreChange;
            if (failAt=="replace") sequence("82\n");
        }
        return bus.send(m.createReply());
    }
};
}

int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    qDBusRegisterMetaType<QByteArrayList>();
    qDBusRegisterMetaType<Interfaces>();
    qDBusRegisterMetaType<Objects>();
    // CTest supplies a private session bus. No system bus or real block
    // device is used, even if a test assertion aborts.
    auto service=QDBusConnection::sessionBus();
    auto client=QDBusConnection::connectToBus(QDBusConnection::SessionBus,"usb-test-client");
    assert(client.isConnected() && service.isConnected());
    Fake fake;
    assert(service.registerVirtualObject(root,&fake,QDBusConnection::SubPath));
    assert(service.registerService("org.freedesktop.UDisks2"));
    QTemporaryDir sysfs;
    assert(sysfs.isValid() && QDir(sysfs.path()).mkdir("sdz"));
    fake.sequenceFile=sysfs.filePath("sdz/diskseq");
    fake.sequence("81\n");
    Volume selected{"Example","sdz1",{},10,-1,true,UsbIdentity{"sdz","1234","vfat",81}};
    using enum usb::Result;
    const auto request=[&](usb::Result expected,QStringList actions) {
        fake.actions.clear();
        QEventLoop loop;
        QFutureWatcher<usb::Result> job;
        QObject::connect(&job,&QFutureWatcherBase::finished,&loop,&QEventLoop::quit);
        job.setFuture(QtConcurrent::run(usb::detail::changeOn,selected,client,sysfs.path()));
        loop.exec();
        if (job.result()!=expected || fake.actions!=actions)
            qFatal("Expected %d [%s], received %d [%s]",int(expected),qPrintable(actions.join(',')),
                   int(job.result()),qPrintable(fake.actions.join(',')));
    };
    selected.usb=false;request(Changed,{});selected.usb=true;
    fake.system=true;request(Changed,{});fake.system=false;
    fake.usb=false;request(Changed,{});fake.usb=true;
    selected.target->uuid="5678";request(Changed,{});selected.target->uuid="1234";
    fake.failAt="Mount";fake.error="org.freedesktop.UDisks2.Error.NotAuthorized";
    request(Denied,{"Mount"});
    fake.failAt.clear();
    fake.ignoreChange=true;request(Unconfirmed,{"Mount"});fake.ignoreChange=false;
    request(Mounted,{"Mount"});
    request(Changed,{});
    selected.mount=mount;
    fake.failAt="Unmount";fake.error="org.freedesktop.UDisks2.Error.DeviceBusy";
    request(Busy,{"Unmount"});
    fake.failAt.clear();
    fake.other=true;request(OtherVolumes,{"Unmount"});fake.other=false;
    fake.mounted=true;fake.sibling=true;request(OtherVolumes,{"Unmount"});fake.sibling=false;
    fake.mounted=true;fake.power=false;request(Unmounted,{"Unmount"});fake.power=true;
    fake.mounted=true;fake.ignoreChange=true;request(Unconfirmed,{"Unmount"});fake.ignoreChange=false;
    fake.failAt="PowerOff";request(PowerOffFailed,{"Unmount","PowerOff"});
    fake.mounted=true;fake.failAt="keep";request(Unconfirmed,{"Unmount","PowerOff"});
    fake.mounted=true;fake.failAt.clear();request(Ejected,{"Unmount","PowerOff"});
    fake.present=true;
    fake.mounted=true;fake.failAt="replace";request(Unconfirmed,{"Unmount"});
    request(Changed,{});
    service.unregisterObject(root,QDBusConnection::UnregisterTree);
    QDBusConnection::disconnectFromBus("usb-test-client");
}
