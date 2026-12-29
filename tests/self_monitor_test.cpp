#include "self_monitor.hpp"
#include <QCoreApplication>
#include <cassert>
#include <atomic>
#include <semaphore>
#include <ctime>

namespace {
std::binary_semaphore entered{0},proceed{0};
std::atomic_bool armed{};
std::atomic<time_t> asleepSeconds{};
std::atomic_int readings{};
}
extern "C" int __real_clock_gettime(clockid_t,timespec *);
extern "C" int __wrap_clock_gettime(clockid_t id,timespec *ts) {
    if (id==CLOCK_PROCESS_CPUTIME_ID) {
        ++readings;
        if (armed.exchange(false)) {
            entered.release();
            proceed.acquire();
        }
    }
    const auto rc=__real_clock_gettime(id,ts);
    if (rc==0 && id==CLOCK_BOOTTIME) ts->tv_sec+=asleepSeconds.load();
    return rc;
}

int main(int argc,char **argv) {
    using namespace ktc;
    QCoreApplication app(argc,argv);
    IncidentRing ring;
    SelfMonitor monitor;
    {
        using namespace std::chrono_literals;
        SelfMonitor interrupted;
        const auto report=[&]{return interrupted.report(ring,0);};
        const auto completed=[&] {
            const auto deadline=std::chrono::steady_clock::now()+2s;
            while (report().value("sampling")["pending"].toBool()) {
                assert(std::chrono::steady_clock::now()<deadline);
                std::this_thread::sleep_for(1ms);
            }
            return report().value("process").toObject();
        };
        // The worker has captured its start timestamp but has not read procfs.
        // No subsequent observation may overlap or queue behind this request.
        armed=true;
        QJsonObject sample{{"begin_us",1000},{"mono_us",1100},{"segment",0},{"seq",1}};
        interrupted.observe(sample,{});
        assert(entered.try_acquire_for(2s));
        const auto calls=readings.load();
        asleepSeconds+=std::chrono::duration_cast<std::chrono::seconds>(1min).count();
        sample["segment"]=1;
        interrupted.observe(sample,{});
        assert(report().value("sampling")["pending"]==true && readings.load()==calls);
        proceed.release();
        assert(completed()["rss_mib"].isNull());
        interrupted.observe(sample,{});
        const auto fresh=completed();
        assert(readings.load()==calls+1 && fresh["rss_mib"].isDouble());
        assert(fresh["cpu_pct"].isNull() && fresh["write_delta_bytes"].isNull());
        interrupted.observe(sample,{});
        assert(report().value("sampling")["pending"]==false && readings.load()==calls+1);
    }
    // Force shutdown during a blocked poll. Both reads and repeated shutdown
    // must finish before the worker is released. The test timeout bounds a deadlock.
    {
        SelfMonitor blocked;
        armed=true;
        const QJsonObject sample{{"begin_us",1000},{"mono_us",1100},{"segment",0},{"seq",1}};
        blocked.observe(sample,{});
        entered.acquire();
        blocked.observe(sample,{});
        assert(blocked.report(ring,0).value("sampling")["pending"]==true);
        assert(blocked.report(ring,0).value("process")["state"]=="unavailable");
        blocked.shutdown();
        blocked.shutdown();
        assert(blocked.report(ring,0).value("sampling")["pending"]==false);
        proceed.release();
    }
    QJsonObject row{{"begin_us",1000},{"mono_us",1100},{"segment",0},{"seq",1},{"session_id","one"},
        {"boot_id","boot"},{"skipped_gui",2},{"gui_events_lost",3},{"journal_dropped",1},{"deferred_journal_dropped",4},
        {"quality",QJsonObject{{"cpu_c",QJsonObject{{"state","stale"}}},{"cpu_w",QJsonObject{{"state","error"}}}}}};
    const QJsonObject channels{{"board",QJsonObject{{"last_worker_us",660}}}};
    assert(monitor.report(ring,-1).value("buffers")["history_rows"]==0);
    ring.push(row);
    monitor.observe(row,channels);
    const auto first=monitor.report(ring,0);
    assert(first["readers"]==channels && first["quality"]["error"]==1 && first["quality"]["stale"]==1);
    assert(first["delivery"]["last_cycle_us"]==100 && first["delivery"]["sequence_gaps"]==0);
    assert(first["delivery"]["journal_dropped"]==5);
    assert(first["delivery"]["skipped_gui"]==2 && first["delivery"]["gui_events_lost"]==3);
    assert(monitor.report(ring,maxIntervalMs+1)["readers"].toObject().isEmpty());
    row["seq"]=4;
    row["begin_us"]=3000000;
    row["mono_us"]=3000500;
    ring.push(row);
    monitor.observe(row,channels);
    const auto gap=monitor.report(ring,0);
    assert(gap["delivery"]["sequence_gaps"]==2 && gap["delivery"]["long_intervals"]==1);
    assert(gap["buffers"]["history_rows"]==2 && gap["delivery"]["max_cycle_us"]==500);
    row["segment"]=1;
    row["seq"]=9;
    row["mono_us"]=6000000;
    ring.push(row);
    monitor.observe(row,channels);
    const auto reset=monitor.report(ring,0);
    assert(reset["buffers"]["history_rows"]==1 && reset["delivery"]["sequence_gaps"]==2);
    monitor.shutdown();
    monitor.shutdown();
    monitor.observe(row,channels);
    const auto stopped=monitor.report(ring,0);
    assert(stopped["sampling"]["pending"]==false);
    // Exercise immediate teardown with work either queued, in flight or complete.
    for (int i=0;i<20;++i) {
        SelfMonitor temporary;
        temporary.observe(row,channels);
    }
    return 0;
}
