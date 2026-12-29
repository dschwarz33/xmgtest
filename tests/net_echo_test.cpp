#include "net_echo.hpp"
#include "net_echo_io.h"

#include <QJsonDocument>
#include <QtEndian>
#include <cassert>
#include <cerrno>
#include <deque>
#include <utility>
#include <vector>

namespace {
using namespace ktc::netdiag;
using namespace ktc::netdiag::echo;
using namespace std::chrono;

// Documentation prefixes only. Every case injects a transport with no sockets.
const QString gateway="192.0.2.10";
const QString reference="2001:db8::42";
struct Fake final : EchoTransport {
    qint64 now=0,submitDelay=0;
    int opens=0,reads=0,closes=0,openError=0,sendError=0;
    std::array<bool,roles.size()> opened{};
    std::array<std::vector<Packet>,roles.size()> sent;
    std::array<std::deque<Receipt>,roles.size()> inbox;
    qint64 nowUs() const override {return now;}
    int open(Target role,const QHostAddress &,quint16 &id) override {
        assert(!opened[index(role)]);
        ++opens;
        if (openError) return std::exchange(openError,0);
        opened[index(role)]=true;
        id=qToBigEndian(quint16(100+index(role)));
        return 0;
    }
    void close(Target role) override {
        assert(std::exchange(opened[index(role)],false));
        ++closes;
    }
    Submission send(Target role,const Packet &packet) override {
        assert(opened[index(role)]);
        sent[index(role)].push_back(packet);
        now+=submitDelay;
        return {{now,now},now,std::exchange(sendError,0)};
    }
    Receipt receive(Target role,bool errors) override {
        assert(opened[index(role)]);
        ++reads;
        auto &source=inbox[index(role)];
        if (source.empty() || (source.front().kind==Kind::Unreachable)!=errors) return {};
        auto incoming=source.front();
        source.pop_front();
        incoming.processed={now,now};
        return incoming;
    }
    Receipt reply(Target role,qint64 when) const {
        auto packet=sent[index(role)].back();
        assert(packet.type==ICMP_ECHO || packet.type==ICMP6_ECHO_REQUEST);
        packet.type=packet.type==ICMP_ECHO?ICMP_ECHOREPLY:ICMP6_ECHO_REPLY;
        return {Kind::Reply,packet,{},when,0};
    }
};
struct Fixture {
    Fake *io=new Fake;
    Echo echo{std::unique_ptr<EchoTransport>(io)};
    void tick(qint64 at) {
        io->now=at;
        echo.tick(at);
    }
    void runTo(qint64 end) {
        while (io->now<end) tick(std::min<qint64>(end,io->now+microseconds(workerPeriod).count()));
    }
    QJsonObject stats(const char *key="gateway") const {
        return echo.snapshot(io->now).value(key).toObject();
    }
};

void admission() {
    Fixture f;
    f.tick(0);
    assert(!f.echo.active() && !f.io->opens && !f.io->reads && f.io->sent.front().empty());
    for (const auto &bad:{"","name.invalid","::","::ffff:192.0.2.10","ff02::1","255.255.255.255",
                          "192.0.2.10","192.0.2.10/24","fe80::1","224.0.0.1"}) {
        f.echo.start(*bad?gateway:QString{},bad,1);
        assert(!f.echo.active() && !f.io->opens);
    }
    f.io->openError=EACCES;
    f.echo.start(gateway,{},2);
    assert(!f.echo.active() && f.stats()["error"]==EACCES);
    assert(f.stats()["local_errors"]==1 && f.stats()["result"]=="error" &&
           f.stats()["sent_us"].isNull() && f.stats()["deadline_us"].isNull());
    f.io->openError=EAFNOSUPPORT;
    f.echo.start(gateway,reference,3);
    f.tick(0);
    assert(f.echo.active() && f.stats()["local_errors"]==1 && f.stats("reference")["pending"]==1);
    assert(f.io->sent[0].empty() && f.io->sent[1].size()==1);
    f.echo.stop(1);
    assert(f.io->closes==1);
    f.echo.start("fe80::1%3",{},4);
    assert(f.echo.active());
    f.echo.stop(2);
}

void handshake() {
    Fixture f;
    f.echo.start(gateway,reference,1);
    f.echo.start(gateway,{},2);
    assert(f.io->opens==2 && f.io->sent[0].empty());
    f.tick(0);
    f.tick(0);
    assert(f.io->sent[0].size()==1 && f.io->sent[1].size()==1 && f.stats()["pending"]==1);
    auto a=f.io->reply(Target::gateway,3000);
    auto b=f.io->reply(Target::reference,4000);
    auto &queue=f.io->inbox[0];
    auto invalid=a;
    invalid.packet.code=1;
    queue.push_back(invalid);
    invalid=a;
    ++invalid.packet.id;
    queue.push_back(invalid);
    invalid=a;
    ++invalid.packet.wireSequence;
    queue.push_back(invalid);
    invalid=a;
    ++invalid.packet.sequence;
    queue.push_back(invalid);
    invalid=a;
    ++invalid.packet.tag;
    queue.push_back(invalid);
    queue.push_back(b);
    f.tick(5000);
    assert(f.stats()["pending"]==1 && f.stats("reference")["pending"]==1);
    assert(f.stats()["source"]=="icmp4" && f.stats("reference")["source"]=="icmp6");
    assert(f.stats()["state"]=="valid");
    queue.push_back(a);
    queue.push_back(f.io->reply(Target::gateway,6000));
    f.io->inbox[1].push_back(b);
    f.tick(20000);
    assert(f.stats()["last_ms"]==3 && f.stats("reference")["last_ms"]==4);
    assert(f.stats()["result"]=="reply" && f.stats()["last_age_ms"]==17);
    assert(f.stats()["result_us"]==3000 && f.stats()["on_time"]==1 && f.stats()["count"]==1);
    const auto exported=QJsonDocument(f.echo.snapshot(f.io->now)).toJson();
    assert(!exported.contains(gateway.toLatin1()) && !exported.contains(reference.toLatin1()));
    f.runTo(1000000);
    assert(f.stats()["pending"]==1 && f.stats()["sequence"]==2 && f.stats()["result_sequence"]==1);
    queue.push_back(a);
    queue.push_back(f.io->reply(Target::gateway,1005000));
    f.tick(1010000);
    assert(f.stats()["on_time"]==2 && f.stats()["median_ms"]==4 && f.stats()["p95_ms"]==5);
    assert(f.stats()["mean_abs_step_ms"]==2 && f.stats()["last_ms"]==5);
    f.echo.stop(f.io->now);
    f.echo.stop(f.io->now);
    assert(!f.echo.active() && f.io->closes==2 && f.stats("reference")["cancelled"]==1);
    assert(f.stats("reference")["result"]=="cancelled" && f.stats("reference")["state"]=="idle");
    f.echo.start(gateway,{},3);
    f.tick(1020000);
    assert(f.io->sent[0].size()==2 && f.stats()["count"]==0);
    f.runTo(2000000);
    assert(f.io->sent[0].size()==3);
    // Even with the same local identifier and sequence in a new section,
    // the per-socket tag rejects stale data.
    a.wallUs=2001000;
    queue.push_back(a);
    f.tick(2020000);
    assert(f.stats()["pending"]==1 && f.echo.snapshot(f.io->now)["segment"]==3);
}

void timeoutAndErrors() {
    Fixture f;
    f.echo.start(gateway,reference,1);
    f.tick(0);
    auto late=f.io->reply(Target::gateway,1000010);
    f.runTo(990000);
    f.io->inbox[1].push_back(f.io->reply(Target::reference,1000000));
    f.tick(1000000);
    assert(f.stats("reference")["on_time"]==1 && f.stats("reference")["timeouts"]==0);
    assert(f.stats()["timeouts"]==1 && f.stats()["pending"]==1 && f.stats()["late"]==0);
    assert(f.stats()["timeout_pct"].isNull() && f.stats()["result"]=="timeout");
    f.io->inbox[0].push_back(late);
    f.io->inbox[0].push_back(late);
    f.io->inbox[1].push_back({Kind::Unreachable,f.io->sent[1].back(),{},1001000,0});
    f.tick(1020000);
    assert(f.stats()["late"]==1 && f.stats()["timeouts"]==1 && f.stats()["decided"]==1);
    assert(f.stats()["result"]=="late" && f.stats()["timeout_pct"]==100 && f.stats()["last_ms"].isNull());
    assert(f.stats()["echo_loss_pct"]==0 && f.stats()["unanswered"]==0);
    assert(f.stats("reference")["unreachable"]==1 && f.stats("reference")["decided"]==1);
    f.echo.stop(f.io->now);
    assert(f.stats()["cancelled"]==1);
    assert(f.echo.snapshot(61000000)["gateway"].toObject()["count"]==0);

    Fixture g;
    g.echo.start(gateway,{},2);
    g.io->sendError=ENOBUFS;
    g.tick(0);
    assert(!g.echo.active() && g.stats()["error"]==ENOBUFS && g.stats()["local_errors"]==1);
    assert(g.stats()["decided"]==0 && g.io->closes==1);
}

void stopAcrossDeadline() {
    // The last tick (900 ms) found a pending request. Stopping after the
    // deadline without another receive pass must not invent a timeout.
    Fixture pending;
    pending.echo.start(gateway,{},1);
    pending.tick(0);
    pending.runTo(900000);
    assert(pending.stats()["pending"]==1);
    pending.io->now=1100000;
    pending.echo.stop(pending.io->now);
    const auto cancelled=pending.stats();
    assert(cancelled["timeouts"]==0 && cancelled["decided"]==0 && cancelled["pending"]==0);
    assert(cancelled["cancelled"]==1 && cancelled["result"]=="cancelled");
    assert(cancelled["result_us"]==1100000 && pending.io->sent[0].size()==1);

    // A receive failure shortly after a deadline cannot confirm a timeout.
    Fixture failed;
    failed.echo.start(gateway,{},1);
    failed.tick(0);
    failed.runTo(980000);
    failed.io->inbox[0].push_back({Kind::Error,{},{},0,EIO});
    failed.tick(1010000);
    assert(failed.stats()["local_errors"]==1 && failed.stats()["timeouts"]==0);
    assert(failed.stats()["decided"]==0 && failed.stats()["echo_loss_pct"].isNull());

    // A tick at the deadline already settled the first request. Preserve
    // that timeout and cancel only the new, outstanding request.
    Fixture observed;
    observed.echo.start(gateway,{},2);
    observed.tick(0);
    observed.runTo(1000000);
    assert(observed.stats()["timeouts"]==1 && observed.stats()["pending"]==1);
    observed.io->now=1100000;
    observed.echo.stop(observed.io->now);
    const auto stopped=observed.stats();
    assert(stopped["timeouts"]==1 && stopped["decided"]==1 && stopped["pending"]==0);
    assert(stopped["cancelled"]==1 && stopped["result_sequence"]==2);
    assert(stopped["result_us"]==1100000 && observed.io->sent[0].size()==2);
}

void scheduling() {
    Fixture f;
    f.echo.start(gateway,{},1);
    f.io->submitDelay=5000;
    f.tick(0);
    f.io->submitDelay=0;
    assert(f.stats()["sent_us"]==5000 && f.stats()["deadline_us"]==1005000);
    f.io->inbox[0].push_back(f.io->reply(Target::gateway,5100));
    f.tick(3000000);
    assert(f.stats()["uncertain"]==1 && f.stats()["timeouts"]==0 && f.stats()["last_ms"].isNull());
    assert(f.echo.snapshot(f.io->now)["worker_delay_us"].toInteger()>0 && f.io->sent[0].size()==2);
    f.tick(3000001);
    assert(f.io->sent[0].size()==2);
    f.io->inbox[0].push_back(f.io->reply(Target::gateway,-1));
    f.tick(3010000);
    assert(f.stats()["uncertain"]==2);
    f.runTo(4000000);
    auto &queue=f.io->inbox[0];
    for (int i=0;i<receiveBudget;++i) queue.emplace_back().kind=Kind::Ignore;
    queue.push_back(f.io->reply(Target::gateway,4001000));
    f.tick(4020000);
    assert(queue.size()==1 && f.stats()["uncertain"]==3);
    f.tick(4040000);
    assert(f.stats()["on_time"]==0);
    f.runTo(70000000);
    assert(f.stats()["count"]==60 && f.stats()["timeouts"]==59 && f.stats()["pending"]==1);
    f.tick(69000000);
    assert(!f.echo.active() && f.io->closes==1);
}
}

