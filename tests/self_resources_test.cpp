#include "self_resources.hpp"
#include <cassert>
#include <limits>
#include <type_traits>

namespace {
using ktc::SelfResources;
using namespace ktc::self_limits;
using namespace std::chrono;
static_assert(std::is_copy_assignable_v<SelfResources> && std::is_copy_constructible_v<SelfResources>);

SelfResources::Stamp current;
SelfResources::Reading reading;
int polls=0;
SelfResources::Stamp now() {return current;}
SelfResources::Reading readFixture() {++polls;return reading;}

SelfResources fixture() {
    current={10'000'000,30'000'000};
    reading={1'000'000,"Name:\tprivate\nVmHWM:\t24576 kB\nVmRSS:\t16384 kB\nThreads:\t3\n",
             "cancelled_write_bytes: 4096\nwrite_bytes: 5\n"};
    polls=0;
    return SelfResources(now,readFixture);
}
void step(microseconds span=period) {
    current.monoUs+=span.count();
    current.bootUs+=span.count();
}

void timing() {
    auto owner=fixture();
    auto row=owner.snapshot();
    assert(row["state"]=="unavailable" && row["age_ms"].isNull() && row["cpu_pct"].isNull());
    auto worker=owner;
    worker.poll();
    assert(polls==1 && owner.snapshot()["state"]=="unavailable");
    owner=worker;
    row=owner.snapshot();
    assert(row["state"]=="valid" && row["mono_us"]==current.monoUs && row["age_ms"]==0);
    assert(row["max_age_ms"]==qint64(maxAge.count()) && row["interval_ms"].isNull());
    assert(row["rss_mib"]==16 && row["peak_rss_mib"]==24 && row["threads"]==3);
    assert(row["write_bytes"]==5 && row["write_delta_bytes"].isNull() && row["cpu_pct"].isNull());
    assert(row["rss_growth_hint"].isNull() && row["rss_window_ms"].isNull());
    reading.cpuUs=8'500'000;
    step(period-1us);
    owner.poll();
    assert(polls==1 && owner.snapshot()["age_ms"]==qint64(period.count()-1));
    step(1us);
    owner.poll();
    row=owner.snapshot();
    assert(polls==2 && row["interval_ms"]==5000 && row["cpu_pct"]==150 && row["write_delta_bytes"]==0);
    assert(worker.snapshot()["cpu_pct"].isNull());
    step(maxAge);
    assert(owner.snapshot()["state"]=="valid");
    step(1us);
    row=owner.snapshot();
    assert(row["state"]=="stale" && row["cpu_pct"].isNull() && row["rss_mib"].isNull() && polls==2);
    owner.poll();
    row=owner.snapshot();
    assert(row["state"]=="valid" && row["interval_ms"].isNull() && row["write_delta_bytes"].isNull());
    step();
    current.bootUs+=1'000'000;
    assert(owner.snapshot()["state"]=="stale");
    owner.poll();
    assert(owner.snapshot()["cpu_pct"].isNull());
    step();
    reading.cpuUs+=2'000'000;
    reading.io="write_bytes: 105\n";
    owner.poll();
    row=owner.snapshot();
    assert(row["cpu_pct"]==40 && row["write_delta_bytes"]==100);
    step();
    reading.cpuUs=0;
    reading.io="write_bytes: 0\n";
    owner.poll();
    row=owner.snapshot();
    assert(row["state"]=="partial" && row["cpu_pct"].isNull() && row["write_delta_bytes"].isNull());
    step();
    owner.poll();
    assert(owner.snapshot()["cpu_pct"]==0 && owner.snapshot()["write_delta_bytes"]==0);
    --current.monoUs;
    assert(owner.snapshot()["state"]=="stale");
    owner.poll();
    assert(owner.snapshot()["interval_ms"].isNull());
    current.bootUs=-1;
    owner.poll();
    assert(owner.snapshot()["state"]=="unavailable");
    current.bootUs=100'000'000;
    owner.poll();
    assert(owner.snapshot()["interval_ms"].isNull());
}

void wakeBeforePeriod() {
    auto process=fixture();
    process.poll();
    step(2s);
    current.bootUs+=duration_cast<microseconds>(1min).count();
    reading.cpuUs+=1'000'000;
    reading.status="VmHWM: 24576 kB\nVmRSS: 20480 kB\nThreads: 4\n";
    reading.io="write_bytes: 95\n";
    assert(process.snapshot()["state"]=="stale");
    process.poll();
    const auto fresh=process.snapshot();
    assert(polls==2 && fresh["state"]=="valid" && fresh["age_ms"]==0);
    assert(fresh["rss_mib"]==20 && fresh["threads"]==4 && fresh["write_bytes"]==95);
    assert(fresh["cpu_pct"].isNull() && fresh["interval_ms"].isNull() && fresh["write_delta_bytes"].isNull());
    process.poll();
    assert(polls==2);
    step();
    reading.cpuUs+=500'000;
    reading.io="write_bytes: 105\n";
    process.poll();
    const auto next=process.snapshot();
    assert(polls==3 && next["cpu_pct"]==10 && next["write_delta_bytes"]==10);
}

void malformed() {
    auto s=fixture();
    reading={};
    s.poll();
    assert(s.snapshot()["state"]=="unavailable");
    for (const auto invalid:{"write_bytes: -42\n","write_bytes: 99","write_bytes: 101 bytes\n",
                             "write_bytes: 9223372036854775808\n","write_bytes: 45\nwrite_bytes: 77\n",
                             "cancelled_write_bytes: 20\n","write_bytes: +1\n"}) {
        reading.io=invalid;
        step();
        s.poll();
        assert(s.snapshot()["write_bytes"].isNull());
    }
    reading.io="write_bytes: 9223372036854775807\n";
    reading.status="VmRSS: 512 MB\nVmHWM: -10 kB\nThreads: 0\n";
    step();
    s.poll();
    auto row=s.snapshot();
    assert(row["state"]=="partial" && row["write_bytes"].toInteger()==std::numeric_limits<qint64>::max());
    assert(row["write_delta_bytes"].isNull() && row["rss_mib"].isNull());
    assert(row["threads"].isNull() && row["peak_rss_mib"].isNull());
    reading.status="VmRSS:\t1024 kB\nVmHWM: 1000 kB\nThreads: 2147483648\n";
    reading.io="write_bytes: 1\n"+QByteArray(procBytes,'\n');
    step();
    s.poll();
    row=s.snapshot();
    assert(row["rss_mib"]==1 && row["peak_rss_mib"].isNull() && row["threads"].isNull());
    assert(row["write_bytes"].isNull() && row["cpu_pct"].isNull());
}

void memory() {
    const auto run=[](auto value) {
        auto s=fixture();
        // One extra point exercises eviction of the old baseline.
        for (size_t i=0;i<=historyPoints;++i) {
            const auto mib=value(int(i));
            reading.status=mib>=0?"VmRSS: "+QByteArray::number(mib*1024)+" kB\n":QByteArray{};
            s.poll();
            if (i+1<historyPoints) assert(s.snapshot()["rss_delta_mib"].isNull());
            if (i<historyPoints) step();
        }
        return s;
    };
    auto rising=run([](int n){return 64+n*2;});
    auto row=rising.snapshot();
    assert(row["rss_window_ms"]==60000 && row["rss_delta_mib"]==24 && row["rss_growth_hint"]==true);
    step();
    current.bootUs+=ktc::sensor_limits::resumeGap.count()+1;
    rising.poll();
    assert(rising.snapshot()["rss_window_ms"].isNull());
    assert(run([](int n){return 64+n;}).snapshot()["rss_growth_hint"]==false);
    assert(run([](int n){return n<8?64:94;}).snapshot()["rss_growth_hint"]==false);
    assert(run([](int n){return n==4?64:64+n*2;}).snapshot()["rss_growth_hint"]==false);
    assert(run([](int n){return n==4?-1:64+n*2;}).snapshot()["rss_growth_hint"].isNull());
    assert(run([](int n){return 64-n;}).snapshot()["rss_delta_mib"]==-12);
}
}
int main() {
    timing();
    wakeBeforePeriod();
    malformed();
    memory();
}
