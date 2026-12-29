#include "net_echo.hpp"
#include "net_echo_io.h"
#include "net_address.h"
#include "sampleclock.hpp"
#include <QRandomGenerator>
#include <QtEndian>
#include <algorithm>
#include <cerrno>
#include <limits>
#include <vector>

namespace ktc::netdiag {
namespace {
using namespace echo;
using namespace std::chrono;

struct Probe {
    Attempt attempt;
    qint64 wallUs=-1;
    qint64 decidedUs=-1;
    [[nodiscard]] bool waiting() const {
        return attempt.outcome==Outcome::echo && !attempt.firstReply;
    }
    void finish(Outcome outcome,qint64 when) {
        attempt.outcome=outcome;
        decidedUs=when;
    }
};

struct Lane {
    bool selected=false,open=false,ipv6=false;
    quint16 id{};
    quint64 tag{},sequence{};
    qint64 lastSendUs=-1;
    int error{};
    std::vector<Probe> probes;

    [[nodiscard]] quint8 type(bool response) const {
        if (ipv6) return response?ICMP6_ECHO_REPLY:ICMP6_ECHO_REQUEST;
        return response?ICMP_ECHOREPLY:ICMP_ECHO;
    }
    // Keep timed-out requests in the window for the first late echo.
    void prune(qint64 nowUs) {
        std::erase_if(probes,[nowUs](const Probe &p){return nowUs-p.attempt.at>=horizon.count();});
    }
    void cancelPending(qint64 boundaryUs,qint64 when,Outcome reason) {
        for (auto &p:probes)
            if (p.waiting() && boundaryUs-p.attempt.at<deadline.count()) p.finish(reason,when);
    }
    void accept(const Receipt &r) {
        const auto &packet=r.packet;
        const quint64 serial=qFromBigEndian(packet.sequence);
        if (packet.tag!=tag || packet.id!=id || packet.code ||
            packet.type!=type(r.kind==Kind::Reply) ||
            qFromBigEndian(packet.wireSequence)!=quint16(serial)) return;
        const auto match=std::find_if(probes.rbegin(),probes.rend(),[serial](const Probe &p){
            return p.attempt.sequence==serial;
        });
        if (match==probes.rend() || !match->waiting()) return;
        auto &p=*match;
        const auto received=r.processed.monoUs;
        if (received<p.attempt.at) return;
        if (r.kind==Kind::Unreachable) {
            p.finish(Outcome::unreachable,received);
            return;
        }
        // SO_TIMESTAMPNS is realtime. Use monotonic send time as the
        // anchor and reject missing timestamps or inconsistent clock pairs.
        if (r.processed.wallUs<p.wallUs || r.wallUs<p.wallUs ||
            r.wallUs>r.processed.wallUs ||
            std::abs((r.processed.wallUs-p.wallUs)-(received-p.attempt.at))>offsetTolerance.count() ||
            r.wallUs-p.wallUs>received-p.attempt.at) {
            p.finish(Outcome::timingUncertain,received);
            return;
        }
        p.attempt.firstReply=p.attempt.at+(r.wallUs-p.wallUs);
        p.decidedUs=received;
    }
};

bool validTime(qint64 us) {
    // Keep relative deadline arithmetic representable for all inputs.
    return us>=0 && us<=std::numeric_limits<qint64>::max()-deadline.count();
}

QJsonValue optional(std::optional<double> n) {
    return n?QJsonValue(*n):QJsonValue(QJsonValue::Null);
}

void decision(QJsonObject &out,const Probe &probe,qint64 cursor) {
    const auto &a=probe.attempt;
    auto at=probe.decidedUs;
    QString status;
    switch (a.outcome) {
    case Outcome::localError:status="error";break;
    case Outcome::unreachable:status="unreachable";break;
    case Outcome::timingUncertain:status="uncertain";break;
    case Outcome::cancelled:status="cancelled";break;
    case Outcome::echo:
        if (a.firstReply && *a.firstReply<=cursor) {
            at=*a.firstReply;
            status=at-a.at<=a.wait?"reply":"late";
            if (status=="reply") {
                out["last_us"]=at;
                out["last_ms"]=duration<double,std::milli>(microseconds(at-a.at)).count();
                out["last_age_ms"]=sample_clock::millis(cursor-at);
            }
        } else if (cursor-a.at>=a.wait) {
            at=a.at+a.wait;
            status="timeout";
        } else return;
        break;
    }
    out["result"]=status;
    out["result_us"]=at;
    out["result_sent_us"]=qint64(a.at);
    out["result_sequence"]=qint64(a.sequence);
}

QJsonObject summary(const Lane &lane,Series series,qint64 cursor) {
    QJsonObject out{{"error",lane.error},{"source",lane.ipv6?"icmp6":"icmp4"},
                    {"state",lane.error?"error":lane.open?"valid":"idle"}};
    for (const auto *key:{"last_ms","last_age_ms","last_us","result","result_us","result_sent_us",
                          "result_sequence","sequence","sent_us","deadline_us"}) out[key]=QJsonValue::Null;
    std::array<Attempt,capacity> records{};
    std::size_t count=0;
    for (auto p:lane.probes) {
        auto &a=p.attempt;
        if (a.at>cursor || cursor-a.at>=horizon.count()) continue;
        if (p.decidedUs>cursor && a.wait) {
            a.outcome=Outcome::echo;
            a.firstReply.reset();
        }
        if (count==records.size()) return {};
        records[count++]=a;
        out["sequence"]=qint64(a.sequence);
        if (a.wait) {
            out["sent_us"]=qint64(a.at);
            out["deadline_us"]=qint64(a.at+a.wait);
        } else out["sent_us"]=out["deadline_us"]=QJsonValue::Null;
        decision(out,p,cursor);
    }
    const auto metrics=summarize({records.data(),count},{series,cursor,horizon.count(),adjacentGap.count()});
    if (!metrics) return {};
    const auto &m=*metrics;
    out["count"]=int(count);
    out["on_time"]=int(m.onTime);
    out["pending"]=int(m.pending);
    out["timeouts"]=int(m.timedOut);
    out["late"]=int(m.late);
    out["unreachable"]=int(m.unreachable);
    out["local_errors"]=int(m.localErrors);
    out["cancelled"]=int(m.cancelled);
    out["uncertain"]=int(m.uncertain);
    out["decided"]=int(m.decided());
    out["adjacent_pairs"]=int(m.adjacentPairs);
    out["timeout_pct"]=optional(m.timeoutPercent);
    out["unanswered"]=int(m.unanswered());
    out["echo_loss_pct"]=optional(m.echoLossPercent);
    out["median_ms"]=optional(m.medianMs);
    out["p95_ms"]=optional(m.p95Ms);
    out["max_ms"]=optional(m.maxMs);
    out["mean_abs_step_ms"]=optional(m.meanAbsStepMs);
    return out;
}
}

struct Echo::State {
    explicit State(std::unique_ptr<EchoTransport> io):transport(std::move(io)) {}
    std::unique_ptr<EchoTransport> transport;
    std::array<Lane,roles.size()> lanes;
    quint64 section{};
    qint64 lastTick=-1,delayAt=-1,delayUs=0,lastSend=-1,restartGuard=-1;

