#include "presentchannel.hpp"
#include "present.hpp"
#include "readerlimits.h"
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QScopeGuard>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>
#include <poll.h>
#include <spawn.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>

namespace ktc {
namespace {
// One sequenced packet per tick. XCB connection setup and all blocking X11
// requests run in the child. Never deliver a previous tick as current data.
using detail::reader::channel;
using detail::reader::childFirstPrivateFd;
constexpr auto fields=std::array{"fps","worst_ms","frames","skipped","no_event_intervals","no_event_ms"};
}

bool detail::isWorkerChannel() {
    int type=0;
    socklen_t size=sizeof(type);
    if (::getsockopt(channel,SOL_SOCKET,SO_TYPE,&type,&size) || type!=SOCK_SEQPACKET) return false;
    ucred peer{};
    size=sizeof(peer);
    if (::getsockopt(channel,SOL_SOCKET,SO_PEERCRED,&peer,&size) || peer.uid!=::getuid()) return false;
    // A blocked X server cannot keep this child alive after the parent exits.
    return ::prctl(PR_SET_PDEATHSIG,SIGKILL)==0 && peer.pid==::getppid();
}

int detail::serveFrames(const std::function<void(QJsonObject &)> &poll) {
    for (;;) {
        qint64 id=0;
        const auto count=::recv(channel,&id,sizeof(id),MSG_TRUNC);
        if (count<0 && errno==EINTR) continue;
        if (!count) return EXIT_SUCCESS;
        if (count!=sizeof(id) || id<=0) return EXIT_FAILURE;
        QJsonObject reply{{"id",id}};
        poll(reply);
        const auto packet=QJsonDocument(reply).toJson(QJsonDocument::Compact);
        if (::send(channel,packet.constData(),packet.size(),MSG_NOSIGNAL)!=packet.size())
            return EXIT_FAILURE;
    }
}

namespace detail {
struct ReaderSlot {
    std::optional<ReadGroup> group;
    pid_t retired=-1;
};
namespace {
bool reaped(pid_t pid) {
    const auto result=::waitpid(pid,nullptr,WNOHANG);
    return result==pid || (result<0 && errno==ECHILD);
}

// Reserve space before spawning. Even if every child gets stuck in kernel I/O,
// destruction never allocates a queue entry or starts a cleanup thread.
class ReaderReaper final {
public:
    static ReaderReaper &instance() {
        static ReaderReaper reaper;
        return reaper;
    }
    ReaderSlot *reserve(ReadGroup group) {
        std::lock_guard lock(mutex_);
        ReaderSlot *free=nullptr;
        for (auto &slot:slots_) {
            if (slot.group==group && slot.retired>0) return nullptr;
            if (!slot.group) free=&slot;
        }
        if (free) free->group=group;
        return free;
    }
    void release(ReaderSlot *slot,pid_t pid) {
        {
            std::lock_guard lock(mutex_);
            if (pid<=0) {
                *slot={};
                return;
            }
            slot->retired=pid;
            ++pending_;
        }
        changed_.notify_one();
    }
private:
    ReaderReaper()=default;
    ~ReaderReaper() {
        {
            std::lock_guard lock(mutex_);
            stopping_=true;
        }
        changed_.notify_one();
        // jthread joins only the nonblocking reaper, never a worker process.
    }
    void run() {
        std::unique_lock lock(mutex_);
        while (!stopping_) {
            changed_.wait(lock,[this]{return stopping_ || pending_>0;});
            if (stopping_) return;
            for (auto &slot:slots_) {
                const auto pid=slot.retired;
                if (pid<=0) continue;
                // A retired slot belongs exclusively to this thread until cleared.
                lock.unlock();
                const bool finished=reaped(pid);
                lock.lock();
                if (finished) {
                    slot={};
                    --pending_;
                }
            }
            if (pending_) changed_.wait_for(lock,reader::reapInterval,[this]{return stopping_;});
        }
    }
    std::array<ReaderSlot,reader::workerCapacity> slots_{};
    std::mutex mutex_;
    std::condition_variable changed_;
    std::size_t pending_=0;
    bool stopping_=false;
    std::jthread thread_{[this]{run();}};
};

bool startWorker(const char *argument,int &socket,pid_t &child) {
    // Exclusive waitpid ownership pins the PID until reaped. Do not spawn
    // with automatic reaping, where it could be reused before cancellation.
    struct sigaction action{};
    if (::sigaction(SIGCHLD,nullptr,&action) || action.sa_handler==SIG_IGN ||
        (action.sa_flags&SA_NOCLDWAIT)) return false;
    int sockets[2];
    if (::socketpair(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC,0,sockets)!=0) return false;
    auto cleanup=qScopeGuard([&]{
        ::close(sockets[1]);
        if (sockets[0]>=0) ::close(sockets[0]);
    });
    posix_spawn_file_actions_t actions;
    if (::posix_spawn_file_actions_init(&actions)) return false;
    auto dispose=qScopeGuard([&]{::posix_spawn_file_actions_destroy(&actions);});
    if (::posix_spawn_file_actions_adddup2(&actions,sockets[1],channel) ||
        ::posix_spawn_file_actions_addclosefrom_np(&actions,childFirstPrivateFd)) return false;
    char name[]="ktc-reader";
    auto arg=QByteArray(argument);
    char *args[]={name,arg.data(),nullptr};
    pid_t pid=-1;
    if (::posix_spawn(&pid,"/proc/self/exe",&actions,nullptr,args,environ)) return false;
    child=pid;
    socket=std::exchange(sockets[0],-1);
    return true;
}

}

ReaderProcess::~ReaderProcess() {close();}

bool ReaderProcess::start(ReadGroup group) {
    if (slot_) return false;
    try {
        slot_=ReaderReaper::instance().reserve(group);
    } catch (const std::system_error &) {
        return false;
    }
    if (!slot_) return false;
    const auto *argument=group==ReadGroup::Frames?presentWorkerArg:sensorWorkerArg;
    if (startWorker(argument,socket_,child_)) return true;
    close();
    return false;
}

void ReaderProcess::cancel() {
    if (socket_<0) return;
    ::close(std::exchange(socket_,-1));
    // Only this transition can signal the child. A later close or a handoff
    // to the reaper must never signal the same numeric PID again.
    if (!finishRetirement()) ::kill(child_,SIGKILL);
}

bool ReaderProcess::finishRetirement(QDeadlineTimer deadline) {
    if (!slot_ || socket_>=0) return true;
    while (child_>0 && !reaped(child_)) {
        if (deadline.hasExpired()) return false;
        std::this_thread::sleep_for(reader::exitCheck);
    }
    child_=-1;
    ReaderReaper::instance().release(std::exchange(slot_,nullptr),child_);
    return true;
}

void ReaderProcess::close() {
    cancel();
    if (!finishRetirement(QDeadlineTimer(reader::closeBudget,Qt::PreciseTimer)))
        ReaderReaper::instance().release(std::exchange(slot_,nullptr),std::exchange(child_,-1));
}
}

struct Present::Impl {
    detail::ReaderProcess worker;
    qint64 sequence=0;
    QElapsedTimer backoff;

