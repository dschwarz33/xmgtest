#include "net_feed.hpp"
#include "net_data.hpp"
#include "net_gate.hpp"
#include "net_passive.hpp"
#include "net_echo.hpp"
#include "net_echo_io.h"
#include "sampleclock.hpp"
#include "telemetry.hpp"
#include <condition_variable>
#include <deque>
#include <mutex>
#include <pthread.h>
#include <thread>
#include <utility>

namespace ktc::netdiag {
namespace {
using detail::Gate;
using Phase=Gate::Phase;
qint64 bootUs() {return sample_clock::readUs(CLOCK_BOOTTIME);}
struct Publication {
    QJsonObject network;
    Preview preview;
    qint64 published=0,bootOffset=0;
};
bool resumed(qint64 previous,qint64 current) {
    return current-previous>limits::us(limits::suspendGap);
}
}

struct Feed::State {
    std::mutex mutex;
    std::condition_variable wake;
    Gate gate;
    std::deque<Publication> queue;
    bool overflow=false;
    // Also guarded by mutex. Never consume the recorder's publication queue.
    GatewayBatch gatewayBatch;
    LocalLink link;
    qint64 linkBootUs=-1;
    qint64 lastReplyUs=-1;
    // Cursor belongs solely to the sampling thread. The worker never reads it.
    Publication cursor;
    std::jthread worker;

    State():worker([this]{run();}) {}
    void shutdown() {
        {
            std::lock_guard lock(mutex);
            gate.close();
        }
        wake.notify_one();
    }

