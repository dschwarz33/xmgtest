#include "netlink_reader.hpp"
#include "net_passive_detail.hpp"
#include "net_passive_limits.h"
#include "net_address.h"
#include "sampleclock.hpp"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusVariant>
#include <QDeadlineTimer>
#include <QFileInfo>
#include <array>
#include <climits>
#include <cstring>
#include <linux/if_arp.h>
#include <linux/rtnetlink.h>
#include <poll.h>
#include <tuple>
#include <unistd.h>

namespace ktc::netdiag::passive {
namespace {


QByteArray localName(Bytes b) {
    if (b.empty() || b.size() > IFNAMSIZ || b.back() != '\0' ||
        std::memchr(b.data(),'\0',b.size()-1)) return {};
    return QByteArray(b.data(),qsizetype(b.size()-1));
}

}

bool readLink(Bytes bytes, Frame &f, qint64 linkUs) {
    ifinfomsg info{};
    if (!copy(bytes,info) || info.ifi_index <= 0) return false;
    if ((info.ifi_flags & IFF_LOOPBACK) || !(info.ifi_flags & IFF_UP)) return true;
    bool up = info.ifi_flags & IFF_RUNNING;
    Device dev;
    QByteArray kind;
    auto &link = dev.counters;
    link.at = linkUs;
    link.ifIndex = unsigned(info.ifi_index);
    if (!attributes(bytes.subspan(sizeof(info)),[&](unsigned attribute, Bytes value) {
        switch (attribute) {
        case IFLA_IFNAME: dev.name = localName(value); break;
        case IFLA_CARRIER:
            if (value.size() != sizeof(__u8)) return false;
            up = value.front() != 0;
            break;
        case IFLA_CARRIER_CHANGES: {
            __u32 count{};
            if (!copy(value,count)) return false;
            dev.carrierChanges = count;
            break;
        }
        case IFLA_LINKINFO:
            return attributes(value,[&](unsigned subType, Bytes sub) {
                if (subType == IFLA_INFO_KIND) kind = localName(sub);
                return true;
            });
        case IFLA_STATS64: {
            // The UAPI prefix is stable. Older kernels may omit trailing fields.
            rtnl_link_stats64 stats{};
            if (value.size() < offsetof(rtnl_link_stats64,multicast)) return false;
            std::memcpy(&stats,value.data(),offsetof(rtnl_link_stats64,multicast));
            link.rx = {stats.rx_bytes,stats.rx_packets,stats.rx_dropped,stats.rx_errors};
            link.tx = {stats.tx_bytes,stats.tx_packets,stats.tx_dropped,stats.tx_errors};
            break;
        }
        }
        return true;
    })) return false;
    if (!up) return true;
    if (dev.name.isEmpty() || dev.name.contains('/') || dev.name == "." || dev.name == ".." ||
        f.devices.size() >= entryLimit) return false;
    if (kind == "wireguard" || kind == "tun" || kind == "tap" || kind == "xfrm" ||
        kind == "ovpn" || kind == "ipip" || kind == "gre" || kind == "vti" ||
        (info.ifi_flags & IFF_POINTOPOINT))
        dev.type = Type::vpn;
    else if (QFileInfo::exists("/sys/class/net/" + QString::fromLocal8Bit(dev.name) + "/phy80211"))
        dev.type = Type::wifi;
    else if (info.ifi_type == ARPHRD_ETHER && kind.isEmpty()) dev.type = Type::ethernet;
    return f.devices.emplace(unsigned(info.ifi_index),std::move(dev)).second;
}

static QString addressString(Bytes bytes, int family, unsigned index) {
    if ((family == AF_INET && bytes.size() != sizeof(in_addr)) ||
        (family == AF_INET6 && bytes.size() != sizeof(in6_addr))) return {};
    char text[INET6_ADDRSTRLEN]{};
    if (!::inet_ntop(family,bytes.data(),text,sizeof(text))) return {};
    auto address = QString::fromLatin1(text);
    if (family == AF_INET6 && QHostAddress(address).isLinkLocal())
        address += "%" + QString::number(index);
    return address;
}

// Default routes describe available paths. Each approved literal is looked
// up separately in the kernel FIB, which also accounts for policy routing.
bool readRoute(Bytes bytes, Frame &f, Route *lookup) {
    rtmsg info{};
    if (!copy(bytes,info)) return false;
    if (info.rtm_family != AF_INET && info.rtm_family != AF_INET6) return true;
    if (info.rtm_type != RTN_UNICAST ||
        (!lookup && (info.rtm_dst_len || info.rtm_src_len || info.rtm_flags & RTM_F_CLONED))) return true;
    Route route;
    route.table = info.rtm_table;
    Bytes gateway, source;
    bool unsupported = false;
    if (!attributes(bytes.subspan(sizeof(info)),[&](unsigned attribute, Bytes value) {
        switch (attribute) {
        case RTA_OIF: return copy(value,route.index);
        case RTA_TABLE: return copy(value,route.table);
        case RTA_PRIORITY: return copy(value,route.metric);
        case RTA_GATEWAY: gateway = value; break;
        case RTA_PREFSRC: source = value; break;
        case RTA_VIA:
        case RTA_MULTIPATH: unsupported = true; break;
        }
        return true;
    })) return false;
    if (unsupported || !f.devices.contains(route.index)) return true;
    if (!gateway.empty()) {
        route.gateway = addressString(gateway,info.rtm_family,route.index);
        if (route.gateway.isEmpty()) return false;
    }
    if (!source.empty()) {
        route.source = addressString(source,info.rtm_family,route.index);
        if (route.source.isEmpty()) return false;
    }
    if (lookup) {
        *lookup = std::move(route);
        return true;
    }
    auto &best = info.rtm_family == AF_INET ? f.ipv4 : f.ipv6;
    // Prefer tunnel defaults to avoid mistaking the carrier for the full
    // path. For equal kinds prefer the main table, then lower metrics.
    const auto rank = [&](const Route &r) {
        return std::tuple{f.devices.at(r.index).type != Type::vpn,r.table != RT_TABLE_MAIN,r.metric,r.index};
    };
    if (!best || rank(route) < rank(*best)) best = std::move(route);
    return true;
}

namespace {
struct Query {
    nlmsghdr header{};
    union {
        rtmsg route;
        ifinfomsg link;
    } body{};
    std::array<char,RTA_SPACE(sizeof(in6_addr)) + RTA_SPACE(sizeof(unsigned)) + RTA_SPACE(sizeof(std::uint8_t))> extra{};

