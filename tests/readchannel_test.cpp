#include "boardprobe.hpp"
#include "telemetry.hpp"
#include <QCoreApplication>
#include <QJsonDocument>
#include <cassert>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

namespace {
using namespace ktc;
using namespace ktc::detail;

// Only the test thread sees virtual time. The reaper and child keep their own clocks.
thread_local qint64 nowUs=0;
// Allow a simulated worker to start even under sanitizers.
constexpr int replyBudgetMs=int(reader::sensorTimeout.count()/usPerMs);

qsizetype maxTextBytes() {
    // Reconstruct a legal response that exactly filled the original reply budget.
    const QJsonObject empty{{"seq",1},{"early",false},{"data",QJsonObject{{"text",""}}}};
    return qsizetype(reader::sensorPacketBytes)-QJsonDocument(empty).toJson(QJsonDocument::Compact).size();
}

QJsonObject simulate(Query q) {
    if (q.group==ReadGroup::Package) return {{"text",QString(maxTextBytes(),u'a')}};
    // Split replies take one quarter of a millisecond per step on this clock.
    if (q.group==ReadGroup::Board) nowUs+=usPerMs/4;
    if (q.group==ReadGroup::Gpu) {
        if (q.check) ::_exit(EXIT_FAILURE);
        // A syntactically valid reply with a mismatched sequence or phase must
        // invalidate the exchange, even when the real reply is queued next.
        const QByteArray wrong=q.rescan?R"({"seq":1,"early":true,"data":{}})"
                                       :R"({"seq":0,"early":false,"data":{}})";
        if (::send(reader::channel,wrong.constData(),wrong.size(),MSG_NOSIGNAL)!=wrong.size())
            ::_exit(EXIT_FAILURE);
    }
    return {{"rpm",q.rpm}};
}

QJsonObject check(const ReadChannel &channel) {
    const auto state=channel.health();
    qint64 accounted=state["pending"].toBool()?1:0;
    for (const auto *key:{"completed","cancelled","timeouts","io_errors","start_errors","protocol_errors"}) {
        assert(state[key].toInteger(-1)>=0);
        accounted+=state[key].toInteger();
    }
    assert(state["requests"]==accounted);
    assert(state["pending"]==channel.busy());
    if (!channel.busy()) assert(state["pending_us"].isNull() && state["overdue"].isNull());
    return state;
}

void blockedStartup() {
    // ReaderProcess must refuse to start with automatic child reaping enabled.
    struct sigaction action{},prior{};
    action.sa_handler=SIG_IGN;
    assert(!::sigemptyset(&action.sa_mask));
    assert(!::sigaction(SIGCHLD,&action,&prior));
    ReadChannel channel;
    assert(!channel.request({ReadGroup::Board}));
    assert(!::sigaction(SIGCHLD,&prior,nullptr));
    assert(!channel.request({ReadGroup::Board}));
    const auto failed=check(channel);
    assert(failed["requests"]==1 && failed["start_errors"]==1 && failed["last_result"]=="start_error");
}

void twoPart() {
    ReadChannel ch;
    const auto initial=check(ch);
    assert(initial["requests"]==0 && initial["last_result"].isNull());
    assert(initial["last_us"].isNull() && initial["max_us"].isNull());
    assert(initial["last_worker_us"].isNull() && initial["max_worker_us"].isNull());
    assert(initial["early_completed"]==0 && initial["last_early_us"].isNull());
    assert(!ch.request({ReadGroup::Frames}));
    assert(ch.request({ReadGroup::Board,true,true}));
    nowUs+=usPerMs;
    assert(ch.receive(replyBudgetMs)["rpm"]==true);
    assert(!ch.request({ReadGroup::Board,true}));
    const auto early=check(ch);
    assert(early["requests"]==1 && early["pending_us"]==usPerMs && early["overdue"]==false);
    assert(early["completed"]==0 && early["last_us"].isNull());
    assert(early["early_completed"]==1 && early["last_early_us"]==usPerMs/4);
    assert(early["max_early_us"]==usPerMs/4 && early["last_worker_us"].isNull());
    nowUs+=usPerMs;
    assert(ch.receive(replyBudgetMs)["rpm"]==false);
    const auto done=check(ch);
    assert(done["completed"]==1 && done["last_result"]=="ok");
    assert(done["last_us"]==2*usPerMs && done["max_us"]==2*usPerMs);
    assert(done["last_worker_us"]==usPerMs/2 && done["max_worker_us"]==usPerMs/2);
    assert(ch.request({ReadGroup::Board,true}));
    nowUs+=usPerMs;
    assert(ch.receive(replyBudgetMs)["rpm"]==true);
    assert(check(ch)["last_us"]==usPerMs && check(ch)["max_us"]==2*usPerMs);
    assert(check(ch)["last_worker_us"]==usPerMs/4 && check(ch)["max_worker_us"]==usPerMs/2);
    assert(ch.request({ReadGroup::Board,true,true}));
    assert(ch.receive(replyBudgetMs)["rpm"]==true);
    ch.invalidate();
    ch.invalidate();
    const auto aborted=check(ch);
    assert(aborted["cancelled"]==1 && aborted["last_result"]=="cancelled");
    assert(aborted["last_us"]==usPerMs && aborted["max_us"]==2*usPerMs);
    // The test clock did not advance. A worker duration longer than the
    // observed round trip is untrusted, even for an accepted early packet.
    assert(aborted["early_completed"]==2 && aborted["last_early_us"].isNull());
    assert(aborted["max_early_us"]==usPerMs/4 && aborted["last_worker_us"]==usPerMs/4);
}

void expiry(bool onRequest) {
    ReadChannel ch;
    assert(ch.request({ReadGroup::Peripheral}));
    nowUs+=reader::sensorTimeout.count();
    assert(check(ch)["overdue"]==false);
    ++nowUs;
    const auto late=check(ch);
    assert(ch.busy() && late["overdue"]==true && late["timeouts"]==0);
    assert(late["pending_us"].toInteger()==late["timeout_us"].toInteger()+1);
    if (onRequest) assert(!ch.request({ReadGroup::Peripheral}));
    else assert(ch.receive().isEmpty());
    assert(!ch.busy() && !ch.request({ReadGroup::Peripheral}));
    const auto expired=check(ch);
    assert(expired["timeouts"]==1 && expired["last_result"]=="timeout");
    assert(expired["last_us"].isNull() && expired["max_us"].isNull());
    assert(ch.finishRetirement(QDeadlineTimer(replyBudgetMs)));
    nowUs+=reader::sensorRetry.count();
    assert(ch.request({ReadGroup::Peripheral}));
    assert(ch.receive(replyBudgetMs)["rpm"]==false);
    const auto next=check(ch);
    assert(next["requests"]==2 && next["completed"]==1 && next["timeouts"]==1);
    assert(next["last_result"]=="ok" && next["last_us"]==0);
}

void fullPacket() {
    ReadChannel ch;
    assert(ch.request({ReadGroup::Package}));
    const auto reply=ch.receive(replyBudgetMs);
    assert(reply["text"].toString().size()==maxTextBytes());
    const auto state=check(ch);
    assert(state["completed"]==1 && state["last_us"]==0 && state["last_worker_us"].isNull());
}

void rejected(bool disconnect,bool wrongPhase) {
    ReadChannel ch;
    assert(ch.request({ReadGroup::Gpu,false,disconnect,false,wrongPhase}));
    assert(ch.receive(replyBudgetMs).isEmpty());
    const auto reply=check(ch);
    assert(!ch.busy() && reply["last_result"]==(disconnect?"io_error":"protocol_error"));
    assert(reply["protocol_errors"]==(disconnect?0:1) && reply["io_errors"]==(disconnect?1:0));
    assert(reply["requests"]==1 && reply["completed"]==0 && reply["last_us"].isNull());
    assert(reply["early_completed"]==0 && reply["last_worker_us"].isNull());
    assert(ch.finishRetirement(QDeadlineTimer(replyBudgetMs)));
}
}