#ifdef KTC_ECHO_WRAP
#include <cstring>
#include <linux/errqueue.h>
#include <unistd.h>

// The test executable replaces the Linux socket boundary. No forwarding,
// real sockets, DNS, network traffic, uid changes or privileges are involved.
namespace syscall_test {
struct SimulatedKernel {
    bool root=false,deny=false,opened=false;
    int family=0,flags=0,closed=0,sends=0;
    Packet submitted{};
    sockaddr_storage remote{};
    socklen_t length{};
    enum class Next { Empty, Reply, Unreachable, ShortQuote, WrongSource, Truncated };
    Next next=Next::Empty;
};
SimulatedKernel kernel;
using Next=SimulatedKernel::Next;
// Token outside the fixture's descriptor table, never used by a real syscall.
constexpr int descriptor=99999;
// Nonzero simulated identifier returned by getsockname, in host order.
constexpr quint16 identifier=91;
extern "C" uid_t __wrap_geteuid() {return kernel.root?0:1000;}
extern "C" int __wrap_socket(int domain,int flags,int protocol) {
    assert(!kernel.opened && (domain==AF_INET || domain==AF_INET6));
    assert(flags==(SOCK_DGRAM|SOCK_NONBLOCK|SOCK_CLOEXEC));
    assert(protocol==(domain==AF_INET?int(IPPROTO_ICMP):int(IPPROTO_ICMPV6)));
    kernel.family=domain;
    kernel.opened=true;
    return descriptor;
}
extern "C" int __wrap_setsockopt(int fd,int level,int key,const void *arg,socklen_t size) {
    assert(fd==descriptor && size==sizeof(int) && *static_cast<const int *>(arg)==1);
    if (kernel.deny) { errno=EACCES; return -1; }
    if (level==SOL_SOCKET) assert(key==SO_TIMESTAMPNS);
    else if (kernel.family==AF_INET) assert(level==IPPROTO_IP && key==IP_RECVERR);
    else assert(level==IPPROTO_IPV6 && key==IPV6_RECVERR);
    return 0;
}
extern "C" int __wrap_bind(int fd,const sockaddr *addr,socklen_t size) {
    assert(fd==descriptor && addr->sa_family==kernel.family);
    assert(size==(kernel.family==AF_INET?sizeof(sockaddr_in):sizeof(sockaddr_in6)));
    return 0;
}
extern "C" int __wrap_connect(int fd,const sockaddr *addr,socklen_t size) {
    assert(fd==descriptor && addr->sa_family==kernel.family && size<=sizeof(kernel.remote));
    kernel.length=size;
    std::memcpy(&kernel.remote,addr,size);
    return 0;
}
extern "C" int __wrap_getsockname(int fd,sockaddr *addr,socklen_t *size) {
    assert(fd==descriptor && *size==kernel.length);
    if (kernel.family==AF_INET) reinterpret_cast<sockaddr_in *>(addr)->sin_port=htons(identifier);
    else reinterpret_cast<sockaddr_in6 *>(addr)->sin6_port=htons(identifier);
    return 0;
}
extern "C" int __wrap_close(int fd) {
    assert(fd==descriptor && std::exchange(kernel.opened,false));
    ++kernel.closed;
    return 0;
}
extern "C" ssize_t __wrap_send(int fd,const void *bytes,size_t size,int flags) {
    assert(fd==descriptor && kernel.opened && size==sizeof(Packet));
    assert((flags&MSG_DONTWAIT) && (flags&MSG_NOSIGNAL));
    ++kernel.sends;
    std::memcpy(&kernel.submitted,bytes,size);
    assert(kernel.submitted.id==htons(identifier));
    assert(kernel.submitted.type==(kernel.family==AF_INET?ICMP_ECHO:ICMP6_ECHO_REQUEST));
    return ssize_t(size);
}
extern "C" ssize_t __wrap_recvmsg(int fd,msghdr *msg,int flags) {
    assert(fd==descriptor && kernel.opened && (flags&MSG_DONTWAIT));
    const auto next=kernel.next;
    const bool error=next==Next::Unreachable || next==Next::ShortQuote;
    if (next==Next::Empty || !!(flags&MSG_ERRQUEUE)!=error) {
        errno=EAGAIN;
        return -1;
    }
    kernel.next=Next::Empty;
    assert(msg->msg_iovlen==1 && msg->msg_iov[0].iov_len==sizeof(Packet));
    assert(msg->msg_namelen>=kernel.length);
    msg->msg_namelen=kernel.length;
    std::memcpy(msg->msg_name,&kernel.remote,kernel.length);
    if (next==Next::WrongSource) {
        if (kernel.family==AF_INET) reinterpret_cast<sockaddr_in *>(msg->msg_name)->sin_addr.s_addr=0;
        else reinterpret_cast<sockaddr_in6 *>(msg->msg_name)->sin6_scope_id=5;
    }
    if (next==Next::Truncated) msg->msg_flags|=MSG_CTRUNC;
    const bool ipv6=kernel.family==AF_INET6;
    auto packet=kernel.submitted;
    if (!error) packet.type=ipv6?ICMP6_ECHO_REPLY:ICMP_ECHOREPLY;
    std::memcpy(msg->msg_iov[0].iov_base,&packet,sizeof(packet));
    auto *header=CMSG_FIRSTHDR(msg);
    assert(header);
    header->cmsg_level=SOL_SOCKET;
    header->cmsg_type=SCM_TIMESTAMPNS;
    header->cmsg_len=CMSG_LEN(sizeof(timespec));
    const timespec stamp{2,500000000};
    std::memcpy(CMSG_DATA(header),&stamp,sizeof(stamp));
    if (error) {
        header=CMSG_NXTHDR(msg,header);
        assert(header);
        header->cmsg_level=ipv6?IPPROTO_IPV6:IPPROTO_IP;
        header->cmsg_type=ipv6?IPV6_RECVERR:IP_RECVERR;
        header->cmsg_len=CMSG_LEN(sizeof(sock_extended_err));
        sock_extended_err detail{};
        detail.ee_origin=ipv6?SO_EE_ORIGIN_ICMP6:SO_EE_ORIGIN_ICMP;
        detail.ee_type=ipv6?ICMP6_DST_UNREACH:ICMP_DEST_UNREACH;
        std::memcpy(CMSG_DATA(header),&detail,sizeof(detail));
    }
    msg->msg_controllen=CMSG_SPACE(sizeof(stamp))+(error?CMSG_SPACE(sizeof(sock_extended_err)):0);
    return next==Next::ShortQuote?sizeof(icmphdr):sizeof(Packet);
}
void verifyTransport() {
    auto io=linuxEchoTransport();
    const auto role=Target::reference;
    quint16 id{};
    kernel.root=true;
    assert(io->open(role,QHostAddress(gateway),id)==EPERM && !kernel.opened);
    kernel.root=false;
    kernel.deny=true;
    assert(io->open(role,QHostAddress(gateway),id)==EACCES && !kernel.opened && kernel.closed==1);
    kernel.deny=false;
    for (const auto &address:{gateway,reference}) {
        assert(io->open(role,QHostAddress(address),id)==0 && id==htons(identifier));
        Packet request{};
        request.id=id;
        request.type=address==gateway?ICMP_ECHO:ICMP6_ECHO_REQUEST;
        request.tag=7;
        const auto submitted=io->send(role,request);
        assert(!submitted.error && submitted.finishedUs>=submitted.started.monoUs);
        assert(io->receive(role,false).kind==Kind::Empty);
        kernel.next=Next::Reply;
        const auto receipt=io->receive(role,false);
        assert(receipt.kind==Kind::Reply && receipt.packet.tag==7 && receipt.wallUs==2500000);
        kernel.next=Next::Unreachable;
        assert(io->receive(role,true).kind==Kind::Unreachable);
        kernel.next=Next::ShortQuote;
        assert(io->receive(role,true).kind==Kind::Ignore);
        kernel.next=Next::WrongSource;
        assert(io->receive(role,false).kind==Kind::Ignore);
        kernel.next=Next::Truncated;
        assert(io->receive(role,false).kind==Kind::Ignore);
        io->close(role);
    }
    assert(!kernel.opened && kernel.closed==3 && kernel.sends==2);
}
}
#endif

int main() {
#ifdef KTC_ECHO_WRAP
    syscall_test::verifyTransport();
#endif
    admission();
    handshake();
    timeoutAndErrors();
    stopAcrossDeadline();
    scheduling();
}
