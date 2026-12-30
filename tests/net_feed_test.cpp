#include "net_feed.hpp"
#include "net_gate.hpp"
#include "net_echo.hpp"
#include "net_passive.hpp"
#include "sampleclock.hpp"
#include <atomic>
#include <cassert>
#include <chrono>
#include <semaphore>
#include <thread>
#include <QCoreApplication>
#include <QJsonArray>

// The test executable supplies both adapters. No OS sockets are linked to the worker.
using namespace std::chrono_literals;
namespace {
std::binary_semaphore entered{0},resumePoll{0};
std::atomic_bool delay=false,connected=true,otherRoute=false;
std::atomic_int opens=0,closes=0,ticks=0;
const QString gateway="192.0.2.1",target="198.51.100.27";
// Give the real worker enough time to cross the one-second passive deadline.
constexpr auto deadline=5s;
template<class Check> void waitUntil(Check check) {
    const auto limit=std::chrono::steady_clock::now()+deadline;
    while (!check()) {
        assert(std::chrono::steady_clock::now()<limit);
        std::this_thread::sleep_for(1ms);
    }
}
}
namespace ktc::netdiag {
struct Passive::State {};
Passive::Passive()=default;
Passive::~Passive()=default;
Observation Passive::poll(qint64 now,bool,const QString &address) {
    const auto blocked=delay.exchange(false);
    if (blocked) {
        entered.release();
        assert(resumePoll.try_acquire_for(deadline));
    }
    Observation o;
    o.data={{"mono_us",now},{"source","rtnetlink"},{"state",connected?"valid":"offline"},
            {"events",connected?QJsonArray{}:QJsonArray{"disconnect"}}};
    if (blocked) o.data["events"]=QJsonArray{"reset"};
    if (connected) {
        o.gateway=gateway;
        o.identity="link";
        o.data["type"]="wifi";
        o.lastScanMs=42;
        o.data["rx_Bps"]=125000;
        o.data["strength_pct"]=73;
        o.wifiConnection="verified";
        if (!address.isEmpty()) o.referenceRoute=otherRoute?"second":"first";
    }
    return o;
}
struct Echo::State {bool running=false;};
Echo::Echo():d(std::make_unique<State>()) {}
Echo::~Echo() {assert(!active());}
bool Echo::active() const {return d->running;}
void Echo::start(const QString &g,const QString &r,quint64 id) {
    assert(g==gateway && (r==target || r.isEmpty()) && id && !active());
    d->running=true;
    ++opens;
}
void Echo::tick(qint64) {assert(active());++ticks;}
void Echo::stop(qint64) {if (std::exchange(d->running,false)) ++closes;}
QJsonObject Echo::snapshot(qint64 time) const {
    return {{"active",active()},{"mono_us",time},{"gateway",QJsonObject{{"last_ms",2},{"last_us",time},{"on_time",3},{"decided",4},
                                                                   {"median_ms",2.5},{"mean_abs_step_ms",1.25}}}};
}
}