extern "C" int __real_clock_gettime(clockid_t,timespec *);
extern "C" int __wrap_clock_gettime(clockid_t clock,timespec *ts) {
    if (clock!=CLOCK_MONOTONIC || !nowUs) return __real_clock_gettime(clock,ts);
    ts->tv_sec=nowUs/ktc::usPerSecond;
    ts->tv_nsec=std::chrono::nanoseconds(std::chrono::microseconds(nowUs%ktc::usPerSecond)).count();
    return 0;
}

int main(int argc,char **argv) {
    if (argc==2 && QByteArrayView(argv[1])==ktc::detail::sensorWorkerArg) {
        nowUs=ktc::usPerSecond;
        return ktc::detail::serveReadings(simulate);
    }
    QCoreApplication app(argc,argv);
    int sockets[2];
    if (::socketpair(AF_UNIX,SOCK_SEQPACKET,0,sockets)) return 77;
    ucred peer{};
    socklen_t len=sizeof(peer);
    const bool denied=::getsockopt(sockets[0],SOL_SOCKET,SO_PEERCRED,&peer,&len)<0 && errno==EPERM;
    ::close(sockets[0]);
    ::close(sockets[1]);
    if (denied) return 77;
    nowUs=ktc::usPerSecond;
    blockedStartup();
    twoPart();
    expiry(true);
    expiry(false);
    fullPacket();
    rejected(true,false);
    rejected(false,true);
    rejected(false,false);
}
