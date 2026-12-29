#include "readchannel.hpp"
#include "telemetry.hpp"
#include <QJsonDocument>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <poll.h>
#include <sys/socket.h>
#include <time.h>
#include <utility>

namespace {
using namespace ktc;
using namespace ktc::detail;
qint64 nowUs=usPerSecond;
int sent=0,starts=0,cancels=0;
bool failClock=false,failAfterReceive=false,early=false;

void invalidStart() {
    ReadChannel channel;
    for (int accepted=0;accepted<2;++accepted) {
        const auto before=sent,workers=starts;
        failClock=true;
        assert(!channel.request({ReadGroup::Peripheral}));
        assert(!failClock && sent==before && starts==workers && !channel.busy());
        assert(channel.health()["requests"]==accepted);
        assert(channel.request({ReadGroup::Peripheral}));
        assert(channel.receive()["rpm"]==true);
        assert(channel.health()["completed"]==accepted+1);
    }
}

enum class Failure { BusyRequest, BeforePoll, AfterReceive, Early, Final };
void invalidTiming(Failure when) {
    ReadChannel channel;
    sent=0;
    const auto stopped=cancels;
    early=when==Failure::Early || when==Failure::Final;
    assert(channel.request({ReadGroup::Board,early,early}));
    if (when==Failure::Final) {
        assert(channel.receive()["rpm"]==true);
        early=false;
    }
    failClock=when==Failure::BusyRequest || when==Failure::BeforePoll;
    failAfterReceive=!failClock;
    if (when==Failure::BusyRequest) assert(!channel.request({ReadGroup::Board}));
    else assert(channel.receive().isEmpty());
    assert(!failClock && !failAfterReceive && !channel.busy());
    assert(channel.receive().isEmpty() && cancels==stopped+1);
    const auto failed=channel.health();
    assert(failed["requests"]==1 && failed["io_errors"]==1 && failed["last_result"]=="io_error");
    assert(failed["completed"]==0 && failed["last_us"].isNull() && failed["max_us"].isNull());
    assert(failed["early_completed"]==(when==Failure::Final?1:0));
    assert(!channel.request({ReadGroup::Board}));
    nowUs+=reader::sensorRetry.count();
    early=false;
    assert(channel.request({ReadGroup::Board}));
    assert(channel.receive()["rpm"]==true);
    assert(channel.health()["completed"]==1 && channel.health()["requests"]==2);
}
}

// Keep clock failures and packet ordering deterministic without spawning a worker.
namespace ktc::detail {
ReaderProcess::~ReaderProcess()=default;
bool ReaderProcess::start(ReadGroup) {++starts;socket_=reader::channel;return true;}
void ReaderProcess::cancel() {++cancels;socket_=-1;}
bool ReaderProcess::finishRetirement(QDeadlineTimer) {return true;}
bool isWorkerChannel() {return false;}
}

extern "C" int __real_clock_gettime(clockid_t,timespec *);
extern "C" int __wrap_clock_gettime(clockid_t clock,timespec *ts) {
    if (clock!=CLOCK_MONOTONIC) return __real_clock_gettime(clock,ts);
    ts->tv_sec=nowUs/ktc::usPerSecond;
    ts->tv_nsec=std::chrono::nanoseconds(std::chrono::microseconds(nowUs%ktc::usPerSecond)).count();
    // A plausible output buffer does not make a failed clock call valid.
    if (std::exchange(failClock,false)) {errno=EINVAL;return -1;}
    return 0;
}
extern "C" ssize_t __wrap_send(int,const void *,size_t bytes,int) {
    ++sent;
    return ssize_t(bytes);
}
extern "C" int __wrap_poll(pollfd *event,nfds_t count,int) {
    assert(count==1);
    event->revents=POLLIN;
    return 1;
}
extern "C" ssize_t __wrap_recv(int,void *dest,size_t bytes,int) {
    const QJsonObject reply{{"seq",sent},{"early",early},{"data",QJsonObject{{"rpm",true}}}};
    const auto packet=QJsonDocument(reply).toJson(QJsonDocument::Compact);
    assert(size_t(packet.size())<=bytes);
    std::memcpy(dest,packet.constData(),packet.size());
    failClock=std::exchange(failAfterReceive,false);
    return packet.size();
}
int main() {
    invalidStart();
    for (const auto when:{Failure::BusyRequest,Failure::BeforePoll,Failure::AfterReceive,Failure::Early,Failure::Final})
        invalidTiming(when);
}
