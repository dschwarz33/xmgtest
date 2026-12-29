#include "home_data.hpp"
#include "appprofiles.hpp"
#include "net_limits.h"
#include "netlink_reader.hpp"
#include "sensorlimits.h"
#include "telemetry.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QScopeGuard>
#include <QSet>
#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstddef>
#include <dirent.h>
#include <fcntl.h>
#include <limits>
#include <linux/inet_diag.h>
#include <linux/sock_diag.h>
#include <linux/tcp.h>
#include <memory>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace ktc::home {
namespace {
using namespace limits;
struct CloseDir { void operator()(DIR *p) const { ::closedir(p); } };
using Directory=std::unique_ptr<DIR,CloseDir>;

template<class T> std::optional<T> number(QByteArrayView field) {
    if (field.isEmpty()) return {};
    T value{};
    const auto parsed=std::from_chars(field.begin(),field.end(),value);
    if (parsed.ec!=std::errc{} || parsed.ptr!=field.end()) return {};
    return value;
}
QByteArray readAt(int dir,const char *name) {
    const auto fd=::openat(dir,name,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
    if (fd<0) return {};
    char buf[sensor_limits::attributeBytes];
    const auto count=::read(fd,buf,sizeof(buf));
    ::close(fd);
    return count>0 && count<ssize_t(sizeof(buf)) ? QByteArray(buf,count) : QByteArray{};
}
QString plain(QString text) {
    for (auto &ch:text) if (!ch.isPrint()) ch=QChar::Space;
    return text.simplified();
}

// Use TCP_INFO for the user's own sockets. Neither packet payloads nor
// endpoint addresses leave the kernel reader. UDP rates remain unknown.
using Sockets=QHash<unsigned,TcpCounter>;
std::optional<Sockets> tcpInfo() {
    using namespace netdiag::passive;
    QDeadlineTimer deadline(pollBudget,Qt::PreciseTimer);
    NetlinkReader socket(deadline,NETLINK_SOCK_DIAG);
    Sockets result;
    const auto user=::geteuid();
    const auto read=[&](Bytes bytes) {
        inet_diag_msg msg{};
        if (!copy(bytes,msg)) return false;
        if (msg.idiag_uid!=user || !msg.idiag_inode) return true;
        const auto valid=attributes(bytes.subspan(sizeof(msg)),[&](unsigned kind,Bytes data) {
            if (kind!=INET_DIAG_INFO) return true;
            tcp_info info{};
            if (data.size()<offsetof(tcp_info,tcpi_bytes_received)+sizeof(info.tcpi_bytes_received) ||
                result.size()>=socketLimit) return false;
            std::memcpy(&info,data.data(),std::min(data.size(),sizeof(info)));
            const auto &id=msg.id.idiag_cookie;
            result.insert(msg.idiag_inode,{(quint64(id[1])<<32)|id[0],
                                           info.tcpi_bytes_received,info.tcpi_bytes_acked});
            return true;
        });
        return valid && result.contains(msg.idiag_inode);
    };
    for (int family:{AF_INET,AF_INET6}) {
        struct { nlmsghdr header{}; inet_diag_req_v2 filter{}; } q;
        q.header.nlmsg_type=SOCK_DIAG_BY_FAMILY;
        q.header.nlmsg_len=NLMSG_LENGTH(sizeof(q.filter));
        q.header.nlmsg_flags=NLM_F_REQUEST|NLM_F_DUMP;
        q.filter.sdiag_family=family;
        q.filter.sdiag_protocol=IPPROTO_TCP;
        q.filter.idiag_ext=1u<<(INET_DIAG_INFO-1);
        q.filter.idiag_states=~0u;
        if (!socket.request(q,SOCK_DIAG_BY_FAMILY,read)) return {};
    }
    return result;
}

bool associate(int dir,const Sockets &sockets,Counters &task,int &budget,QDeadlineTimer &deadline) {
    if (sockets.isEmpty()) return true;
    if (budget<=0 || deadline.hasExpired()) return false;
    const auto fd=::openat(dir,"fd",O_RDONLY|O_CLOEXEC|O_DIRECTORY);
    if (fd<0) return false;
    Directory files(::fdopendir(fd));
    if (!files) {::close(fd);return false;}
    while (true) {
        errno=0;
        const auto *entry=::readdir(files.get());
        if (!entry) return errno==0;
        if (entry->d_name[0]=='.') continue;
        if (--budget<0 || deadline.hasExpired()) return false;
        // Only the socket:[inode] prefix and decimal inode are relevant.
        char target[32];
        const auto n=::readlinkat(fd,entry->d_name,target,sizeof(target));
        if (n<0) {if (errno==ENOENT) continue;return false;}
        const QByteArrayView value(target,n);
        constexpr auto prefix=QByteArrayView("socket:[");
        if (!value.startsWith(prefix) || !value.endsWith(']')) continue;
        const auto inode=number<unsigned>(value.sliced(prefix.size()).chopped(1));
        if (inode && sockets.contains(*inode)) task.connections.insert(*inode,sockets.value(*inode));
    }
}
std::optional<double> rate(std::optional<quint64> a,std::optional<quint64> b,double seconds) {
    if (!a || !b || *a>*b || seconds<=0) return {};
    return double(*b-*a)/seconds;
}
}

std::optional<Counters> parseTask(const QByteArray &stat,const QByteArray &io,long pageBytes) {
    const auto left=stat.indexOf('('),right=stat.lastIndexOf(')');
    if (pageBytes<=0 || left<0 || right<=left+1 || right+2>=stat.size()) return {};
    const auto fields=stat.mid(right+2).simplified().split(' ');
    if (fields.size()<=rssIndex || fields[0]=="Z") return {};
    const auto user=number<quint64>(fields[userIndex]),kernel=number<quint64>(fields[kernelIndex]);
    const auto birth=number<quint64>(fields[birthIndex]),resident=number<quint64>(fields[rssIndex]);
    if (!user || !kernel || !birth || !resident || *user>std::numeric_limits<quint64>::max()-*kernel ||
        *resident>quint64(std::numeric_limits<qint64>::max()/pageBytes)) return {};
    Counters out;
    out.name=plain(QString::fromUtf8(stat.mid(left+1,right-left-1)));
    if (out.name.isEmpty()) return {};
    out.birth=*birth;
    out.ticks=*user+*kernel;
    out.resident=double(*resident)*pageBytes;
    for (const auto &line:io.split('\n')) {
        const auto parts=line.simplified().split(' ');
        if (parts.size()!=2) continue;
        if (parts[0]=="read_bytes:") out.reads=number<quint64>(parts[1]);
        if (parts[0]=="write_bytes:") out.writes=number<quint64>(parts[1]);
    }
    return out;
}

Snapshot collect() {
    Snapshot out;
    out.stamp=sample_clock::currentStamp();
    out.clockHz=::sysconf(_SC_CLK_TCK);
    out.cpus=::sysconf(_SC_NPROCESSORS_ONLN);
    const auto pageBytes=::sysconf(_SC_PAGESIZE);
    const auto user=::geteuid();
    Directory root(::opendir("/proc"));
    if (!root || !out.stamp.valid()) return out;
    QDeadlineTimer deadline(scanBudget,Qt::PreciseTimer);
    const auto sockets=tcpInfo();
    int descriptors=descriptorLimit,entries=0;
    QHash<unsigned,int> holders;
    while (const auto *entry=::readdir(root.get())) {
        const auto pid=number<int>(entry->d_name);
        if (!pid || *pid<=0) continue;
        if (++entries>apps::processLimit || deadline.hasExpired()) {out.partial=true;break;}
        // Keep one directory descriptor for the whole task. If the task
        // exits, a recycled PID cannot silently supply the rest of the row.
        const int dir=::openat(::dirfd(root.get()),entry->d_name,O_RDONLY|O_CLOEXEC|O_DIRECTORY|O_NOFOLLOW);
        if (dir<0) continue;
        struct stat meta{};
        if (::fstat(dir,&meta)==0 && meta.st_uid==user) {
            auto task=parseTask(readAt(dir,"stat"),readAt(dir,"io"),pageBytes);
            if (task) {
                task->tcpKnown=sockets && associate(dir,*sockets,*task,descriptors,deadline);
                for (auto it=task->connections.cbegin();it!=task->connections.cend();++it) ++holders[it.key()];
                out.tasks.insert(*pid,std::move(*task));
            }
        }
        ::close(dir);
    }
    // Shared connections cannot be attributed to an individual process.
    for (auto &task:out.tasks)
        for (auto it=task.connections.cbegin();it!=task.connections.cend();++it)
            if (holders.value(it.key())!=1) task.tcpKnown=false;
    return out;
}

QList<Row> rows(const Snapshot &previous,const Snapshot &current) {
    const auto elapsed=sample_clock::ageUs(previous.stamp,current.stamp);
    const double seconds=double(elapsed)/usPerSecond;
    QList<Row> list;
    for (auto it=current.tasks.cbegin();it!=current.tasks.cend();++it) {
        const auto &t=it.value();
        Row &row=list.emplaceBack(Row{it.key(),t.name,t.resident,{},{},{},{},{}});
        row.birth=t.birth;
        const auto a=previous.tasks.constFind(it.key());
        if (a==previous.tasks.cend() || a->name!=t.name || a->birth!=t.birth ||
            elapsed<=0 || elapsed>netdiag::limits::us(processLifetime)) continue;
        if (current.cpus>0 && current.clockHz>0 && current.cpus==previous.cpus &&
            current.clockHz==previous.clockHz && a->ticks<=t.ticks)
            row.cpu=std::min(percent,percent*double(t.ticks-a->ticks)/current.clockHz/current.cpus/seconds);
        row.read=rate(a->reads,t.reads,seconds);
        row.write=rate(a->writes,t.writes,seconds);
        if (!a->tcpKnown || !t.tcpKnown || t.connections.size()!=a->connections.size()) continue;
        if (t.connections.isEmpty()) {row.noTcp=true;continue;}
        double rx=0,tx=0;
        bool matched=true;
        for (auto sock=t.connections.cbegin();sock!=t.connections.cend();++sock) {
            const auto old=a->connections.constFind(sock.key());
            if (old==a->connections.cend() || old->cookie!=sock->cookie ||
                old->received>sock->received || old->acked>sock->acked) {matched=false;break;}
            rx+=double(sock->received-old->received);
            tx+=double(sock->acked-old->acked);
        }
        if (matched) {row.download=rx/seconds;row.upload=tx/seconds;}
    }
    return list;
}

bool mayStop(const Target &target) {
    // Protect the monitor, session infrastructure and display server.
    static const QSet<QString> protectedNames{"xmg-thermik","ktc","systemd","dbus-broker",
        "dbus-daemon","kwin_wayland","kwin_x11","plasmashell","Xwayland","Xorg",
        "gnome-shell","gnome-session-b","ksmserver","startplasma-way"};
    return target.pid>1 && target.pid!=::getpid() && target.birth && !target.name.isEmpty() &&
        !protectedNames.contains(target.name);
}

StopResult stopTasks(const QList<Target> &targets) {
    StopResult result;
    QList<pollfd> pending;
    QSet<int> seen;
    const auto release=qScopeGuard([&]{for (auto &item:pending) if (item.fd>=0) ::close(item.fd);});
    const auto pageBytes=::sysconf(_SC_PAGESIZE);
    for (const auto &target:targets) {
        if (!mayStop(target) || seen.contains(target.pid)) {++result.failed;continue;}
        seen.insert(target.pid);
        const int fd=int(::syscall(SYS_pidfd_open,target.pid,0));
        if (fd<0) {
            if (errno==ESRCH) ++result.changed;
            else ++result.failed;
            continue;
        }
        // Pin the signal destination before checking ownership and start time.
        // If /proc now refers to a successor, the old pidfd cannot signal it.
        const auto path="/proc/"+QByteArray::number(target.pid);
        Directory dir(::opendir(path.constData()));
        struct stat meta{};
        const auto task=dir && ::fstat(::dirfd(dir.get()),&meta)==0 && meta.st_uid==::geteuid()
            ?parseTask(readAt(::dirfd(dir.get()),"stat"),{},pageBytes):std::nullopt;
        if (!task || task->birth!=target.birth || task->name!=target.name) ++result.changed;
        else if (::syscall(SYS_pidfd_send_signal,fd,SIGTERM,nullptr,0)==0) {
            pending.append({fd,POLLIN,0});
            continue;
        } else if (errno==ESRCH) ++result.changed;
        else ++result.failed;
        ::close(fd);
    }
    QDeadlineTimer deadline(limits::exitGrace,Qt::PreciseTimer);
    result.pending=int(pending.size());
    while (result.pending && !deadline.hasExpired()) {
        const auto ready=::poll(pending.data(),pending.size(),int(deadline.remainingTime()));
        if (ready<0 && errno==EINTR) continue;
        if (ready<=0) break;
        bool observed=false;
        for (auto &item:pending) {
            if (item.fd<0 || !(item.revents&(POLLIN|POLLHUP))) continue;
            ::close(item.fd);
            item.fd=-1;
            ++result.exited;
            --result.pending;
            observed=true;
        }
        if (!observed) break;
    }
    return result;
}
QJsonObject liveNetwork(const QJsonObject &row,int &remainingMs) {
    const auto network=row.value("network").toObject();
    const auto sampled=row.value("mono_us").toInteger(-1);
    const auto stamp=network.value("mono_us").toInteger(-1);
    const auto limit=network.value("max_age_ms").toInteger(-1);
    if (network["state"]!="valid" || remainingMs<=0 || remainingMs>curve::maxAgeMs ||
        stamp<=0 || stamp>sampled || limit<=0 || limit>sample_clock::millis(netdiag::limits::us(netdiag::limits::lifetime))) return {};
    const auto left=limit-sample_clock::millis(sampled-stamp)-(curve::maxAgeMs-remainingMs);
    if (left<=0) return {};
    remainingMs=std::min(remainingMs,int(left));
    return network;
}

Inventory parseInventory(const QByteArray &json) {
    if (json.size()>inventoryBytes) return {};
    const auto root=QJsonDocument::fromJson(json).object().value("blockdevices");
    if (!root.isArray()) return {};
    Inventory result;
    QSet<QString> disks,seen;
    for (const auto &node:root.toArray()) {
        const auto disk=node.toObject();
        const auto name=disk["kname"].toString();
        if (disk["type"]!="disk" || name.isEmpty() || name.startsWith("zram") ||
            disk["size"].toInteger(-1)<=0 || disks.contains(name)) continue;
        disks.insert(name);
        const bool usb=disk["tran"]=="usb";
        if (usb) ++result.usbDrives;
        else ++result.drives;
        const auto before=result.volumes.size();
        QJsonArray queue{disk};
        while (!queue.isEmpty()) {
            const auto item=queue.takeAt(0).toObject();
            for (const auto &child:item["children"].toArray()) queue.append(child);
            const auto device=item["kname"].toString();
            const auto uuid=item["uuid"].toString();
            const auto type=item["fstype"].toString();
            if (type.isEmpty() || type=="swap" || device.isEmpty()) continue;
            QString mount;
            for (const auto &value:item["mountpoints"].toArray()) {
                const auto path=value.toString();
                if (path.startsWith('/') && (mount.isEmpty() || path.size()<mount.size())) mount=path;
            }
            if (!usb && (mount.isEmpty() || mount=="/boot" || mount.startsWith("/boot/"))) continue;
            // Clones on different USB devices may have identical filesystem IDs.
            const auto key=usb || uuid.isEmpty()?device:uuid;
            if (seen.contains(key)) continue;
            seen.insert(key);
            const auto size=item["fssize"].toInteger(-1);
            const auto used=item["fsused"].toInteger(-1);
            auto label=plain(item["label"].toString());
            if (label.isEmpty()) label=usb?plain(disk["model"].toString()):mount;
            if (label.isEmpty()) label=device;
            Volume volume{label,device,mount,size>0?size:item["size"].toInteger(-1),
                          used>=0 && used<=size?used:-1,usb};
            const auto sequence=disk["disk-seq"].toInteger(-1);
            if (usb && sequence>0 && (device==name || item["type"]=="part") &&
                item["children"].toArray().isEmpty() && item["mountpoints"].toArray().size()<=1 &&
                mount!="/" && type!="crypto_LUKS" && !type.endsWith("_member"))
                volume.target=UsbIdentity{name,uuid,type,sequence};
            result.volumes.append(std::move(volume));
        }
        if (before==result.volumes.size())
            result.volumes.append({plain(disk["model"].toString()),name,{},disk["size"].toInteger(-1),-1,usb});
    }
    result.valid=true;
    return result;
}

Inventory inventory() {
    QProcess lsblk;
    lsblk.setStandardErrorFile(QProcess::nullDevice());
    lsblk.start("/usr/bin/lsblk",{"--json","--tree","--bytes","--output",
        "KNAME,TYPE,TRAN,SIZE,FSSIZE,FSUSED,MOUNTPOINTS,FSTYPE,UUID,LABEL,MODEL,DISK-SEQ"});
    if (!lsblk.waitForFinished(int(inventoryTimeout.count()))) {
        lsblk.kill();
        return {};
    }
    if (lsblk.exitStatus()!=QProcess::NormalExit || lsblk.exitCode()!=0 ||
        lsblk.bytesAvailable()>inventoryBytes) return {};
    return parseInventory(lsblk.readAllStandardOutput());
}
}