    bool exchangeFrame(QJsonObject &sample) {
        const bool starting=worker.socket()<0;
        QDeadlineTimer deadline(starting?detail::reader::initialFrameBudget:detail::reader::frameBudget,Qt::PreciseTimer);
        if (starting && !worker.start(detail::ReadGroup::Frames)) return false;
        const auto fd=worker.socket();
        const auto id=++sequence;
        if (::send(fd,&id,sizeof(id),MSG_DONTWAIT|MSG_NOSIGNAL)!=sizeof(id)) return false;
        pollfd event{fd,POLLIN,0};
        while (!deadline.hasExpired()) {
            const auto ready=::poll(&event,1,int(deadline.remainingTime()));
            if (ready<0 && errno==EINTR) continue;
            if (ready<=0 || !(event.revents&POLLIN) || deadline.hasExpired()) return false;
            std::array<char,detail::reader::framePacketBytes> packet;
            const auto n=::recv(fd,packet.data(),packet.size(),MSG_TRUNC|MSG_DONTWAIT);
            if (n<=0 || size_t(n)>packet.size()) return false;
            const auto reply=QJsonDocument::fromJson(QByteArray::fromRawData(packet.data(),n)).object();
            if (reply["id"].toInteger()!=id || !reply["present"].isString() || deadline.hasExpired()) return false;
            sample["present"]=reply["present"];
            for (const auto *key:fields)
                if (reply[key].isDouble()) sample[key]=reply[key];
            return true;
        }
        return false;
    }
};

Present::Present():impl(std::make_unique<Impl>()) {}
Present::~Present()=default;
void Present::append(QJsonObject &sample) {
    for (const auto *key:fields) sample[key]=QJsonValue::Null;
#ifdef KTC_PRESENT
    sample["present"]="unavailable";
    if (qEnvironmentVariableIsEmpty("DISPLAY")) return;
    if (impl->backoff.isValid() && impl->backoff.elapsed()<detail::reader::frameRetry.count()) return;
    if (!impl->exchangeFrame(sample)) {
        impl->worker.close();
        impl->backoff.start();
    }
#else
    sample["present"]="not_built";
#endif
}
}
