#pragma once
#include "net_passive_detail.hpp"
#include "net_passive_limits.h"
#include <QDeadlineTimer>
#include <array>
#include <cstring>
#include <linux/rtnetlink.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace ktc::netdiag::passive {
// Netlink only guarantees four-byte alignment, even for 64-bit counters.
template<class T>
bool copy(Bytes bytes, T &value) {
    if (bytes.size() < sizeof(T)) return false;
    std::memcpy(&value,bytes.data(),sizeof(T));
    return true;
}

template<class Visit>
bool attributes(Bytes bytes, Visit visit) {
    while (!bytes.empty()) {
        rtattr a{};
        if (!copy(bytes,a) || a.rta_len < RTA_LENGTH(0) ||
            RTA_ALIGN(a.rta_len) > bytes.size()) return false;
        if (!visit(a.rta_type & NLA_TYPE_MASK, bytes.subspan(RTA_LENGTH(0),a.rta_len - RTA_LENGTH(0))))
            return false;
        bytes = bytes.subspan(RTA_ALIGN(a.rta_len));
    }
    return true;
}

// One local socket per bounded kernel snapshot. Discard incomplete dumps.
class NetlinkReader {
    const int fd;
    unsigned serial = 0;
    QDeadlineTimer &deadline;

public:
    NetlinkReader(QDeadlineTimer &budget,int protocol)
        : fd(::socket(AF_NETLINK,SOCK_DGRAM|SOCK_NONBLOCK|SOCK_CLOEXEC,protocol)),deadline(budget) {}
    NetlinkReader(const NetlinkReader &) = delete;
    NetlinkReader &operator=(const NetlinkReader &) = delete;
    ~NetlinkReader() { if (fd >= 0) ::close(fd); }

    template<class Query,class Visitor>
    bool request(Query &q, unsigned response, Visitor visitor) {
        if (fd < 0 || deadline.hasExpired() || q.header.nlmsg_len > sizeof(q)) return false;
        q.header.nlmsg_seq = ++serial;
        sockaddr_nl kernel{};
        kernel.nl_family = AF_NETLINK;
        if (::sendto(fd,&q,q.header.nlmsg_len,0,reinterpret_cast<sockaddr *>(&kernel),sizeof(kernel)) !=
            q.header.nlmsg_len) return false;
        std::array<char,datagramBytes> buffer;
        for (unsigned i = 0; i < datagramLimit; ++i) {
            pollfd item{fd,POLLIN,0};
            if (deadline.hasExpired() || ::poll(&item,1,int(deadline.remainingTime())) != 1) return false;
            sockaddr_nl peer{};
            socklen_t length = sizeof(peer);
            const auto count = ::recvfrom(fd,buffer.data(),buffer.size(),MSG_TRUNC,
                                           reinterpret_cast<sockaddr *>(&peer),&length);
            if (count <= 0 || std::size_t(count) > buffer.size() || length != sizeof(peer) ||
                peer.nl_family != AF_NETLINK || peer.nl_pid != 0 || deadline.hasExpired()) return false;
            Bytes bytes(buffer.data(),std::size_t(count));
            while (!bytes.empty()) {
                nlmsghdr h{};
                if (!copy(bytes,h) || h.nlmsg_seq != serial || h.nlmsg_len < NLMSG_HDRLEN ||
                    h.nlmsg_len > bytes.size() || NLMSG_ALIGN(h.nlmsg_len) > bytes.size() ||
                    h.nlmsg_flags & NLM_F_DUMP_INTR) return false;
                auto payload = bytes.subspan(NLMSG_HDRLEN,h.nlmsg_len - NLMSG_HDRLEN);
                if (h.nlmsg_type == NLMSG_DONE) {
                    int result{};
                    return (q.header.nlmsg_flags & NLM_F_DUMP) && copy(payload,result) && result == 0;
                }
                if (h.nlmsg_type != response || !visitor(payload)) return false;
                if (!(q.header.nlmsg_flags & NLM_F_DUMP)) return true;
                bytes = bytes.subspan(NLMSG_ALIGN(h.nlmsg_len));
            }
        }
        return false;
    }
};
}
