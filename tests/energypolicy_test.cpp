#include "energypolicy.hpp"
#include "quality.hpp"
#include "sensors.hpp"
#include "telemetry.hpp"
#include "sensorlimits.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <cassert>
#include <sys/inotify.h>
#include <unistd.h>
#include <thread>

namespace {
using namespace ktc;

struct Fixture {
    QTemporaryDir directory;
    QString cpu=directory.filePath("devices/system/cpu/");
    void write(const QString &relative,const QByteArray &value) const {
        QFile file(cpu+relative);
        assert(QDir().mkpath(QFileInfo(file).absolutePath()));
        assert(file.open(QIODevice::WriteOnly|QIODevice::Truncate));
        assert(file.write(value)==value.size());
    }
    Fixture() {
        assert(directory.isValid());
        write("online","0-1,3");
        write("cpufreq/boost","1");
        write("amd_pstate/status","active");
        // Deliberately unrelated policy and CPU numbers. CPU0 shares a policy.
        for (const auto &id:{QString("2"),QString("19")}) {
            const auto dir="cpufreq/policy"+id+"/";
            write(dir+"affected_cpus",id=="2"?"3":"0 1");
            write(dir+"scaling_driver","amd-pstate-epp");
            write(dir+"scaling_governor","powersave");
            write(dir+"scaling_available_governors","powersave performance");
            write(dir+"boost","1");
            write(dir+"scaling_max_freq","5100000");
            write(dir+"scaling_min_freq","500000");
            write(dir+"energy_performance_preference","performance");
        }
    }
};

void sensorReadOnce() {
    Fixture f;
    const auto dir="cpufreq/policy19/";
    const auto name=f.cpu+dir+"energy_performance_preference";
    assert(QDir().mkpath(f.cpu+"cpu0"));
    assert(QFile::link(f.cpu+dir,f.cpu+"cpu0/cpufreq"));
    Sensors sensors(f.directory.path());
    const int fd=::inotify_init1(IN_CLOEXEC|IN_NONBLOCK);
    assert(fd>=0);
    const auto close=qScopeGuard([fd]{::close(fd);});
    assert(::inotify_add_watch(fd,QFile::encodeName(name),IN_OPEN|IN_CLOSE_NOWRITE)>=0);
    const auto raw=sensors.read();
    inotify_event event{};
    assert(::read(fd,&event,sizeof event)==sizeof event && event.mask==IN_OPEN);
    assert(::read(fd,&event,sizeof event)==sizeof event && event.mask==IN_CLOSE_NOWRITE);
    assert(::read(fd,&event,sizeof event)==-1 && errno==EAGAIN);
    assert(raw["cpu_epp"]=="performance" && raw["cpu_boost"]==true);
    const auto policies=raw["_policies"].toObject();
    assert(policies["coverage"]=="complete" && policies["amd_pstate"]=="active");
    assert(policies["platform_profile"].isNull());
    assert(policies["policies"].toArray().at(1).toObject()["cpus"]=="0 1");
    assert(cpuLimitMHz(policies,1)==5100 && cpuLimitMHz(policies,2).isNull());
}

void history() {
    Fixture f;
    EnergyPolicies source(f.directory.path());
    PolicyHistory history;
    int seq=0,segment=0;
    QString boot="boot1",session="session1";
    QJsonArray events;
    QJsonObject row,raw;
    const auto tick=[&](bool skipped=false,bool delay=false) {
        raw=source.sample(false);
        row={{"seq",++seq},{"segment",segment},{"boot_id",boot},{"session_id",session},
             {"mono_us",raw["end_us"].toInteger()+(delay?policy_limits::historyGap.count():0)}};
        if (skipped) row["skipped_intervals"]=1;
        events={};
        history.append(row,events,raw);
        const auto recorded=row.value("cpu_policy").toObject();
        if (delay) assert(expandedPolicies(recorded).isEmpty());
        else assert(expandedPolicies(recorded)==raw["policies"].toArray());
        assert(!recorded.contains("_changes") && !recorded.contains("_previous_us"));
        return recorded;
    };
    const auto first=tick();
    assert(first["groups"].toArray().size()==1 && events.isEmpty());
    const auto path=QStringLiteral("cpufreq/policy2/");
    f.write(path+"energy_performance_preference","balance_power");
    f.write(path+"boost","0");
    const auto changed=tick();
    assert(changed["groups"].toArray().size()==2 && events.isEmpty());
    const auto policy=expandedPolicies(changed).at(0).toObject();
    assert(policy["available_governors"]=="powersave performance");
    assert(policy["boost"]==false && changed["boost"]==true && policy["epp"]=="balance_power");
    assert(changed["cpu0_epp"]=="performance");
    const auto cap=path+"scaling_max_freq";
    f.write(cap,"3350500");
    const auto reduced=tick();
    assert(events.size()==1 && cpuLimitMHz(reduced,3)==3350.5);
    const auto event=events.at(0).toObject();
    assert(event["kind"]=="scaling_max_freq" && event["policy"]=="policy2" && event["cpus"]=="3");
    assert(event["old_khz"]==5100000 && event["new_khz"]==3350500);
    assert(event["interval_start_us"]==policy["max_mono_us"]);
    assert(event["mono_us"].toInteger()>=reduced["mono_us"].toInteger());
    assert(event["mono_us"].toInteger()<=row["mono_us"].toInteger());
    ++seq;
    f.write(cap,"3900000");tick();assert(events.isEmpty());
    f.write(cap,"4400000");tick(true);assert(events.isEmpty());
    ++segment;
    f.write(cap,"5100000");tick();assert(events.isEmpty());
    session="session2";
    f.write(cap,"4600000");tick();assert(events.isEmpty());
    boot="boot2";
    f.write(cap,"5100000");tick();assert(events.isEmpty());
    f.write(cap,"4300000");assert(tick(false,true)["state"]=="stale" && events.isEmpty());
    f.write(cap,"5100000");tick();assert(events.isEmpty());
    f.write(cap,"broken");const auto broken=tick();
    assert(events.isEmpty() && broken["cap_comparison"]=="partial");
    assert(cpuLimitMHz(broken,3).isNull());
    assert(expandedPolicies(broken).at(0).toObject()["errors"].toObject().contains("max_khz"));
    f.write(cap,"0");assert(cpuLimitMHz(tick(),3).isNull() && events.isEmpty());
    f.write(cap,"410000");assert(cpuLimitMHz(tick(),3).isNull() && events.isEmpty());
    f.write(cap,"4200000");tick();assert(events.isEmpty());
    f.write(path+"affected_cpus","0 3");
    f.write("cpufreq/policy19/affected_cpus","1");
    f.write(cap,"4500000");tick();assert(events.isEmpty());
    f.write(path+"affected_cpus","3");
    const auto partial=tick();
    assert(partial["state"]=="partial" && partial["coverage"]=="partial" && events.isEmpty());
    assert(expandedPolicies(partial).size()==2 && cpuLimitMHz(partial,3).isNull());
    f.write(path+"affected_cpus","0 3");
    f.write(cap,"4700000");tick();assert(events.isEmpty());
    assert(expandedPolicies({}).isEmpty());
    auto duplicate=reduced;
    auto groups=reduced["groups"].toArray();
    groups.append(groups.at(0));
    duplicate["groups"]=groups;
    assert(expandedPolicies(duplicate).isEmpty());
}

void refreshEverySampler() {
    Fixture f;
    EnergyPolicies a(f.directory.path()),b(f.directory.path());
    const auto read=[](EnergyPolicies &source) {
        const auto raw=source.sample(false);
        assert(raw["mono_us"]==raw["full_mono_us"]);
        return raw["policies"].toArray().at(0).toObject()["available_governors"].toString();
    };
    assert(read(a)=="powersave performance" && read(b)=="powersave performance");
    f.write("cpufreq/policy2/scaling_available_governors","performance");
    std::jthread command([] {requestFullPolicies();requestFullPolicies();});
    command.join();
    assert(read(a)=="performance" && read(b)=="performance");
    f.write("cpufreq/policy2/scaling_available_governors","powersave");
    assert(expandedPolicies(a.read()).at(0).toObject()["available_governors"]=="powersave");
}

void expiration() {
    const qint64 now=10*usPerSecond;
    QJsonObject sample{{"schema",telemetrySchema},{"mono_us",now},{"quality",QJsonObject{}},
        {"cpu_policy",QJsonObject{{"mono_us",now},{"full_mono_us",now-policy_limits::refreshPeriod.count()}}},
        {"energy",QJsonObject{{"mono_us",now},{"max_age_ms",defaultIntervalMs}}},
        {"energy_request",QJsonObject{{"id","abc"}}},{"energy_transitions",QJsonArray{"A","B"}}};
    int budget=curve::maxAgeMs;
    const auto fresh=quality::liveView(sample,budget);
    assert(fresh.contains("energy") && fresh.contains("energy_request") && fresh.contains("energy_transitions"));
    assert(fresh.contains("cpu_policy") && budget==defaultIntervalMs+1);
    budget=curve::maxAgeMs-defaultIntervalMs-1;
    assert(!quality::liveView(sample,budget).contains("energy"));
    sample["cpu_policy"]=QJsonObject{{"mono_us",now+1},{"full_mono_us",now}};
    budget=curve::maxAgeMs;
    assert(!quality::liveView(sample,budget).contains("cpu_policy"));
}
}
int main(int argc,char **argv) {
    QCoreApplication application(argc,argv);
    sensorReadOnce();
    history();
    refreshEverySampler();
    expiration();
}
