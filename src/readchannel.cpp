#include "readchannel.hpp"
#include "readerlimits.h"
#include "sampleclock.hpp"
#include "telemetry.hpp"
#include <QDeadlineTimer>
#include <QJsonDocument>
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdlib>
#include <limits>
#include <poll.h>
#include <sys/socket.h>

namespace ktc::detail {
namespace {
using reader::channel;
using enum reader::Flags;
struct Request { quint64 seq; ReadGroup group; quint32 flags; };

void increment(qint64 &value) {
    if (value<std::numeric_limits<qint64>::max()) ++value;
}

bool splitQuery(const Query &q) {
    return q.group==ReadGroup::Board && q.rpm && (q.check || q.capabilities);
}

bool validQuery(ReadGroup group,quint32 flags) {
    if (group==ReadGroup::Package) return flags==0;
    return group>=ReadGroup::Board && group<=ReadGroup::Peripheral && !(flags & ~reader::mask);
}
}
int serveReadings(const ReadHandler &handler) {
    if (!isWorkerChannel()) return EXIT_FAILURE;
    quint64 previous=0;
    for (;;) {
        Request r{};
        const auto size=::recv(channel,&r,sizeof(r),MSG_TRUNC);
        if (size<0 && errno==EINTR) continue;
        if (!size) return EXIT_SUCCESS;
        if (size!=sizeof(r) || r.seq<=previous || !validQuery(r.group,r.flags)) return EXIT_FAILURE;
        previous=r.seq;
        const auto sendReply=[&](const QJsonObject &data,bool early,qint64 started) {
            const auto finished=sample_clock::readUs(CLOCK_MONOTONIC);
            QJsonObject reply{{"seq",qint64(r.seq)},{"early",early},{"data",data}};
            if (started>0 && finished>=started) reply["worker_us"]=finished-started;
            auto packet=QJsonDocument(reply).toJson(QJsonDocument::Compact);
            // Timing is optional. Do not reduce the usable budget for sensor data.
            if (size_t(packet.size())>reader::sensorPacketBytes && reply.contains("worker_us")) {
                reply.remove("worker_us");
                packet=QJsonDocument(reply).toJson(QJsonDocument::Compact);
            }
            return size_t(packet.size())<=reader::sensorPacketBytes &&
                   ::send(channel,packet.constData(),packet.size(),MSG_NOSIGNAL)==packet.size();
        };
        Query query{r.group,bool(r.flags&Rpm),bool(r.flags&Check),
                    bool(r.flags&Capabilities),bool(r.flags&Rescan)};
        // The EC query can take longer than a sampling interval. Publish the
        // completed tachometers immediately but keep ownership of this query.
        // Whole-request time includes intermediate delivery but excludes
        // final serialization, queueing at the receiver and worker startup.
        const bool split=splitQuery(query);
        const auto started=sample_clock::readUs(CLOCK_MONOTONIC);
        if (split) {
            const auto early=handler({query.group,true,false,false,query.rescan});
            if (!sendReply(early,true,started)) return EXIT_FAILURE;
            query.prefetchedFans=early.value("fans").toObject();
            query.rpm=false;
        }
        if (!sendReply(handler(query),false,started)) return EXIT_FAILURE;
    }
}

void ReadChannel::record(Result result) {
    latest_=result;
    increment(outcomes_[static_cast<std::size_t>(result)]);
}

QJsonObject ReadChannel::health() const {
    // Console labels for Result in declaration order. No allocation when the reader is polled.
    static constexpr std::array names{"ok","cancelled","timeout","protocol_error","io_error","start_error"};
    static_assert(names.size()==static_cast<std::size_t>(Result::Count));
    const auto count=[&](Result result){return outcomes_[static_cast<std::size_t>(result)];};
    const auto duration=[](qint64 us){return us<0?QJsonValue():QJsonValue(us);};
    const auto age=busy()?monotonicUs()-startedUs_:-1;
    const auto overdue=age<0?QJsonValue():QJsonValue(age>reader::sensorTimeout.count());
    const auto result=latest_?QJsonValue(names[static_cast<std::size_t>(*latest_)]):QJsonValue();
    return {{"requests",attempts_},{"completed",count(Result::Success)},{"cancelled",count(Result::Cancelled)},
            {"timeouts",count(Result::Timeout)},{"protocol_errors",count(Result::Protocol)},
            {"io_errors",count(Result::Transport)},{"start_errors",count(Result::Start)},
            {"pending",busy()},{"pending_us",duration(age)},{"overdue",overdue},
            {"last_us",duration(lastUs_)},{"max_us",duration(maxUs_)},{"last_result",result},
            {"last_worker_us",duration(lastWorkerUs_)},{"max_worker_us",duration(maxWorkerUs_)},
            {"early_completed",earlyCompleted_},{"last_early_us",duration(lastEarlyUs_)},
            {"max_early_us",duration(maxEarlyUs_)},{"timeout_us",qint64(reader::sensorTimeout.count())}};
}

void ReadChannel::stop(Result reason) {
    record(reason);
    worker_.cancel();
    startedUs_=0;
    phase_=Phase::Single;
    retryUs_=monotonicUs()+reader::sensorRetry.count();
}
void ReadChannel::invalidate() {
    if (busy()) stop(Result::Cancelled);
    retryUs_=0;
}
bool ReadChannel::request(Query q) {
    const quint32 flags=(q.rpm?Rpm:0u)|(q.check?Check:0u)|
                        (q.capabilities?Capabilities:0u)|(q.rescan?Rescan:0u);
    if (!validQuery(q.group,flags) || q.prefetchedFans) return false;
    const auto now=monotonicUs();
    if (busy()) {
        if (now<startedUs_) stop(Result::Transport);
        else if (now-startedUs_>reader::sensorTimeout.count()) stop(Result::Timeout);
        return false;
    }
    // Zero denotes an idle channel. Never dispatch without a usable deadline.
    if (now<=0) return false;
    // Never stack more processes behind an uninterruptible call. Rejected
    // queries and cooldown polls are not new attempts.
    const auto starting=worker_.socket()<0;
    if (starting && (now<retryUs_ || !finishRetirement())) return false;
    increment(attempts_);
    if (starting && !worker_.start(q.group)) {
        record(Result::Start);
        retryUs_=now+reader::sensorRetry.count();
        return false;
    }
    const Request r{++seq_,q.group,flags};
    if (::send(worker_.socket(),&r,sizeof(r),MSG_NOSIGNAL|MSG_DONTWAIT)!=sizeof(r)) {
        stop(Result::Transport);
        return false;
    }
    phase_=splitQuery(q)?Phase::EarlyRpm:Phase::Single;
    startedUs_=now;
    return true;
}
QJsonObject ReadChannel::receive(int waitMs) {
    return receive(QDeadlineTimer(std::max(0,waitMs),Qt::PreciseTimer));
}
QJsonObject ReadChannel::receive(QDeadlineTimer limit) {
    if (!busy()) return {};
    auto failure=Result::Transport;
    pollfd event{worker_.socket(),POLLIN,0};
    do {
        const auto elapsed=monotonicUs()-startedUs_;
        if (elapsed<0) break;
        if (elapsed>reader::sensorTimeout.count()) {
            failure=Result::Timeout;
            break;
        }
        const auto budget=std::min<qint64>(limit.remainingTime(),(reader::sensorTimeout.count()-elapsed)/usPerMs);
        const auto ready=::poll(&event,1,int(budget));
        if (!ready) return {};
        if (ready<0 && errno==EINTR) continue;
        if (ready<0 || !(event.revents&POLLIN)) break;
        std::array<char,reader::sensorPacketBytes> bytes;
        const auto size=::recv(worker_.socket(),bytes.data(),bytes.size(),MSG_DONTWAIT|MSG_TRUNC);
        if (size<=0) break;
        if (size_t(size)>reader::sensorPacketBytes) {
            failure=Result::Protocol;
            break;
        }
        const auto duration=monotonicUs()-startedUs_;
        if (duration<elapsed) break;
        if (duration>reader::sensorTimeout.count()) {
            failure=Result::Timeout;
            break;
        }
        failure=Result::Protocol;
        const auto reply=QJsonDocument::fromJson(QByteArray::fromRawData(bytes.data(),size)).object();
        if (reply["seq"].toInteger()!=qint64(seq_) || !reply["data"].isObject()) break;
        const bool early=phase_==Phase::EarlyRpm;
        if (reply["early"]!=early) break;
        // Admit timings only after checking owner sequence, packet shape and phase.
        // An invalid or missing optional duration never changes the sensor reply.
        const auto measured=reply["worker_us"].toInteger(-1);
        const auto workerUs=measured>=0 && measured<=duration?measured:-1;
        if (early) {
            increment(earlyCompleted_);
            phase_=Phase::Final;
            lastEarlyUs_=workerUs;
            maxEarlyUs_=std::max(maxEarlyUs_,workerUs);
        } else {
            record(Result::Success);
            lastWorkerUs_=phase_==Phase::Final && workerUs<lastEarlyUs_?-1:workerUs;
            maxWorkerUs_=std::max(maxWorkerUs_,lastWorkerUs_);
            lastUs_=duration;
            maxUs_=std::max(maxUs_,duration);
            startedUs_=0;
            phase_=Phase::Single;
        }
        return reply["data"].toObject();
    } while (!limit.hasExpired());
    stop(failure);
    return {};
}
}
