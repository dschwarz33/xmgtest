#include "runner.hpp"
#include "fanlimits.h"
#include "runcontrol.h"
#include <cerrno>
#include "benchmark.hpp"
#include "capture.hpp"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <algorithm>
#include <barrier>
#include <cassert>
#include <thread>
#include <utility>

namespace {
void ordering() {
    using Control=ktc::runner::RunControl;
    using Request=Control::Request;
    using Phase=Control::Phase;
    QString events="ccfss";
    do {
        Control control;
        QString accepted;
        for (const auto event:std::as_const(events)) {
            if ((event=='s' && control.begin()) ||
                (event=='c' && control.request(Request::Cancel)) ||
                (event=='f' && control.seal())) accepted+=event;
        }
        assert(accepted=="scf" || accepted=="sf" || accepted=="f");
        assert(control.stop()==accepted.contains('c'));
        assert(control.phase()==Phase::Finishing);
    } while (std::next_permutation(events.begin(),events.end()));

    Control withdrawn;
    assert(!withdrawn.request(Request::Cancel));
    assert(withdrawn.request(Request::Close));
    assert(!withdrawn.begin() && !withdrawn.request(Request::Close) && !withdrawn.stop());

    Control race;
    assert(race.begin());
    std::barrier ready(2);
    bool stoppedAtSeal=false;
    std::jthread worker([&]{
        ready.arrive_and_wait();
        assert(race.seal());
        stoppedAtSeal=race.stop();
    });
    ready.arrive_and_wait();
    const bool accepted=race.request(Request::Cancel);
    worker.join();
    assert(stoppedAtSeal==accepted && !race.request(Request::Cancel));
}

void controlled(const QTemporaryDir &tmp) {
    using Control=ktc::runner::RunControl;
    for (const bool cancel:{false,true}) {
        Control control;
        assert(control.begin());
        int seals=0;
        const auto output=tmp.filePath(cancel?"control_cancel":"control_complete");
        ktc::Samples preview;
        const auto report=ktc::runner::runControlled({"--workload","simulate","--output",output},
            control.stop(),[&](const QJsonObject &update) {
                if (cancel && update["phase"]=="Cooldown")
                    assert(control.request(Control::Request::Cancel));
                if (update["phase"]=="Complete" || update["phase"]=="Aborted") {
                    assert(seals==1 && !control.request(Control::Request::Cancel));
                }
            },[&] {
                ++seals;
                assert(control.seal());
                assert(!control.request(Control::Request::Cancel));
                assert(!QFileInfo::exists(output));
            },&preview);
        assert(seals==1 && report["phase"]==(cancel?"Aborted":"Complete"));
        assert(!preview.empty() && preview==ktc::replay(output).rows);
        assert(preview.back()["aborted"].toBool()==cancel);
    }
    int seals=0;
    std::atomic_bool stop=false;
    const auto invalid=ktc::runner::runControlled({},stop,{},[&]{++seals;});
    assert(invalid["reason"]=="usage" && seals==1);
}

void safety() {
    const QJsonObject board{{"probed",true},{"available",true},{"mode","mainboard"},{"owner",false},
                            {"error",0},{"cpu_c",68},{"gpu_c",60}};
    const QJsonObject fans{{"ktc_xmg fan1",3400},{"ktc_xmg fan2",3450}};
    QJsonObject s{{"ac_online",true},{"fan_mode","mainboard"},{"fan_errno",0},{"profile","balanced"},
                  {"gpu_thermal",false},{"gpu_power_brake",false},{"gpu_c",60.0},{"cpu_c",68.0},
                  {"amd_status",0},{"fans",fans},{"cpu_mhz",4120}};
    QJsonObject q;
    for (const auto *key:{"ac_online","profile","fan_mode","fan_errno","gpu_thermal","gpu_power_brake","cpu_c","gpu_c",
                           "amd_status","fans.ktc_xmg fan1","fans.ktc_xmg fan2","cpu_mhz"})
        q[key]=QJsonObject{{"state","valid"},{"age_ms",20}};
    const auto rowUs=ktc::monotonicUs();
    constexpr qint64 beforeBoardMs=20, boardWaitMs=600;
    const auto rpmUs=rowUs-beforeBoardMs*ktc::usPerMs;
    const QJsonObject reading{{"state","valid"},{"age_ms",beforeBoardMs},{"mono_us",rpmUs},
                              {"cache_ms",int(KTC_CACHE_MS)}};
    for (const auto *fan:{"fans.ktc_xmg fan1","fans.ktc_xmg fan2"}) q[fan]=reading;
    s["mono_us"]=rowUs;
    s["quality"]=q;
    using ktc::runner::checkCpu;
    using ktc::runner::boardForCheck;
    assert(checkCpu(s,board,true,true).isEmpty());
    {
        // A slow board probe happens *after* the row has been sealed. The
        // tachometer cache must still fit in the budget at admission.
        auto slow=s, fields=q;
        using ktc::runner::feedbackReady;
        const auto expires=rpmUs+ktc::fan_limits::rpmWindow.count();
        assert(feedbackReady(s,expires) && !feedbackReady(s,expires+1));
        assert(!feedbackReady(s,rowUs-1));
        for (const auto *fan:{"fans.ktc_xmg fan1","fans.ktc_xmg fan2"}) {
            auto changed=reading;
            changed["mono_us"]=rpmUs-1;
            fields[fan]=changed;
            slow["quality"]=fields;
            assert(!feedbackReady(slow,expires));
            changed.remove("mono_us");
            fields[fan]=changed;
            slow["quality"]=fields;
            assert(!feedbackReady(slow,rowUs));
            fields[fan]=reading;
        }
        const auto rowAt=ktc::monotonicUs()-boardWaitMs*ktc::usPerMs;
        slow["mono_us"]=rowAt;
        for(const auto *fan:{"fans.ktc_xmg fan1","fans.ktc_xmg fan2"})
            fields[fan]=QJsonObject{{"state","valid"},{"age_ms",beforeBoardMs},
                                     {"mono_us",rowAt-beforeBoardMs*ktc::usPerMs},{"cache_ms",int(KTC_CACHE_MS)}};
        slow["quality"]=fields;
        assert(!checkCpu(slow,board,true,true).isEmpty());
        assert(!checkCpu(slow,board,true,false).isEmpty());
    }
    {
        auto delayed=s,delayedQ=q;
        delayedQ["fans.ktc_xmg fan1"]=QJsonObject{{"state","valid"},{"age_ms",boardWaitMs},
            {"mono_us",rowUs-boardWaitMs*ktc::usPerMs},{"cache_ms",int(KTC_CACHE_MS)}};
        delayed["quality"]=delayedQ;
        assert(!checkCpu(delayed,board,true,true).isEmpty());
    }
    for (auto key:{"fan_mode","fan_errno"}) {
        auto stale=s,copy=q;
        copy[key]=QJsonObject{{"state","stale"}};
        stale["quality"]=copy;
        assert(!checkCpu(stale,board,true,false).isEmpty());
    }
    assert(!checkCpu(s,board,false,true).isEmpty());
    auto gpu=s;
    auto gpuQuality=q;
    for (auto key:{"gpu_mhz","gpu_w","gpu_pct"}) gpuQuality[key]=q["gpu_c"];
    gpu["quality"]=gpuQuality;
    gpu["gpu_mhz"]=950;
    gpu["gpu_pct"]=15;
    gpu["gpu_w"]=31.7;
    using ktc::runner::checkGpu;
    assert(checkGpu(gpu,board,true,true).isEmpty());
    for (auto key:{"gpu_mhz","gpu_pct","gpu_w","gpu_c","cpu_c","fans","ac_online"}) {
        auto partial=gpu;
        partial.remove(key);
        assert(!checkGpu(partial,board,true,true).isEmpty());
    }
    using ktc::runner::checkCombined;
    auto pair=gpu;
    pair["cpu_pct"]=1.5;
    pair["cpu_w"]=28.2;
    auto pairQ=gpuQuality;
    pairQ["cpu_pct"]=q["cpu_c"];
    pairQ["cpu_w"]=QJsonObject{{"state","valid"},{"age_ms",20},{"source","powercap"},
                                {"unit","W"},{"interval_us",500000}};
    pair["quality"]=pairQ;
    assert(checkCombined(pair,board,true,true).isEmpty());
    // A successful direct query cannot override a missing periodic CHECK,
    // even with two valid tachometers and an unchanged power profile.
    auto unavailable=pair;
    unavailable["fan_mode"]="unavailable";
    unavailable["fan_errno"]=-EAGAIN;
    for (bool starting:{false,true})
        assert(checkCombined(unavailable,board,true,starting)=="Die Mainboardautomatik ist nicht bestätigt.");
    assert(!checkCombined(pair,board,false,false).isEmpty());
    for (auto key:{"cpu_w","cpu_pct","gpu_w","gpu_mhz","gpu_pct","amd_status","gpu_thermal","gpu_power_brake"}) {
        auto missing=pair;
        missing.remove(key);
        assert(!checkCombined(missing,board,true,false).isEmpty());
    }
    const QJsonObject boundaries{{"cpu_c",77},{"gpu_c",70},{"cpu_pct",20},{"gpu_pct",35}};
    for (auto it=boundaries.begin();it!=boundaries.end();++it) {
        auto warm=pair;
        warm[it.key()]=it.value();
        assert(!checkCombined(warm,board,true,true).isEmpty());
        assert(checkCombined(warm,board,true,false).isEmpty());
    }
    const QJsonObject stops{{"cpu_c",84},{"gpu_c",78},{"cpu_mhz",600},{"gpu_power_brake",true},
        {"amd_status",1<<9},{"cpu_w",0},{"fan_mode","program"},{"gpu_thermal",true}};
    for (auto it=stops.begin();it!=stops.end();++it) {
        auto faulty=pair;
        faulty[it.key()]=it.value();
        assert(!checkCombined(faulty,board,true,false).isEmpty());
    }
    using ktc::runner::checkSteps;
    auto stage=pair;
    for (const auto *key:{"ccd1_c","ccd2_c","gpu_power_cap"}) pairQ[key]=q["cpu_c"];
    stage["quality"]=pairQ;
    stage["ccd1_c"]=65; stage["ccd2_c"]=60; stage["gpu_power_cap"]=false;
    assert(checkSteps(stage,board,true,true).isEmpty());
    assert(!checkSteps(stage,board,false,false).isEmpty());
    assert(!checkSteps(pair,board,true,true).isEmpty());
    const QJsonObject aborts{{"cpu_c",88},{"gpu_c",85},{"ccd1_c",92},{"ccd2_c",92},
        {"cpu_mhz",603},{"cpu_w",0},{"gpu_thermal",true},{"gpu_power_brake",true},
        {"amd_status",1<<9},{"fan_mode","program"}};
    for (auto it=aborts.cbegin();it!=aborts.cend();++it) {
        auto bad=stage;
        bad[it.key()]=it.value();
        assert(!checkSteps(bad,board,true,false).isEmpty());
    }
    stage["cpu_c"]=85.375;
    stage["gpu_power_cap"]=true;
    assert(checkSteps(stage,board,true,false).isEmpty());
    assert(!checkSteps(stage,board,true,true).isEmpty());
    auto warmBoard=board;
    warmBoard["cpu_c"]=77;
    assert(!checkCombined(pair,warmBoard,true,true).isEmpty());
    const QJsonObject invalidEnergy{{"unit","J"},{"source","other"},{"interval_us",0},
                                     {"age_ms",3000},{"state","stale"}};
    for (auto it=invalidEnergy.begin();it!=invalidEnergy.end();++it) {
        auto bad=pair;
        auto quality=pairQ;
        auto meter=quality["cpu_w"].toObject();
        meter[it.key()]=it.value();
        quality["cpu_w"]=meter;
        bad["quality"]=quality;
        assert(!checkCombined(bad,board,true,false).isEmpty());
    }
    gpu["gpu_pct"]=100;
    assert(!checkGpu(gpu,board,true,true).isEmpty());
    assert(checkGpu(gpu,board,true,false).isEmpty());
    gpu["gpu_c"]=80;
    assert(!checkGpu(gpu,board,true,false).isEmpty());
    gpu["gpu_c"]=62;
    gpuQuality["gpu_w"]=QJsonObject{{"state","valid"},{"age_ms",3000}};
    gpu["quality"]=gpuQuality;
    assert(!checkGpu(gpu,board,true,false).isEmpty());
    auto b=board;
    b["probed"]=false;
    assert(!checkCpu(s,b,true,true).isEmpty());
    assert(checkCpu(s,b,true,false).isEmpty());
    auto historical=b;
    historical["error"]=-EPIPE;
    assert(!checkCpu(s,historical,true,false).isEmpty());
    int reads=0;
    const auto checked=boardForCheck(false,[&](bool probe) {
        ++reads;
        return probe ? board : historical;
    });
    assert(reads==2 && checked["previous_error"]==-EPIPE && checkCpu(s,checked,true,false).isEmpty());
    for (const auto &response:{b,historical,QJsonObject{{"mode","external"},{"probed",true}}}) {
        const auto rejected=boardForCheck(false,[&](bool probe){return probe?response:historical;});
        assert(!checkCpu(s,rejected,true,false).isEmpty());
    }
    reads=0;
    assert(boardForCheck(false,[&](bool probe){++reads;assert(!probe);return b;})==b && reads==1);
    auto foreign=historical;
    foreign["mode"]="external";
    assert(boardForCheck(false,[&](bool probe){assert(!probe);return foreign;})==foreign);
    for (const auto *key:{"cpu_c","gpu_c","mode","available","owner","error"}) {
        b=board;
        b.remove(key);
        assert(!checkCpu(s,b,true,true).isEmpty());
    }
    for (const auto *key:{"gpu_c","cpu_c","fans","gpu_thermal","gpu_power_brake",
                           "ac_online","fan_mode","profile","fan_errno"}) {
        auto absent=s;
        absent.remove(key);
        assert(!checkCpu(absent,board,true,true).isEmpty());
    }
    const QJsonObject invalid{{"gpu_c",80},{"cpu_c",85},{"cpu_mhz",604},{"gpu_power_brake",true},
                              {"gpu_thermal",true},{"fan_mode","external"},{"ac_online",false},
                              {"amd_status",1<<9},{"fan_errno",-5}};
    for (auto it=invalid.constBegin();it!=invalid.constEnd();++it) {
        auto faulty=s;
        faulty[it.key()]=it.value();
        assert(!checkCpu(faulty,board,true,false).isEmpty());
    }
    auto stale=s;
    auto qualities=q;
    qualities["cpu_c"]=QJsonObject{{"state","valid"},{"age_ms",5000}};
    stale["quality"]=qualities;
    assert(!checkCpu(stale,board,true,false).isEmpty());
    auto low=s;
    auto rpm=fans;
    rpm["ktc_xmg fan2"]=0;
    low["fans"]=rpm;
    assert(!checkCpu(low,board,true,false).isEmpty());
}
void simulate(const QTemporaryDir &tmp) {
    using ktc::runBenchmark;
    std::atomic_bool stop=false;
    const auto target=tmp.filePath("demo");
    const QStringList args{"--workload","simulate","--output",target,"--intake-c","22,5"};
    QStringList phases;
    const auto run=runBenchmark(args,stop,[&](const QJsonObject &info){
        phases<<info["phase"].toString();
        if (phases.size()>1) assert(info["sample"].toObject()["simulation"]==true);
    });
    assert(run["ok"]==true && run["phase"]=="Complete" && run["load_started"]==false);
    assert(run["simulation"]==true && run["samples"]==81);
    assert(phases==QStringList({"Prepare","Baseline","Load","Measure","Cooldown","Complete"}));
    for (const auto *name:{"samples.jsonl","samples.csv","metadata.json","events.jsonl","protocol.json","result.json"})
        assert(QFile::exists(QDir(target).filePath(name)));
    const auto recording=ktc::replay(target);
    assert(recording.error.isEmpty() && recording.rows.size()==81 && recording.host["simulation"]==true);
    auto protocol=ktc::readObject(QDir(target).filePath("protocol.json"));
    protocol["host"]=recording.host;
    const auto result=ktc::benchmark(protocol,recording.rows);
    assert(result["phase"]=="Complete" && result["metrics"]==run["assessment"].toObject()["metrics"]);
    assert(result["metrics"].toObject()["throughput"]==640);
    assert(result["metrics"].toObject()["ambient_c"]==22.5);
    assert(ktc::readObject(QDir(target).filePath("result.json"))==run["assessment"]);
    assert(runBenchmark(args,stop)["ok"]==false);
    const auto cancel=tmp.filePath("cancel");
    const auto abort=runBenchmark({"--workload","simulate","--output",cancel},stop,
        [&](const QJsonObject &info){if (info["phase"]=="Load") stop=true;});
    assert(abort["ok"]==false && abort["phase"]=="Aborted");
    const auto partial=ktc::replay(cancel);
    assert(partial.error.isEmpty() && !partial.rows.empty() && partial.rows.back()["aborted"]==true);
    assert(ktc::benchmark(protocol,partial.rows)["phase"]=="Aborted");
}
void arguments(const QTemporaryDir &tmp) {
    using ktc::runBenchmark;
    std::atomic_bool stop=false;
    const auto dest=tmp.filePath("invalid");
    const QStringList base{"--output",dest,"--workload"};
    for (const auto &tail: {QStringList{"cpu"},QStringList{"gpu"},QStringList{"combined"},
         QStringList{"combined","--apply","--poe2"},QStringList{"gpu","--apply","--poe2"},QStringList{"simulate","--apply"},
         QStringList{"observe","--apply"},QStringList{"simulate","--poe2"},
         QStringList{"simulate","--intake-c","nan"},QStringList{"user-program"},
         QStringList{"simulate","--workload","cpu"},QStringList{"simulate","--protocol","missing"}})
        assert(runBenchmark(base+tail,stop)["reason"]=="usage");
    const auto recipe=tmp.filePath("unbounded.json");
    QFile f(recipe);
    assert(f.open(QIODevice::NewOnly|QIODevice::WriteOnly));
    assert(f.write(R"({"baseline_s":5,"cooldown_s":3,"load_s":10,"measure_s":60,"mode":"system"})")>0);
    f.close();
    // The duration must be rejected before any hardware probe or worker starts.
    assert(runBenchmark(base+QStringList{"cpu","--protocol",recipe,"--apply"},stop)["reason"]=="usage");
    assert(runBenchmark(base+QStringList{"gpu","--protocol",recipe,"--apply"},stop)["reason"]=="usage");
    const auto pair=base+QStringList{"combined","--apply"};
    assert(runBenchmark(pair+QStringList{"--protocol",recipe},stop)["reason"]=="usage");
    stop=true;
    for (const auto duration:{ktc::runner::maxCombinedSeconds,ktc::runner::maxCombinedSeconds+1}) {
        const auto path=tmp.filePath(QString("pair%1.json").arg(duration));
        QFile out(path);
        assert(out.open(QIODevice::NewOnly|QIODevice::WriteOnly));
        const QJsonObject protocol{{"mode","system"},{"baseline_s",10},{"load_s",2},
                                   {"measure_s",duration-2},{"cooldown_s",10}};
        assert(out.write(QJsonDocument(protocol).toJson())>0);
        out.close();
        const auto trial=runBenchmark(pair+QStringList{"--protocol",path},stop);
        assert((trial["reason"]=="usage")== (duration>ktc::runner::maxCombinedSeconds));
    }
    const auto steps=base+QStringList{"steps","--apply"};
    assert(runBenchmark(base+QStringList{"steps"},stop)["reason"]=="usage");
    assert(runBenchmark(steps+QStringList{"--protocol",recipe},stop)["reason"]=="usage");
    assert(runBenchmark(steps+QStringList{"--poe2"},stop)["reason"]=="usage");
    const auto result=runBenchmark(steps,stop);
    assert(result["phase"]=="Aborted" && result["reason"]!="usage");
    assert(runBenchmark(pair,stop)["phase"]=="Aborted");
    assert(runBenchmark(base+QStringList{"gpu","--apply"},stop)["phase"]=="Aborted");
    assert(runBenchmark(base+QStringList{"cpu","--apply"},stop)["phase"]=="Aborted");
    assert(!QFileInfo::exists(dest));
}
}
int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    QTemporaryDir tmp;
    assert(tmp.isValid());
    safety();
    ordering();
    controlled(tmp);
    arguments(tmp);
    simulate(tmp);
}
