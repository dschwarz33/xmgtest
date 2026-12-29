#include "gpuwork.hpp"
#include "steps.hpp"

#include <array>
#include <cassert>

int main() {
    using namespace ktc;
    using namespace ktc::gpu_detail;
    static_assert(operationsPerBatch==8'589'934'592ULL);
    constexpr qint64 now=2'000'000, cutoff=now+maxDurationUs;
    assert(check(now,now,cutoff)==Decision::Run);
    constexpr auto mode=GpuWork::Mode::Steps;
    constexpr auto end=now+steps::durationUs;
    assert(check(now,now,end)==Decision::Fault);
    assert(check(now,now,end+1,mode)==Decision::Fault);
    assert(check(end,end,end,mode)==Decision::Stop);
    assert(steps::number(now-1,end)==0 && steps::number(end,end)==0);
    assert(steps::restUs(100,0)<0 && steps::restUs(100,steps::count+1)<0);
    for (int i=1;i<=steps::count;++i) {
        const auto beat=now+steps::stepUs*(i-1);
        assert(steps::number(beat,end)==i);
        assert(steps::number(beat+steps::stepUs-1,end)==i);
        assert(check(beat,beat,end,mode)==Decision::Run);
        assert(check(beat+maxHeartbeatUs,beat,end,mode)==Decision::Fault);
        assert(steps::restUs(1000,i)>0);
        if (i>1) assert(steps::restUs(1000,i)<steps::restUs(1000,i-1));
        const int pct=steps::duty(i);
        assert((1000+steps::restUs(1000,i))*pct>=1000*steps::percent);
    }
    assert(check(now,now,cutoff+1)==Decision::Fault);
    assert(check(now,now,now)==Decision::Stop);
    assert(check(now,now,now-1)==Decision::Stop);
    assert(check(now,now,0)==Decision::Fault);
    assert(check(-1,now,cutoff)==Decision::Fault);
    assert(check(now,-1,cutoff)==Decision::Fault);
    assert(check(now,now+1,cutoff)==Decision::Fault);
    assert(check(now,now-maxHeartbeatUs+1,cutoff)==Decision::Run);
    assert(check(now,now-maxHeartbeatUs,cutoff)==Decision::Fault);
    assert(check(now,now-maxHeartbeatUs-1,cutoff)==Decision::Fault);

    std::array<quint32,blocks> reports{};
    constexpr quint32 tag=19;
    for (unsigned i=0;i<blocks;++i) reports[i]=tag+i;
    assert(verified(reports,tag));
    assert(!verified(reports,tag+1));
    assert(!verified(reports,0));
    assert(!verified(std::span(reports).first(blocks-1),tag));
    reports[blocks/2]=0;
    assert(!verified(reports,tag));

    // No CUDA library initialization, GPU probe, context or workload in tests.
    std::atomic_bool stop{false};
    GpuWork worker;
    assert(!worker.active() && !worker.failed() && worker.count()==0 && worker.error().isEmpty());
    assert(!worker.start(stop,cutoff));
    stop=true;
    assert(!worker.start(stop,cutoff));
    worker.beat(now);
    worker.requestStop();
    worker.requestStop();
    worker.end();
    worker.end();
    if (!GpuWork::built()) {
        assert(!worker.prepare());
        assert(worker.failed() && !worker.error().isEmpty());
    }
    assert(!worker.active() && worker.count()==0);
}
