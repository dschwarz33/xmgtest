#include "boardprobe.hpp"
#include "telemetry.hpp"
#include <QCoreApplication>
#include <atomic>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <future>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

using namespace std::chrono_literals;
using namespace ktc;
namespace {
std::atomic<int> delayedChecks=0;
}

// Simulate a worker that remains in kernel I/O for several nonblocking exit
// checks. The real child stays waitable until the normal wait4 call below.
extern "C" pid_t waitpid(pid_t pid,int *status,int options) {
    auto remaining=delayedChecks.load();
    while (pid>0 && remaining>0) {
        assert(options&WNOHANG);
        if (delayedChecks.compare_exchange_weak(remaining,remaining-1)) return 0;
    }
    return ::wait4(pid,status,options,nullptr);
}
namespace {
constexpr auto fan="ktc_xmg fan1";
constexpr auto key="fans.ktc_xmg fan1";
QJsonObject simulated(detail::Query q) {
    static int rpmCalls=0;
    const auto at=monotonicUs();
    if (q.group==detail::ReadGroup::Gpu) std::this_thread::sleep_for(10s);
    if (q.group==detail::ReadGroup::Peripheral) return {{"extra",true}};
    QJsonObject result;
    if (q.rpm) {
        ++rpmCalls;
        assert(!q.prefetchedFans);
        if (qEnvironmentVariableIsSet("KTC_TEST_EMPTY_RPM")) return {{"fans",QJsonObject{}}};
        result["fans"]=QJsonObject{{fan,3200}};
        result["_times"]=QJsonObject{{key,q.rescan?at-600*usPerMs:at}};
    }
    if (q.check) {
        std::this_thread::sleep_for(30ms);
        result["status"]=QJsonObject{{"mode","mainboard"},{"probed",true},{"mono_us",at},{"error",0}};
    }
    if (q.capabilities) {
        result["capabilities"]=QJsonObject{{"ok",true},{"rpmCalls",rpmCalls},
                                           {"attempted",q.prefetchedFans.has_value()},
                                           {"fans",q.prefetchedFans.value_or(QJsonObject{})},
                                           {"rescan",q.rescan}};
    }
    return result;
}
void staleReply() {
    detail::BoardProbe probe;
    probe.prime();
    const auto stamp=probe.status()["mono_us"].toInteger();
    assert(stamp>0 && monotonicUs()-stamp>=30*usPerMs);
    probe.prefetch(0,true,true);
    QJsonObject row;
    assert(probe.collect(&row,400)["ok"]==true && row["fans"].toObject()[fan]==3200);
    assert(row["_times"].toObject()[key].toInteger()>stamp);
    probe.prefetch(0,true,false,false,true);
    probe.collect(&row,400);
    assert(!row["fans"].toObject().contains(fan));
    assert(row["_states"].toObject()[key]=="stale");
    probe.prefetch(0,true,true);
    const QJsonObject recovery{{"mode","recovery"},{"error",-5},{"probed",true},{"mono_us",monotonicUs()}};
    probe.invalidate(recovery);
    std::this_thread::sleep_for(60ms);
    assert(probe.collect(&row).isEmpty() && row["fans"].toObject().isEmpty());
    assert(probe.status()==recovery);
}
void twoStageReply() {
    // Both messages use the same sequence, the second owns the CHECK.
    detail::ReadChannel ch;
    assert(ch.request({detail::ReadGroup::Board,true,true}));
    const auto first=ch.receive(400);
    assert(first["fans"].toObject()[fan]==3200 && !first.contains("status"));
    assert(ch.busy() && !ch.request({detail::ReadGroup::Board,true}));
    const auto last=ch.receive(400);
    assert(!ch.busy() && last["status"].toObject()["mode"]=="mainboard");
    assert(!last.contains("fans"));
}
void prefetchedFans() {
    qputenv("KTC_TEST_EMPTY_RPM","1");
    detail::ReadChannel channel;
    assert(channel.request({detail::ReadGroup::Board,true,false,true}));
    const auto early=channel.receive(400);
    assert(early["fans"].isObject() && early["fans"].toObject().isEmpty());
    const auto caps=channel.receive(400)["capabilities"].toObject();
    assert(caps["attempted"]==true && caps["fans"].toObject().isEmpty());
    assert(channel.request({detail::ReadGroup::Board,false,false,true}));
    assert(channel.receive(400)["capabilities"].toObject()["attempted"]==false);
    qunsetenv("KTC_TEST_EMPTY_RPM");
}
void takeover() {
    detail::BoardProbe probe;
    probe.prefetch(0,true,true);
    // Delay cancellation past prefetch and into the same tick's read budget.
    delayedChecks=5;
    probe.invalidate();
    const auto handoff=monotonicUs();
    probe.prefetch(0,true,true,true);
    assert(delayedChecks>0);
    QJsonObject row;
    const auto caps=probe.collect(&row,Telemetry::leadMs);
    assert(delayedChecks==0 && probe.status().isEmpty());
    assert(row["fans"].toObject()[fan]==3200);
    assert(row["_times"].toObject()[key].toInteger()>=handoff);
    assert(caps["rpmCalls"]==1 && caps["attempted"]==true);
    assert(caps["fans"].toObject()==row["fans"].toObject());
    assert(probe.collect(&row).isEmpty() && row["fans"].toObject().isEmpty());
    probe.prefetch(0,true,true,true,true);
    const auto next=probe.collect(&row,Telemetry::leadMs);
    assert(next["rpmCalls"]==2 && next["rescan"]==true);
    assert(row["fans"].toObject().isEmpty() && row["_states"].toObject()[key]=="stale");
}
void takeoverTimeout(bool invalidate) {
    detail::BoardProbe probe;
    probe.prefetch(0,true,true);
    delayedChecks=1000;
    probe.invalidate();
    probe.prefetch(0,true,true,true);
    if (invalidate) probe.invalidate();
    QJsonObject row;
    const auto start=std::chrono::steady_clock::now();
    assert(probe.collect(&row,15).isEmpty() && row["fans"].toObject().isEmpty());
    assert(std::chrono::steady_clock::now()-start<500ms && delayedChecks>0);
    delayedChecks=0;
    // A cancelled or expired request cannot be started by a later poll.
    probe.poll();
    assert(probe.collect(&row,Telemetry::leadMs).isEmpty() && row["fans"].toObject().isEmpty());
}
void sparseInterval() {
    // A completed second reply must not time out solely because the next
    // sample is farther away than the channel deadline.
    Telemetry t;
    t.prefetchBoard(0);
    const auto timeout=std::chrono::steady_clock::now()+1s;
    while (t.boardStatus().isEmpty() && std::chrono::steady_clock::now()<timeout) {
        std::this_thread::sleep_for(10ms);
        t.pollPending();
    }
    assert(t.boardStatus()["mode"]=="mainboard");
    QJsonObject first;
    t.readBoard(first);
    assert(first["fans"].toObject()[fan]==3200);
    std::this_thread::sleep_for(std::chrono::milliseconds(curve::maxAgeMs)+100ms);
    t.prefetchBoard(0);
    QJsonObject second;
    t.readBoard(second,400);
    assert(second["fans"].toObject()[fan]==3200);
    assert(second.value("_times")[key].toInteger()>first.value("_times")[key].toInteger());
}
void blockedChannel() {
    const auto start=std::chrono::steady_clock::now();
    {
        detail::ReadChannel stalled,other;
        assert(stalled.request({detail::ReadGroup::Gpu}));
        assert(!stalled.request({detail::ReadGroup::Gpu}));
        assert(stalled.receive(15).isEmpty());
        assert(stalled.busy());
        assert(other.request({detail::ReadGroup::Peripheral}));
        assert(other.receive(350)["extra"]==true);
    }
    assert(std::chrono::steady_clock::now()-start<1s);
}
void observationCadence() {
    // Inject lead times instead of sleeping through full sampling periods.
    Telemetry t;
    t.primeBoard();
    const auto at=[&]{return t.boardStatus()["mono_us"].toInteger();};
    const auto poll=[&](int seconds) {
        QJsonObject row;
        t.prefetchBoard(seconds*usPerSecond);
        t.readBoard(row,400);
        assert(row["fans"].toObject()[fan]==3200);
        return at();
    };
    const auto first=at();
    assert(first>0 && poll(3)==first);
    const auto refreshed=poll(5);
    assert(refreshed>first);
    t.loginProbe(true);
    const auto login=poll(1);
    assert(login>refreshed);
    t.loginProbe(false);
    assert(poll(3)==login);
    const auto failed=monotonicUs();
    t.handoff({{"mode","recovery"},{"probed",true},{"error",-EIO},{"mono_us",failed}});
    assert(poll(2)>failed && t.boardStatus()["mode"]=="mainboard");
}
void samplingOrder() {
    // Make CHECK due without waiting for the periodic timer. Completing a
    // sample must not start a worker in front of the runner's own GET.
    Telemetry sampler;
    const auto old=monotonicUs()-2*usPerSecond;
    sampler.handoff({{"mode","mainboard"},{"probed",true},{"error",0},{"mono_us",old}});
    QJsonObject row,reply;
    sampler.complete(row,monotonicUs());
    assert(row.value("quality")["fan_mode"]["mono_us"]==old);
    sampler.readBoard(reply,400);
    assert(sampler.boardStatus()["mono_us"]==old);

    Telemetry scheduled;
    scheduled.handoff({{"mode","mainboard"},{"probed",true},{"error",0},{"mono_us",old}});
    QJsonObject second;
    scheduled.complete(second,monotonicUs());
    const auto guardFinished=monotonicUs();
    scheduled.prefetchStatus();
    scheduled.readBoard(reply,400);
    assert(scheduled.boardStatus()["mono_us"].toInteger()>=guardFinished);
}

void failedStart() {
    Telemetry t;
    t.prefetchBoard(0,true);
    QJsonObject s;
    t.readBoard(s,400);
    assert(t.boardStatus()["mode"]=="mainboard");
    const auto before=monotonicUs();
    t.handoff({{"mode","recovery"},{"error",-5},{"probed",true},{"mono_us",before}});
    t.complete(s,before,curve::Duty{100,100},{},before);
    assert(s["fan_mode"]=="recovery" && s["fan_errno"]==-5);
    assert(s["fan_readback1_pct"].isNull() && s["fan_request1_pct"]==100);
    assert(s.value("quality")["fan_request1_pct"]["mono_us"]==before);
    QJsonObject next;
    t.complete(next,monotonicUs());
    assert(next["fan_mode"]=="recovery" && next["fan_errno"]==-5);
    const auto old=before-2*usPerSecond;
    QJsonObject confirmed;
    t.complete(confirmed,old,curve::Duty{80,80},curve::Duty{80,80},old,old);
    assert(confirmed.value("quality")["fan_readback1_pct"]["state"]=="stale");
    assert(confirmed.value("quality")["fan_request1_pct"]["state"]=="stale");
    t.handoff({{"mode","mainboard"},{"probed",false}});
    QJsonObject after;
    t.complete(after,monotonicUs());
    assert(after["fan_mode"]=="unavailable");
}
}
int main(int argc,char **argv) {
    if (argc==2 && QByteArrayView(argv[1])==detail::sensorWorkerArg)
        return detail::serveReadings(simulated);
    QCoreApplication app(argc,argv);
    int sockets[2];
    if (::socketpair(AF_UNIX,SOCK_SEQPACKET,0,sockets)) return 77;
    ucred peer{};
    socklen_t len=sizeof(peer);
    if (::getsockopt(sockets[0],SOL_SOCKET,SO_PEERCRED,&peer,&len)<0 && errno==EPERM) return 77;
    ::close(sockets[0]);
    ::close(sockets[1]);
    auto second=std::async(std::launch::async,staleReply);
    staleReply();
    second.get();
    twoStageReply();
    prefetchedFans();
    takeover();
    takeoverTimeout(false);
    takeoverTimeout(true);
    sparseInterval();
    blockedChannel();
    samplingOrder();
    observationCadence();
    failedStart();
}
