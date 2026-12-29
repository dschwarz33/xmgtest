#pragma once

#include "net_metrics.hpp"
#include "net_limits.h"
#include <QHostAddress>
#include <array>
#include <chrono>
#include <memory>
#include <netinet/icmp6.h>
#include <netinet/ip_icmp.h>

namespace ktc::netdiag {
namespace echo {
// Requested period of the single network worker while probing.
inline constexpr std::chrono::milliseconds workerPeriod{20};
// Allow a normal passive poll in the same worker before declaring a stall.
inline constexpr std::chrono::milliseconds stallThreshold{150};
// One datagram per role and second, measured after successful submission.
inline constexpr std::chrono::microseconds period=std::chrono::seconds(1);
// Response deadline specified for the initial protocol.
inline constexpr std::chrono::microseconds deadline=std::chrono::seconds(1);
// Reporting horizon by send time. A new section always starts empty.
inline constexpr std::chrono::microseconds horizon=std::chrono::seconds(limits::windowSeconds);
// Ignore gaps larger than 1.5 sample periods in the mean absolute change.
inline constexpr std::chrono::microseconds adjacentGap=std::chrono::milliseconds(1500);
// Maximum allowed variation of the realtime-to-monotonic clock offset.
inline constexpr std::chrono::microseconds offsetTolerance=std::chrono::milliseconds(2);
// At most one extra record can straddle the left edge of the reporting window.
inline constexpr std::size_t capacity=horizon/period+1;
// Bound queue processing per descriptor and tick even for malformed traffic.
inline constexpr int receiveBudget=8;
// The wire sequence is short. A per-socket random tag and full local sequence
// in the echoed body disambiguate wraparound and recycled socket identifiers.
// The kernel supplies the checksum and ping socket identifier.
struct Packet {
    quint8 type{},code{};
    quint16 checksum{},id{},wireSequence{};
    quint64 tag{},sequence{};
};
static_assert(sizeof(Packet)==sizeof(icmphdr)+2*sizeof(quint64));
static_assert(sizeof(icmphdr)==sizeof(icmp6_hdr));
static_assert(offsetof(Packet,tag)==sizeof(icmphdr));

struct Stamp {
    qint64 monoUs=-1;
    qint64 wallUs=-1;
};
struct Submission {
    Stamp started;
    qint64 finishedUs=-1;
    int error{};
};
enum class Kind { Empty, Ignore, Reply, Unreachable, Error };
struct Receipt {
    Kind kind=Kind::Empty;
    Packet packet;
    Stamp processed;
    qint64 wallUs=-1; // Socket timestamp, not the time the worker ran.
    int error{};
};
// A channel has at most one connected socket for each of these two roles.
inline constexpr std::array roles{Target::gateway,Target::reference};
[[nodiscard]] constexpr std::size_t index(Target role) {
    return role==Target::gateway?0:1;
}
}

// A transport belongs only to its Echo instance. Received data must belong
// to the connected peer. The scheduler independently verifies packet identity.
class EchoTransport {
public:
    virtual ~EchoTransport()=default;
    virtual qint64 nowUs() const=0;
    virtual int open(Target role,const QHostAddress &peer,quint16 &networkId)=0;
    virtual void close(Target role)=0;
    virtual echo::Submission send(Target role,const echo::Packet &packet)=0;
    virtual echo::Receipt receive(Target role,bool errors)=0;
};
[[nodiscard]] std::unique_ptr<EchoTransport> linuxEchoTransport();
}
