#include "present.hpp"
#include "presentchannel.hpp"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <atomic>
#include <cassert>
#include <chrono>
#include <thread>
#include <cerrno>
#include <sys/wait.h>
#include <sys/socket.h>
#include <unistd.h>

#ifdef KTC_PRESENT
namespace {
using namespace std::chrono_literals;
std::atomic<bool> holdExit=false;
std::atomic<pid_t> heldPid=0;
std::atomic<unsigned> reaps=0;
}

// Keep a real child waitable but delay reporting its exit. This executable
// alone interposes waitpid. All other waits retain normal Linux semantics.
extern "C" pid_t waitpid(pid_t pid,int *status,int options) {
    if (pid>0 && holdExit.load()) {
        assert(options&WNOHANG);
        pid_t none=0;
        assert(heldPid.compare_exchange_strong(none,pid) || none==pid);
        return 0;
    }
    const auto result=::wait4(pid,status,options,nullptr);
    if (pid>0 && result==pid && pid==heldPid.load()) ++reaps;
    return result;
}

namespace {
void delayedExit(const char *mode) {
    qputenv("KTC_FAKE_DISPLAY",mode);
    heldPid=0;
    reaps=0;
    holdExit=true;
    QJsonObject sample;
    const auto start=std::chrono::steady_clock::now();
    {
        ktc::Present reader;
        reader.append(sample);
        if (QByteArrayView(mode)=="hang") assert(sample["fps"].isNull());
        else assert(sample["fps"]==120);
    }
    assert(heldPid>0 && std::chrono::steady_clock::now()-start<500ms);
    // A fresh Present object must not bypass the limit while the previous
    // reader is still retiring. The PID check also detects any extra child.
    qputenv("KTC_FAKE_DISPLAY","ok");
    for (int i=0;i<32;++i) {
        ktc::Present toggled;
        toggled.append(sample);
        assert(sample["fps"].isNull());
    }
    assert(reaps==0);
    holdExit=false;
    const auto deadline=std::chrono::steady_clock::now()+1s;
    while (reaps==0 && std::chrono::steady_clock::now()<deadline)
        std::this_thread::sleep_for(1ms);
    assert(reaps==1);
    assert(::waitpid(heldPid,nullptr,WNOHANG)<0 && errno==ECHILD);

    // The reaper publishes the free slot just after wait4 returns.
    do {
        ktc::Present resumed;
        resumed.append(sample);
    } while (sample["fps"].isNull() && std::chrono::steady_clock::now()<deadline);
    assert(sample["fps"]==120 && sample["frames"]==1);
}
}
#endif

int main(int argc,char **argv) {
    if (argc==2 && QByteArrayView(argv[1])==ktc::presentWorkerArg) {
        assert(ktc::detail::isWorkerChannel());
        return ktc::detail::serveFrames([](QJsonObject &sample){
            const auto mode=qgetenv("KTC_FAKE_DISPLAY");
            if (mode=="hang") for (;;) ::pause();
            if (mode=="stale") sample["id"]=0;
            sample["present"]="measured";
            sample["fps"]=120;
            sample["frames"]=sample.value("id");
        });
    }
    QCoreApplication app(argc,argv);
    qunsetenv("DISPLAY");
    QJsonObject s{{"fps",999}};
    ktc::Present absent;
    absent.append(s);
    assert(s["fps"].isNull());
#ifdef KTC_PRESENT
    assert(s["present"]=="unavailable");
    // Some build sandboxes deny even sends over a local socket pair.
    int endpoints[2];
    if (::socketpair(AF_UNIX,SOCK_SEQPACKET,0,endpoints)) return errno==EPERM ? 77 : 1;
    const auto sent=::send(endpoints[0],"x",1,MSG_NOSIGNAL);
    const auto error=errno;
    ::close(endpoints[0]);
    ::close(endpoints[1]);
    if (sent<0 && error==EPERM) return 77;
    assert(sent==1);
    qputenv("DISPLAY","test");
    {
        ktc::Present live;
        live.append(s);
        assert(s["fps"]==120 && s["frames"]==1);
        live.append(s);
        assert(s["frames"]==2);
    }
    for (const auto *caseName:{"stale","hang"}) {
        qputenv("KTC_FAKE_DISPLAY",caseName);
        QElapsedTimer elapsed;
        elapsed.start();
        {
            ktc::Present missing;
            missing.append(s);
            assert(s["present"]=="unavailable" && s["fps"].isNull() && s["frames"].isNull());
            for (int i=0;i<50;++i) missing.append(s);
        }
        assert(elapsed.elapsed()<1000);
        assert(::waitpid(-1,nullptr,WNOHANG)<0 && errno==ECHILD);
    }
    delayedExit("ok");
    delayedExit("hang");
#else
    assert(s["present"]=="not_built");
#endif
}