    void run() {
        // Label the observer for independent per-thread CPU and I/O accounting.
        (void)pthread_setname_np(pthread_self(),"ktc-netdiag");
        Passive passive;
        Echo echo;
        Observation latest;
        QString reference,route;
        quint64 epoch=0,series=0,testEpoch=0;
        qint64 pollAt=0,publishAt=0,offset=bootUs()-monotonicUs();
        qint64 delay=0;
        bool reset=false;
        for (;;) {
            auto now=monotonicUs();
            std::optional<Gate::Order> order;
            bool stop=false,rejected=false;
            quint64 id=0;
            {
                std::lock_guard lock(mutex);
                if (gate.phase()==Phase::Closed) break;
                order=gate.pending();
                stop=gate.phase()==Phase::Stopping;
                id=gate.command();
            }
            const auto delta=bootUs()-now;
            reset=reset || resumed(offset,delta);
            offset=delta;
            const bool poll=reset || order || now>=pollAt;
            if (poll) {
                delay=pollAt>0 ? std::max<qint64>(0,now-pollAt) : 0;
                auto next=passive.poll(now,reset,order?order->reference:reference);
                const auto end=monotonicUs(),boot=bootUs();
                // A read spanning sleep or exceeding its budget cannot authorize a send.
                if (resumed(offset,boot-end) || end-now>limits::us(limits::lifetime)) {
                    echo.stop(end);
                    reference.clear();
                    route.clear();
                    reset=true;
                    offset=boot-end;
                    std::lock_guard lock(mutex);
                    gate.observe({},-1);
                    link={};
                    if (order) gate.authorize(*order,false,boot);
                    gate.finish(id);
                    continue;
                }
                const bool changed=reset || !epoch || latest.identity!=next.identity ||
                    latest.gateway!=next.gateway || (!reference.isEmpty() && route!=next.referenceRoute);
                if (changed) {
                    ++epoch;
                    stop=stop || echo.active();
                }
                latest=std::move(next);
                pollAt=now+limits::us(limits::pollPeriod);
                reset=false;
                const bool usable=latest.data["state"]=="valid" && !latest.identity.isEmpty();
                bool start=false;
                {
                    std::lock_guard lock(mutex);
                    linkBootUs=boot-(end-now);
                    link={};
                    if (usable) {
                        const auto type=latest.data["type"].toString();
                        link.wifi=type=="wifi";
                        if (link.wifi) link.connection=latest.wifiConnection;
                        else if (type=="ethernet") link.connection="lan/"+QString::number(epoch);
                        link.epoch=epoch;
                        link.gateway=!latest.gateway.isEmpty();
                        link.lastScanMs=latest.lastScanMs;
                        link.passive=latest.data;
                    }
                    gate.observe(usable?Preview{latest.gateway,epoch}:Preview{},linkBootUs,link.connection);
                    if (!gate.connectionMatches()) stop=true;
                    if (order) start=gate.authorize(*order,usable &&
                        (order->reference.isEmpty() || !latest.referenceRoute.isEmpty()),boot);
                }
                rejected=order && !start;
                if (start) {
                    reference=order->reference;
                    route=latest.referenceRoute;
                    testEpoch=epoch;
                    echo.start(order->gateway,reference,++series);
                }
            }
            // The grant orders a tick against cancellation. No lock covers kernel I/O.
            bool grant=false;
            {
                std::lock_guard lock(mutex);
                if (gate.phase()==Phase::Closed) break;
                grant=gate.phase()==Phase::Running && gate.command()==id && !stop;
            }
            now=monotonicUs();
            if (resumed(offset,bootUs()-now)) {reset=true;continue;}
            if (grant) echo.tick(now);
            else if (stop || echo.active()) echo.stop(now);
            if (!echo.active()) {
                reference.clear();
                route.clear();
            }
            const bool terminal=!echo.active() && (grant || stop);
            if (poll || stop || terminal || now>=publishAt) {
                const auto at=monotonicUs();
                auto row=latest.data;
                row["segment"]=qint64(epoch);
                row["max_age_ms"]=sample_clock::millis(limits::us(limits::lifetime));
                row["poll_delay_us"]=delay;
                // Old observations may remain in the chart on their original axis.
                // Never present a pre-sleep or previous-route RTT as a current result.
                auto summary=echo.snapshot(at);
                if (testEpoch!=epoch) {
                    const int aborted=summary["gateway"].toObject()["cancelled"].toInt()+
                                      summary["reference"].toObject()["cancelled"].toInt();
                    if (testEpoch && aborted) row["cancelled_previous"]=aborted;
                    testEpoch=0;
                    summary.remove("gateway");
                    summary.remove("reference");
                    summary["worker_delay_us"]=0;
                }
                row["test"]=summary;
                auto events=poll?row.value("events").toArray():QJsonArray{};
                if (rejected && !stop) events.append("rejected");
                if (stop) events.append("stopped");
                row["events"]=events;
                publishAt=at+limits::us(limits::publishPeriod);
                std::lock_guard lock(mutex);
                if (terminal) gate.finish(id);
                if (gate.phase()==Phase::Closed) break;
                // Publish passive events even when cancellation raced the poll.
                // Preserve the observed order ID so an old tick cannot confirm a new one.
                if (gate.command()!=id && rejected && !stop) {
                    events.removeLast();
                    row["events"]=events;
                }
                if (gate.ownsGateway(id) && gate.phase()==Phase::Running) {
                    const auto lane=summary.value("gateway").toObject();
                    gatewayBatch.window={sample_clock::millis(at+offset),lane["on_time"].toInt(-1),
                                         lane["decided"].toInt(-1),lane["median_ms"].toDouble(-1),
                                         lane["mean_abs_step_ms"].toDouble(-1)};
                    const auto reply=lane.value("last_us").toInteger(-1);
                    const auto latency=lane.value("last_ms").toDouble(-1);
                    if (reply>lastReplyUs && reply<=at && latency>=0) {
                        lastReplyUs=reply;
                        if (std::size_t(gatewayBatch.replies.size())>=limits::queueSize) {
                            gatewayBatch.dropped=true;
                            gatewayBatch.replies.removeFirst();
                        }
                        gatewayBatch.replies.append({sample_clock::millis(reply+offset),latency});
                    }
                }
                row["command"]=qint64(id);
                row["phase"]=gate.name();
                if (queue.size()==limits::queueSize) {queue.pop_front();overflow=true;}
                queue.push_back({std::move(row),Preview{latest.gateway,epoch},at,offset});
            }
            const auto until=std::max<qint64>(0,pollAt-monotonicUs());
            const auto wait=echo.active()?std::min<qint64>(until,limits::us(echo::workerPeriod)):until;
            std::unique_lock lock(mutex);
            wake.wait_for(lock,std::chrono::microseconds(wait),[&] {
                return gate.command()!=id || gate.phase()==Phase::Closed;
            });
        }
        echo.stop(monotonicUs());
    }
};

Feed::Feed():d(std::make_unique<State>()) {}
Feed::~Feed() { shutdown(); }
void Feed::shutdown() { d->shutdown(); }
quint64 Feed::start(quint64 epoch,const QString &gateway,const QString &reference) {
    std::lock_guard lock(d->mutex);
    const auto id=d->gate.start(epoch,gateway,reference,bootUs());
    if (id) d->wake.notify_one();
    return id;
}
quint64 Feed::stop() {
    std::lock_guard lock(d->mutex);
    const auto id=d->gate.stop();
    if (id) d->wake.notify_one();
    return id;
}

LocalLink Feed::localLink() const {
    std::lock_guard lock(d->mutex);
    const auto now=bootUs();
    if (d->gate.phase()==Phase::Closed || d->linkBootUs<0 || now<d->linkBootUs ||
        now-d->linkBootUs>limits::us(limits::lifetime)) return {};
    return d->link;
}
quint64 Feed::startGateway(const QString &connection,quint64 expectedEpoch) {
    std::lock_guard lock(d->mutex);
    if (expectedEpoch && expectedEpoch!=d->link.epoch) return 0;
    const auto id=d->gate.reserveGateway(connection,bootUs());
    if (id) {
        d->gatewayBatch={};
        d->lastReplyUs=-1;
        d->wake.notify_one();
    }
    return id;
}
GatewayBatch Feed::takeGateway(quint64 id) {
    std::lock_guard lock(d->mutex);
    if (!d->gate.ownsGateway(id)) return {};
    // Replies are consumed once. The last aggregate survives intervening UI
    // refreshes, but cannot outlive the ticket or its own timestamp.
    GatewayBatch out;
    out.replies.swap(d->gatewayBatch.replies);
    out.dropped=std::exchange(d->gatewayBatch.dropped,false);
    out.window=d->gatewayBatch.window;
    out.owned=true;
    out.running=d->gate.phase()==Phase::Running;
    return out;
}
void Feed::stopGateway(quint64 id) {
    std::lock_guard lock(d->mutex);
    if (d->gate.ownsGateway(id) && d->gate.stop()) d->wake.notify_one();
}

Preview Feed::append(QJsonObject &sample) {
    const auto stamp=sample.value("mono_us").toInteger(-1);
    std::deque<Publication> ready;
    bool lost=false;
    {
        std::lock_guard lock(d->mutex);
        while (!d->queue.empty() && d->queue.front().published<=stamp) {
            ready.push_back(std::move(d->queue.front()));
            d->queue.pop_front();
        }
        if (!ready.empty()) lost=std::exchange(d->overflow,false);
    }
    QJsonArray events;
    if (lost) events.append("overflow");
    const auto delta=bootUs()-monotonicUs();
    // A delayed GUI delivery may precede the newest network snapshot. Never
    // join it with a future result or a result from the previous boot segment.
    for (auto &entry:ready) {
        if (!resumed(entry.bootOffset,delta)) {
            for (const auto code:entry.network.value("events").toArray()) events.append(code);
            addEvents(sample,entry.network);
        }
        d->cursor=std::move(entry);
    }
    const auto &current=d->cursor;
    auto row=current.network;
    const auto when=row.value("mono_us").toInteger(-1);
    if (when<0 || when>stamp || resumed(current.bootOffset,delta)) {
        sample["network"]=QJsonObject{{"state","unavailable"},{"source","rtnetlink"}};
        return {};
    }
    if (stamp-when>limits::us(limits::lifetime)) row["state"]="stale";
    row["age_ms"]=sample_clock::millis(stamp-when);
    row["events"]=events;
    row["hint"]=assessment(sample,row);
    sample["network"]=row;
    return row["state"]=="valid"?current.preview:Preview{};
}
}