    explicit Query(unsigned type) {
        header.nlmsg_type = type;
        header.nlmsg_flags = NLM_F_REQUEST | NLM_F_DUMP;
        header.nlmsg_len = NLMSG_LENGTH(type == RTM_GETROUTE ? sizeof(rtmsg) : sizeof(ifinfomsg));
    }

    [[nodiscard]] bool attribute(unsigned type, const void *data, unsigned size) {
        if (size > sizeof(in6_addr) || header.nlmsg_len > sizeof(Query) - RTA_SPACE(size)) return false;
        const rtattr attr{static_cast<unsigned short>(RTA_LENGTH(size)),static_cast<unsigned short>(type)};
        auto *dst = reinterpret_cast<char *>(this) + header.nlmsg_len;
        std::memcpy(dst,&attr,sizeof(attr));
        std::memcpy(dst + RTA_LENGTH(0),data,size);
        header.nlmsg_len += RTA_SPACE(size);
        return true;
    }
};

class Netlink : public NetlinkReader {
public:
    explicit Netlink(QDeadlineTimer &budget) : NetlinkReader(budget,NETLINK_ROUTE) {}

    std::optional<Route> lookup(const QString &ip, Frame &f) {
        if (!validReference(ip)) return {};
        const auto split = ip.indexOf('%');
        const auto text = ip.left(split).toLatin1();
        const auto family = ip.contains(':') ? AF_INET6 : AF_INET;
        std::array<char,sizeof(in6_addr)> bytes{};
        if (::inet_pton(family,text.constData(),bytes.data()) != 1) return {};
        const auto width = family == AF_INET ? sizeof(in_addr) : sizeof(in6_addr);
        Query q(RTM_GETROUTE);
        q.header.nlmsg_flags = NLM_F_REQUEST;
        q.body.route.rtm_family = family;
        q.body.route.rtm_dst_len = width * CHAR_BIT;
        // Match protocol-specific policy rules without connecting a socket or sending data.
        const std::uint8_t protocol=family==AF_INET ? std::uint8_t(IPPROTO_ICMP) : std::uint8_t(IPPROTO_ICMPV6);
        if (!q.attribute(RTA_DST,bytes.data(),width) ||
            !q.attribute(RTA_IP_PROTO,&protocol,sizeof(protocol))) return {};
        if (split >= 0) {
            const auto index = ip.mid(split+1).toUInt();
            if (!q.attribute(RTA_OIF,&index,sizeof(index))) return {};
        }
        Route result;
        if (!request(q,RTM_NEWROUTE,[&](Bytes part) {return readRoute(part,f,&result);}) ||
            !result.index) return {};
        return result;
    }
};

// Keep one timeout across the sequence. Read only the active AP and selected
// properties, never GetAll (which would also retrieve SSID and hardware IDs).
class Manager {
    QDeadlineTimer &deadline;
    QDBusConnection bus = QDBusConnection::systemBus();

