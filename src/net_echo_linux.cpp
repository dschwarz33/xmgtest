#include "net_echo_io.h"
#include "sampleclock.hpp"
#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <limits>
#include <linux/errqueue.h>
#include <sys/socket.h>
#include <unistd.h>

namespace ktc::netdiag {
namespace {
using namespace echo;
using namespace std::chrono;

struct Channel {
    int fd=-1;
    sockaddr_storage peer{};
    ~Channel() { reset(); }
    Channel()=default;
    Channel(const Channel &)=delete;
    Channel &operator=(const Channel &)=delete;

    void reset() {
        if (fd>=0) ::close(fd);
        fd=-1;
        explicit_bzero(&peer,sizeof(peer));
    }
    [[nodiscard]] bool v6() const {return peer.ss_family==AF_INET6;}
    [[nodiscard]] bool matches(const sockaddr_storage &address,socklen_t length) const {
        if (address.ss_family!=peer.ss_family) return false;
        if (v6()) {
            if (length!=sizeof(sockaddr_in6)) return false;
            const auto &a=reinterpret_cast<const sockaddr_in6 &>(address);
            const auto &p=reinterpret_cast<const sockaddr_in6 &>(peer);
            return IN6_ARE_ADDR_EQUAL(&a.sin6_addr,&p.sin6_addr) && a.sin6_scope_id==p.sin6_scope_id;
        }
        return length==sizeof(sockaddr_in) &&
            reinterpret_cast<const sockaddr_in &>(peer).sin_addr.s_addr==
            reinterpret_cast<const sockaddr_in &>(address).sin_addr.s_addr;
    }