int main(int argc,char **argv) {
    using namespace ktc::netdiag;
    QCoreApplication app(argc,argv);
    detail::Gate gate;
    gate.observe({gateway,1},0);
    assert(!gate.start(1,gateway,target,limits::us(limits::lifetime)+1));
    assert(!gate.start(1,gateway,gateway,0));
    assert(!gate.start(1,gateway,"not-a-numeric-host",0));
    assert(gate.start(1,gateway,target,0));
    const auto old=gate.pending().value();
    auto stop=gate.stop();
    assert(stop && !gate.stop());
    gate.finish(stop);
    assert(gate.start(1,gateway,target,0));
    assert(!gate.authorize(old,true,0));
    gate.finish(stop);
    assert(gate.pending());
    gate.observe({gateway,2},0);
    assert(!gate.authorize(*gate.pending(),true,0));
    gate.close();
    assert(!gate.start(2,gateway,target,0));

    // A check at dispatch must still match the reserved NM connection.
    detail::Gate local;
    local.observe({gateway,1},10,"a");
    assert(!local.reserveGateway("b",10) && !local.reserveGateway({},10));
    auto ticket=local.reserveGateway("a",10);
    assert(ticket && local.ownsGateway(ticket));
    const auto request=local.pending().value();
    local.observe({gateway,1},11,"b");
    assert(!local.authorize(request,true,11) && !local.ownsGateway(ticket));

    Feed feed;
    QJsonObject row;
    auto read=[&] {
        row={{"mono_us",ktc::sample_clock::readUs(CLOCK_MONOTONIC)},{"events",QJsonArray{}}};
        return feed.append(row);
    };
    waitUntil([&]{return read().epoch>0;});
    assert(!opens && !ticks && !feed.stop());
    // Block the route check to deterministically order withdrawal before dispatch.
    delay=true;
    const auto first=feed.start(1,gateway,target);
    assert(first && !feed.start(1,gateway,target));
    assert(entered.try_acquire_for(deadline));
    assert(feed.stop()>first && !feed.stop());
    resumePoll.release();
    bool resetSeen=false;
    waitUntil([&]{
        read();
        const auto n=row["network"].toObject();
        resetSeen=resetSeen || n["events"].toArray().contains("reset");
        return n["command"].toInteger()>qint64(first);
    });
    assert(resetSeen);
    assert(!opens && !ticks);
    assert(feed.start(1,gateway,target));
    waitUntil([&]{return ticks>0;});
    otherRoute=true;
    waitUntil([&]{return read().epoch==2;});
    assert(!row["network"].toObject()["test"].toObject().contains("gateway"));
    assert(opens==1 && closes==1 && !feed.stop());
    assert(!feed.start(1,gateway,target));
    assert(feed.start(2,gateway,target));
    waitUntil([&]{return opens==2;});
    connected=false;
    waitUntil([&]{read();return row["network"].toObject()["state"]=="offline";});
    assert(closes==2);
    assert(!feed.start(2,gateway,target));
    feed.shutdown();
    assert(!feed.stop());

    connected=true;
    Feed last;
    waitUntil([&]{
        row={{"mono_us",ktc::sample_clock::readUs(CLOCK_MONOTONIC)}};
        return last.append(row).epoch>0;
    });
    delay=true;
    assert(last.start(1,gateway,target));
    assert(entered.try_acquire_for(deadline));
    last.shutdown();
    resumePoll.release();
    assert(opens==2);
    Feed extra;
    quint64 claim=0;
    waitUntil([&]{return extra.localLink().epoch!=0;});
    const auto link=extra.localLink();
    assert(link.passive["rx_Bps"]==125000 && link.passive["strength_pct"]==73);
    assert(!extra.startGateway("verified",link.epoch+1));
    claim=extra.startGateway("verified",link.epoch);
    assert(claim);
    assert(link.wifi && link.gateway && link.epoch && link.connection=="verified" && link.lastScanMs==42);
    assert(!extra.startGateway("verified") && !extra.startGateway("unrelated"));
    waitUntil([&]{
        const auto batch=extra.takeGateway(claim);
        return batch.owned && batch.running && !batch.replies.isEmpty() &&
               batch.replies.first().latencyMs==2 && batch.replies.first().bootMs>=0;
    });
    const auto repeated=extra.takeGateway(claim);
    assert(repeated.window.sampledMs>=0 && repeated.window.onTime==3 && repeated.window.decided==4 &&
           repeated.window.medianMs==2.5 && repeated.window.stepMs==1.25);
    assert(extra.stop()>claim);
    assert(extra.takeGateway(claim).window.sampledMs<0);
    waitUntil([&]{return extra.start(1,gateway,target)!=0;});
    extra.stopGateway(claim);
    assert(!extra.takeGateway(claim).owned && extra.stop());
    extra.shutdown();
}