    QVariant call(const QString &destination, const QString &object, const QString &iface,
                  const QString &method, const QVariantList &args, const QString &signature) const {
        if (object.isEmpty() || destination.isEmpty() || !bus.isConnected()) return {};
        auto message = QDBusMessage::createMethodCall(destination,object,iface,method);
        message.setAutoStartService(false);
        message.setArguments(args);
        const auto left = deadline.remainingTime();
        if (left <= 0) return {};
        const auto reply = bus.call(message,QDBus::Block,int(left));
        if (deadline.hasExpired() || reply.type() != QDBusMessage::ReplyMessage ||
            reply.signature() != signature || reply.arguments().size() != 1 ||
            !matchingSender(destination,reply.service())) return {};
        return reply.arguments().front();
    }

    QString owner() const {
        const auto value = call("org.freedesktop.DBus","/org/freedesktop/DBus",
                                "org.freedesktop.DBus","GetNameOwner",{manager},"s").toString();
        return value.startsWith(':') ? value : QString{};
    }

public:
    explicit Manager(QDeadlineTimer &budget) : deadline(budget) {}

    void fill(Frame &f) const {
        auto &dev = f.devices.at(f.selected);
        const QString id = owner();
        if (id.isEmpty()) return;
        const auto object = call(id,managerPath,manager,"GetDeviceByIpIface",
                                 {QString::fromLocal8Bit(dev.name)},"o").value<QDBusObjectPath>().path();
        if (object.isEmpty() || object == "/") return;
        const auto get = [&](const QString &path, const QString &iface, const QString &key) {
            return call(id,path,"org.freedesktop.DBus.Properties","Get",{iface,key},"v")
                .value<QDBusVariant>().variant();
        };
        const auto connection = [&] {
            return get(object,device,"ActiveConnection").value<QDBusObjectPath>().path();
        };
        const auto ap = [&] {
            return get(object,wireless,"ActiveAccessPoint").value<QDBusObjectPath>().path();
        };
        Radio r;
        const auto active = connection();
        if (active.isEmpty() || active == "/") return;
        r.connection = id + active;
        const auto type = get(object,device,"DeviceType");
        if (type.metaType().id() != QMetaType::UInt) return;
        if (type.toUInt() == wifiDevice) {
            const auto path = ap();
            if (!path.isEmpty() && path != "/") {
                const auto strength = get(path,accessPoint,"Strength");
                const auto frequency = get(path,accessPoint,"Frequency");
                const auto rate = get(object,wireless,"Bitrate");
                const auto lastScan=get(object,wireless,"LastScan");
                if (lastScan.metaType().id()==QMetaType::LongLong && lastScan.toLongLong()>=0)
                    r.lastScanMs=lastScan.toLongLong();
                if (path != ap()) return;
                r.ap = path;
                if (strength.metaType().id() == QMetaType::UChar) r.signalPct = strength.toUInt();
                if (frequency.metaType().id() == QMetaType::UInt) r.frequencyMHz = frequency.toUInt();
                if (rate.metaType().id() == QMetaType::UInt) r.bitrateKbit = rate.toUInt();
            }
        }
        if (active != connection() || id != owner()) return;
        if (type.toUInt() == wifiDevice) dev.type = Type::wifi;
        if (type.toUInt() == ethernetDevice && dev.type != Type::vpn) dev.type = Type::ethernet;
        f.radio = std::move(r);
    }
};
}

Frame collect(qint64 startedUs, const QString &reference) {
    QDeadlineTimer deadline(pollBudget,Qt::PreciseTimer);
    Netlink kernel(deadline);
    Frame f;
    f.startedUs = startedUs;
    Query links(RTM_GETLINK);
    Query routes(RTM_GETROUTE);
    const auto linkUs = sample_clock::readUs(CLOCK_MONOTONIC);
    if (startedUs < 0 || linkUs < startedUs ||
        !kernel.request(links,RTM_NEWLINK,[&](Bytes b) {return readLink(b,f,linkUs);}) ||
        !kernel.request(routes,RTM_NEWROUTE,[&](Bytes b) {return readRoute(b,f,nullptr);}))
        return f;
    if (validReference(reference)) {
        f.target = reference;
        f.reference = kernel.lookup(reference,f);
    }
    f.selected = primary(f);
    if (f.selected != noLink) {
        const auto gateway = gatewayAddress(f);
        if (!gateway.isEmpty()) {
            f.gateway = kernel.lookup(gateway,f);
        }
        Manager(deadline).fill(f);
    }
    f.available = true;
    return f;
}
}
