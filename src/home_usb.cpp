#include "home_usb.hpp"
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusReply>
#include <QFile>
#include <QMap>
#include <QVariantMap>
#include <algorithm>

namespace ktc::home::usb {
namespace {
using Interfaces=QMap<QString,QVariantMap>;
using Objects=QMap<QDBusObjectPath,Interfaces>;
constexpr auto block="org.freedesktop.UDisks2.Block";
constexpr auto drive="org.freedesktop.UDisks2.Drive";

bool sameDisk(const QString &blockRoot,const UsbIdentity &id) {
    if (id.sequence<=0 || id.disk.isEmpty() ||
        !std::all_of(id.disk.cbegin(),id.disk.cend(),[](QChar c){return c.isLetterOrNumber();})) return false;
    QFile file(blockRoot+"/"+id.disk+"/diskseq");
    if (!file.open(QIODevice::ReadOnly|QIODevice::Unbuffered)) return false;
    bool ok=false;
    const auto sequence=file.readLine(64).trimmed().toLongLong(&ok);
    return ok && sequence==id.sequence;
}
QString deviceName(QByteArray bytes) {
    if (bytes.endsWith('\0')) bytes.chop(1);
    return QFile::decodeName(bytes);
}
std::optional<QByteArrayList> mountPoints(const QVariantMap &fs) {
    const auto mounts=fs.value("MountPoints");
    if (mounts.metaType()==QMetaType::fromType<QByteArrayList>()) return mounts.value<QByteArrayList>();
    if (mounts.metaType()!=QMetaType::fromType<QDBusArgument>() ||
        mounts.value<QDBusArgument>().currentSignature()!="aay") return {};
    return qdbus_cast<QByteArrayList>(mounts);
}
struct Target {
    QString path,drivePath,mount;
    bool powerOff=false,shared=false;
};
std::optional<Target> identify(const Objects &devices,const Volume &selected) {
    const auto &id=*selected.target;
    Target result;
    QString parentDrive;
    for (auto it=devices.cbegin();it!=devices.cend();++it) {
        const auto data=it->value(block);
        const auto device=deviceName(data.value("Device").toByteArray());
        const auto path=data.value("Drive").value<QDBusObjectPath>().path();
        if (device=="/dev/"+id.disk) parentDrive=path;
        if (device!="/dev/"+selected.device) continue;
        if (!result.path.isEmpty() || !path.startsWith("/org/freedesktop/UDisks2/drives/") ||
            data.value("HintSystem",true).toBool() || data.value("HintIgnore",true).toBool() ||
            data.value("IdUsage")!="filesystem" || data.value("IdType")!=id.filesystem ||
            data.value("IdUUID").toString()!=id.uuid) return {};
        const auto mounts=mountPoints(it->value(filesystem));
        if (!mounts || mounts->size()>1) return {};
        if (!mounts->isEmpty()) {
            result.mount=deviceName(mounts->first());
            if (!result.mount.startsWith('/') || result.mount=="/") return {};
        }
        result.path=it.key().path();
        result.drivePath=path;
    }
    if (result.path.isEmpty() || parentDrive!=result.drivePath) return {};
    const auto props=devices.value(QDBusObjectPath(parentDrive)).value(drive);
    if (props.value("ConnectionBus")!="usb") return {};
    result.powerOff=props.value("CanPowerOff").toBool();
    // Never power off another mounted partition or another slot in a reader.
    const auto sibling=props.value("SiblingId").toString();
    for (auto it=devices.cbegin();it!=devices.cend();++it) {
        if (it.key().path()==parentDrive || it.key().path()==result.path) continue;
        if (!sibling.isEmpty() && it->value(drive).value("SiblingId")==sibling) result.shared=true;
        const auto data=it->value(block);
        if (data.value("Drive").value<QDBusObjectPath>().path()!=parentDrive) continue;
        if (it->contains(filesystem)) {
            const auto mounts=mountPoints(it->value(filesystem));
            if (!mounts || !mounts->isEmpty()) result.shared=true;
        } else if (!data.value("IdUsage").toString().isEmpty()) result.shared=true;
    }
    return result;
}

QString owner(const QDBusConnection &bus) {
    auto message=QDBusMessage::createMethodCall("org.freedesktop.DBus","/org/freedesktop/DBus",
                                                "org.freedesktop.DBus","GetNameOwner");
    message<<QString::fromLatin1(service);
    const QDBusReply<QString> reply=bus.call(message,QDBus::Block,int(readTimeout.count()));
    return reply.isValid()?reply.value():QString{};
}

std::optional<Objects> snapshot(const QDBusConnection &bus,const QString &endpoint) {
    static const auto types=[] {
        qDBusRegisterMetaType<QByteArrayList>();
        qDBusRegisterMetaType<Interfaces>();
        return qDBusRegisterMetaType<Objects>();
    }();
    Q_UNUSED(types)
    const auto query=QDBusMessage::createMethodCall(endpoint,root,"org.freedesktop.DBus.ObjectManager","GetManagedObjects");
    const QDBusReply<Objects> reply=bus.call(query,QDBus::Block,int(readTimeout.count()));
    if (!reply.isValid()) return {};
    return reply.value();
}

Result failure(const QDBusMessage &reply) {
    const auto name=reply.errorName();
    if (name.endsWith(".DeviceBusy")) return Result::Busy;
    if (name.contains(".NotAuthorized") || name.endsWith(".AccessDenied") || name.endsWith(".Cancelled"))
        return Result::Denied;
    if (name.endsWith(".AlreadyMounted") || name.endsWith(".NotMounted") || name.endsWith(".UnknownObject"))
        return Result::Changed;
    if (name.startsWith("org.freedesktop.UDisks2.Error.")) return Result::Failed;
    return Result::Unconfirmed;
}
}

Result detail::changeOn(const Volume &selected,const QDBusConnection &bus,const QString &blockRoot) {
    if (!selected.usb || !selected.target || !sameDisk(blockRoot,*selected.target)) return Result::Changed;
    // Address the original daemon throughout, including the readback. A
    // replacement service must not inherit a partially completed ejection.
    const auto endpoint=owner(bus);
    if (!endpoint.startsWith(':')) return Result::Unavailable;
    const auto before=snapshot(bus,endpoint);
    if (!before) return Result::Unavailable;
    const auto target=identify(*before,selected);
    if (!target || target->mount!=selected.mount || !sameDisk(blockRoot,*selected.target)) return Result::Changed;
    const auto call=[&](const QString &path,const QString &iface,const QString &method) {
        auto request=QDBusMessage::createMethodCall(endpoint,path,iface,method);
        request<<QVariantMap{}; // UDisks defaults, in particular no forced or lazy unmount.
        const auto timeout=std::chrono::duration_cast<std::chrono::milliseconds>(actionTimeout);
        return bus.call(request,QDBus::Block,int(timeout.count()));
    };
    const bool mount=selected.mount.isEmpty();
    const auto reply=call(target->path,filesystem,mount?"Mount":"Unmount");
    if (reply.type()!=QDBusMessage::ReplyMessage) return failure(reply);
    if (reply.signature()!=(mount?"s":"")) return Result::Unconfirmed;
    const auto after=snapshot(bus,endpoint);
    if (!after || !sameDisk(blockRoot,*selected.target)) return Result::Unconfirmed;
    const auto current=identify(*after,selected);
    if (!current || current->path!=target->path || current->drivePath!=target->drivePath)
        return Result::Unconfirmed;
    if (mount)
        return !current->mount.isEmpty() && current->mount==reply.arguments().first().toString()
            ?Result::Mounted:Result::Unconfirmed;
    if (!current->mount.isEmpty()) return Result::Unconfirmed;
    if (current->shared || target->shared) return Result::OtherVolumes;
    if (!current->powerOff || !target->powerOff) return Result::Unmounted;
    if (!sameDisk(blockRoot,*selected.target)) return Result::Unconfirmed;
    const auto off=call(current->drivePath,drive,"PowerOff");
    if (off.type()!=QDBusMessage::ReplyMessage || !off.signature().isEmpty())
        return failure(off)==Result::Unconfirmed?Result::Unconfirmed:Result::PowerOffFailed;
    // A successful call can precede the removal notification. Never ask
    // the user to unplug a drive that the service still reports as present.
    const auto remaining=snapshot(bus,endpoint);
    if (!remaining || remaining->contains(QDBusObjectPath(current->drivePath))) return Result::Unconfirmed;
    return Result::Ejected;
}

Result change(const Volume &selected) {
    return detail::changeOn(selected,QDBusConnection::systemBus(),"/sys/class/block");
}
}