    void close(Target role) {
        auto &lane=lanes[index(role)];
        if (lane.open) transport->close(role);
        lane.open=false;
        lane.id=0;
        lane.tag=0;
    }
    void fail(Target role,int error,qint64 at) {
        auto &lane=lanes[index(role)];
        close(role);
        lane.error=error;
        if (!validTime(at)) return;
        lane.prune(at);
        // An unavailable socket is one local event, not a new timeout every second.
        lane.probes.push_back({{{section,role},++lane.sequence,at,0,Outcome::localError,{}},-1,at});
    }
    void drain(Target role,bool errors) {
        auto &lane=lanes[index(role)];
        for (int i=0;i<receiveBudget;++i) {
            const auto r=transport->receive(role,errors);
            if (r.kind==Kind::Empty) return;
            if (r.kind==Kind::Ignore) continue;
            if (r.kind==Kind::Error) {
                const auto when=r.processed.monoUs;
                // A failed receive cannot establish that a deadline expired.
                lane.cancelPending(lastTick,when,Outcome::localError);
                lane.error=r.error;
                close(role);
                return;
            }
            lane.accept(r);
        }
        // A saturated queue may contain a reply that has not yet been read.
        // A missing response in this case cannot be attributed to the path.
        const auto now=transport->nowUs();
        lane.cancelPending(lastTick,now,Outcome::timingUncertain);
    }
    void submit(Target role) {
        auto &lane=lanes[index(role)];
        const auto serial=lane.sequence+1;
        const Packet request{lane.type(false),0,0,lane.id,qToBigEndian(quint16(serial)),
                             lane.tag,qToBigEndian(serial)};
        const auto submission=transport->send(role,request);
        const auto at=submission.started.monoUs;
        if (submission.error || !validTime(at)) {
            fail(role,submission.error?submission.error:EIO,at);
            return;
        }
        lane.lastSendUs=std::max(at,submission.finishedUs);
        lastSend=std::max(lastSend,lane.lastSendUs);
        lane.sequence=serial;
        lane.probes.push_back({{{section,role},serial,at,deadline.count(),Outcome::echo,{}},
                               submission.started.wallUs});
        if (submission.finishedUs<at || submission.finishedUs-at>offsetTolerance.count() ||
            submission.started.wallUs<0)
            lane.probes.back().finish(Outcome::timingUncertain,lane.lastSendUs);
    }
};

Echo::Echo():Echo(linuxEchoTransport()) {}
Echo::Echo(std::unique_ptr<EchoTransport> transport):d(std::make_unique<State>(std::move(transport))) {}
Echo::~Echo() {
    for (const auto role:roles) d->close(role);
}
bool Echo::active() const {
    return std::any_of(d->lanes.begin(),d->lanes.end(),[](const Lane &lane){return lane.open;});
}
void Echo::start(const QString &gateway,const QString &reference,quint64 segment) {
    if (active() || !d->transport) return;
    d->section=segment;
    d->lanes={};
    d->lastTick=d->delayAt=-1;
    // Also limit rapid restarts, even when target roles have been swapped.
    d->restartGuard=d->lastSend;
    const bool invalid=(!gateway.isEmpty() && !validReference(gateway)) ||
                       (!reference.isEmpty() && !validReference(reference)) ||
                       (!gateway.isEmpty() && !reference.isEmpty() &&
                        QHostAddress(gateway)==QHostAddress(reference));
    for (const auto role:roles) {
        const auto &address=role==Target::gateway?gateway:reference;
        if (address.isEmpty()) continue;
        auto &lane=d->lanes[index(role)];
        lane.selected=true;
        lane.probes.reserve(capacity);
        const QHostAddress peer(address);
        lane.ipv6=peer.protocol()==QAbstractSocket::IPv6Protocol;
        if (invalid) {
            d->fail(role,EINVAL,d->transport->nowUs());
            continue;
        }
        const int result=d->transport->open(role,peer,lane.id);
        if (result) d->fail(role,result,d->transport->nowUs());
        else {
            lane.open=true;
            lane.tag=QRandomGenerator::system()->generate64();
        }
    }
}
void Echo::stop(qint64 nowUs) {
    for (const auto role:roles) {
        auto &lane=d->lanes[index(role)];
        if (!lane.open) continue;
        const auto at=validTime(nowUs)?nowUs:d->lastTick;
        // A stop does not drain the socket. Only the last completed tick
        // can confirm a deadline, even if the stop was delayed.
        lane.cancelPending(d->lastTick,at,Outcome::cancelled);
        d->close(role);
    }
}
void Echo::tick(qint64 nowUs) {
    if (!active()) return;
    if (!validTime(nowUs) || nowUs<d->lastTick) {
        stop(d->lastTick);
        return;
    }
    if (d->lastTick>=0 && nowUs-d->lastTick>microseconds(stallThreshold).count()) {
        const auto delay=nowUs-d->lastTick-microseconds(workerPeriod).count();
        if (d->delayAt<0 || nowUs-d->delayAt>=period.count() || d->delayUs<=delay) {
            d->delayAt=nowUs;
            d->delayUs=delay;
        }
        for (auto &lane:d->lanes)
            lane.cancelPending(d->lastTick,nowUs,Outcome::timingUncertain);
    }
    for (const auto role:roles) {
        auto &lane=d->lanes[index(role)];
        if (!lane.open) continue;
        lane.prune(nowUs);
        d->drain(role,true);
        if (lane.open) d->drain(role,false);
        const auto last=std::max(lane.lastSendUs,d->restartGuard);
        if (lane.open && (last<0 || nowUs-last>=period.count())) d->submit(role);
    }
    d->lastTick=nowUs;
}
QJsonObject Echo::snapshot(qint64 nowUs) const {
    if (!validTime(nowUs)) return {};
    const bool delayed=d->delayAt>=0 && nowUs>=d->delayAt && nowUs-d->delayAt<period.count();
    QJsonObject out{{"active",active()},{"segment",qint64(d->section)},{"mono_us",nowUs},
                    {"worker_delay_us",delayed?d->delayUs:0}};
    for (const auto role:roles) {
        const auto &lane=d->lanes[index(role)];
        if (lane.selected) out[role==Target::gateway?"gateway":"reference"]=
            summary(lane,{d->section,role},nowUs);
    }
    return out;
}
}
