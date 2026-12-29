#include "combinedwork.hpp"
#include <cassert>
#include <semaphore>
#include <thread>

namespace {
struct Fake {
    std::atomic_bool *interrupt=nullptr;
    const std::atomic_bool *gate=nullptr;
    bool canPrepare=true,canStart=true,fault=false,failHeartbeat=false;
    int starts=0,ends=0;
    std::atomic_bool stopping{false};
    void requestStop() {stopping=true;}
    qint64 deadline=0,lastBeat=0;
    quint64 total=0;
    bool prepare() const { return canPrepare; }
    bool start(const std::atomic_bool &stop,qint64 cutoff,const std::atomic_bool *armed=nullptr) {
        assert(!stop && (!armed || !*armed));
        ++starts;
        gate=armed;
        deadline=cutoff;
        if (interrupt) *interrupt=true;
        return canStart;
    }
    void beat(qint64 stamp) { lastBeat=stamp; fault=failHeartbeat; }
    void end() { requestStop(); ++ends; }
    bool failed() const { return fault; }
    QString error() const { return fault?"fault":""; }
    quint64 count() const { return total; }
};
// Freeze either join and let the other worker try to accept one more block.
// The external cancellation flag must remain untouched on an internal fault.
struct PausedJoin : Fake {
    std::binary_semaphore entered{0},resume{0};
    void end() {
        Fake::end();
        entered.release();
        resume.acquire();
    }
};
enum class Trigger { InternalAbort, CpuFault, GpuFault, Cancel };
void stoppingOrder(Trigger trigger,qint64 cutoff,qint64 heartbeat) {
    PausedJoin cpu,gpu;
    std::atomic_bool stop{false};
    std::jthread owner([&] {
        ktc::runner::CombinedWork both(cpu,gpu);
        assert(both.prepare() && both.start(stop,cutoff));
        switch(trigger) {
        case Trigger::CpuFault: cpu.fault=true; both.beat(heartbeat); break;
        case Trigger::GpuFault: gpu.fault=true; both.beat(heartbeat); break;
        case Trigger::Cancel: stop=true; break;
        case Trigger::InternalAbort: break;
        }
        both.end();
        assert(!both.active());
    });
    cpu.entered.acquire();
    const bool canSubmit=!gpu.stopping && !stop;
    const bool bothSignaled=cpu.stopping && gpu.stopping;
    cpu.resume.release();
    gpu.entered.acquire();
    gpu.resume.release();
    owner.join();
    assert(!canSubmit && bothSignaled);
    assert(cpu.ends==1 && gpu.ends==1 && stop==(trigger==Trigger::Cancel));
}
}
int main() {
    using ktc::runner::CombinedWork;
    // Simulated boot times in microseconds, with the heartbeat before cutoff.
    constexpr qint64 end=1000,heartbeat=300;
    for (auto trigger:{Trigger::InternalAbort,Trigger::CpuFault,Trigger::GpuFault,Trigger::Cancel})
        stoppingOrder(trigger,end,heartbeat);
    std::atomic_bool stop=false;
    {
        Fake cpu,gpu;
        CombinedWork both(cpu,gpu);
        assert(!both.start(stop,end));
        assert(both.prepare() && !both.prepare());
        assert(both.start(stop,end) && both.active());
        assert(cpu.gate && *cpu.gate && cpu.deadline==end && gpu.deadline==end);
        assert(!both.start(stop,end));
        cpu.total=8;
        gpu.total=17;
        assert(both.cpuCount()==8 && both.count()==17);
        both.beat(heartbeat);
        assert(cpu.lastBeat==heartbeat && gpu.lastBeat==heartbeat);
        gpu.failHeartbeat=true;
        both.beat(heartbeat+1);
        assert(!both.active() && both.failed() && !both.error().isEmpty());
        assert(cpu.lastBeat==heartbeat);
        both.end();
        assert(cpu.ends==1 && gpu.ends==1 && !both.prepare());
    }
    enum Failure { Preparation, Cancelled, CpuStart, BetweenStarts, GpuStart, AfterGpuStart };
    for (auto failure:{Preparation,Cancelled,CpuStart,BetweenStarts,GpuStart,AfterGpuStart}) {
        Fake cpu,gpu;
        stop=false;
        CombinedWork both(cpu,gpu);
        gpu.canPrepare=failure!=Preparation;
        assert(both.prepare()==gpu.canPrepare);
        cpu.canStart=failure!=CpuStart;
        gpu.canStart=failure!=GpuStart;
        if (failure==Cancelled) stop=true;
        if (failure==BetweenStarts) cpu.interrupt=&stop;
        if (failure==AfterGpuStart) gpu.interrupt=&stop;
        assert(!both.start(stop,end) && !both.active());
        assert(!cpu.gate || !*cpu.gate);
        assert(gpu.starts==(failure==GpuStart || failure==AfterGpuStart));
        assert(cpu.ends==1 && gpu.ends==1);
    }
    Fake cpu,gpu;
    stop=false;
    {
        CombinedWork both(cpu,gpu);
        assert(both.prepare() && both.start(stop,end));
        cpu.fault=true;
        both.beat(heartbeat);
        assert(both.failed() && !both.active());
    }
    assert(cpu.ends==1 && gpu.ends==1);
}