    int setup(const QHostAddress &destination,quint16 &id) {
        reset();
        sockaddr_storage binding{};
        socklen_t length{};
        const bool ipv6=destination.protocol()==QAbstractSocket::IPv6Protocol;
        if (ipv6) {
            auto &v=reinterpret_cast<sockaddr_in6 &>(peer);
            binding.ss_family=v.sin6_family=AF_INET6;
            const auto address=destination.toIPv6Address();
            static_assert(sizeof(address)==sizeof(v.sin6_addr));
            std::memcpy(&v.sin6_addr,&address,sizeof(address));
            v.sin6_scope_id=destination.scopeId().toUInt();
            length=sizeof(v);
        } else {
            auto &v=reinterpret_cast<sockaddr_in &>(peer);
            binding.ss_family=v.sin_family=AF_INET;
            v.sin_addr.s_addr=htonl(destination.toIPv4Address());
            length=sizeof(v);
        }
        // This is the Linux ping socket API. Never retry with a raw socket.
        if (::geteuid()==0) return EPERM;
        fd=::socket(peer.ss_family,SOCK_DGRAM|SOCK_NONBLOCK|SOCK_CLOEXEC,
                    ipv6?int(IPPROTO_ICMPV6):int(IPPROTO_ICMP));
        if (fd<0) return errno;
        const int enable=1;
        auto *local=reinterpret_cast<sockaddr *>(&binding);
        if (::setsockopt(fd,SOL_SOCKET,SO_TIMESTAMPNS,&enable,sizeof(enable))<0 ||
            ::setsockopt(fd,ipv6?IPPROTO_IPV6:IPPROTO_IP,ipv6?IPV6_RECVERR:IP_RECVERR,&enable,sizeof(enable))<0 ||
            ::bind(fd,local,length)<0 ||
            ::connect(fd,reinterpret_cast<const sockaddr *>(&peer),length)<0) return errno;
        auto size=length;
        if (::getsockname(fd,local,&size)<0) return errno;
        if (size!=length || binding.ss_family!=peer.ss_family) return EPROTO;
        id=ipv6?reinterpret_cast<const sockaddr_in6 &>(binding).sin6_port:
                reinterpret_cast<const sockaddr_in &>(binding).sin_port;
        return id?0:EPROTO;
    }
};

Stamp stamp() {
    const auto wall=sample_clock::readUs(CLOCK_REALTIME);
    return {sample_clock::readUs(CLOCK_MONOTONIC),wall};
}

qint64 timestamp(const cmsghdr *header) {
    timespec stampValue{};
    std::memcpy(&stampValue,CMSG_DATA(header),sizeof(stampValue));
    if (stampValue.tv_sec<0 ||
        stampValue.tv_sec>=duration_cast<seconds>(microseconds::max()).count() ||
        stampValue.tv_nsec<0 || stampValue.tv_nsec>=nanoseconds(seconds(1)).count()) return -1;
    return microseconds(seconds(stampValue.tv_sec)).count()+
           duration_cast<microseconds>(nanoseconds(stampValue.tv_nsec)).count();
}

class LinuxEcho final : public EchoTransport {
    std::array<Channel,roles.size()> channels;
public:
    qint64 nowUs() const override { return sample_clock::readUs(CLOCK_MONOTONIC); }
    int open(Target role,const QHostAddress &peer,quint16 &id) override {
        auto &c=channels[index(role)];
        const int error=c.setup(peer,id);
        if (error) c.reset();
        return error;
    }
    void close(Target role) override { channels[index(role)].reset(); }
    Submission send(Target role,const Packet &packet) override {
        const int fd=channels[index(role)].fd;
        const auto before=stamp();
        if (before.monoUs<0 || before.wallUs<0) return {before,nowUs(),EIO};
        const auto written=::send(fd,&packet,sizeof(packet),MSG_DONTWAIT|MSG_NOSIGNAL);
        const int error=written<0?errno:written!=sizeof(packet)?EIO:0;
        return {before,nowUs(),error};
    }
    Receipt receive(Target role,bool errors) override {
        const auto &channel=channels[index(role)];
        Receipt receipt;
        sockaddr_storage source{};
        iovec chunk{&receipt.packet,sizeof(receipt.packet)};
        alignas(cmsghdr) unsigned char metadata[CMSG_SPACE(sizeof(timespec))+
            CMSG_SPACE(sizeof(sock_extended_err)+sizeof(sockaddr_in6))]{};
        msghdr msg{};
        msg.msg_name=&source;
        msg.msg_namelen=sizeof(source);
        msg.msg_iov=&chunk;
        msg.msg_iovlen=1;
        msg.msg_control=metadata;
        msg.msg_controllen=sizeof(metadata);
        const auto size=::recvmsg(channel.fd,&msg,MSG_DONTWAIT|(errors?MSG_ERRQUEUE:0));
        if (size<0) {
            const int error=errno;
            if (error==EAGAIN || error==EWOULDBLOCK || error==EINTR) return receipt;
            receipt.kind=Kind::Error;
            receipt.error=error;
            receipt.processed=stamp();
            return receipt;
        }
        receipt.processed=stamp();
        receipt.kind=Kind::Ignore;
        // Refuse incomplete ICMP error quotations: a short wire sequence is
        // not sufficient to assign a delayed error to this particular probe.
        if (size!=sizeof(Packet) || msg.msg_flags&(MSG_TRUNC|MSG_CTRUNC) ||
            !channel.matches(source,msg.msg_namelen)) return receipt;
        for (auto *h=CMSG_FIRSTHDR(&msg);h;h=CMSG_NXTHDR(&msg,h)) {
            if (h->cmsg_level==SOL_SOCKET && h->cmsg_type==SCM_TIMESTAMPNS &&
                h->cmsg_len==CMSG_LEN(sizeof(timespec))) receipt.wallUs=timestamp(h);
            if (!errors || h->cmsg_len<CMSG_LEN(sizeof(sock_extended_err))) continue;
            const bool ipv6=channel.v6();
            if (h->cmsg_level!=(ipv6?IPPROTO_IPV6:IPPROTO_IP) ||
                h->cmsg_type!=(ipv6?IPV6_RECVERR:IP_RECVERR)) continue;
            sock_extended_err detail{};
            std::memcpy(&detail,CMSG_DATA(h),sizeof(detail));
            if (detail.ee_origin==(ipv6?SO_EE_ORIGIN_ICMP6:SO_EE_ORIGIN_ICMP) &&
                detail.ee_type==(ipv6?ICMP6_DST_UNREACH:ICMP_DEST_UNREACH))
                receipt.kind=Kind::Unreachable;
        }
        if (!errors) receipt.kind=Kind::Reply;
        return receipt;
    }
};
}
std::unique_ptr<EchoTransport> linuxEchoTransport() {
    return std::make_unique<LinuxEcho>();
}
}
