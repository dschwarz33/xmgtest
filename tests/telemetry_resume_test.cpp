#include "console_history.hpp"
#include "console_metrics.hpp"
#include "energyobserver.hpp"
#include "history_events.hpp"
#include "hud.hpp"
#include "journal.hpp"
#include "limits.hpp"
#include "quality.hpp"
#include "resources.hpp"
#include "sensors.hpp"
#include "telemetry.hpp"
#include "watchsample.hpp"
#include <QDir>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <cassert>
#include <chrono>
#include <time.h>

namespace {
using namespace ktc;
enum class Suspend { BeforeComplete, DuringLimits, DuringEnergy, None };
Suspend interrupt=Suspend::None;
enum class Fault { None, FailBoot, Preempt, AlwaysPreempt, CrossMicrosecond };
Fault fault=Fault::None;
// Pauses in microseconds deliberately exceed the resume threshold.
constexpr auto pauseUs=std::chrono::microseconds(std::chrono::milliseconds(300)).count();
// Duration in microseconds for the simulated long suspend.
constexpr auto longSleepUs=60*usPerSecond;
// Default observation period in microseconds.
constexpr auto tickUs=defaultIntervalMs*usPerMs;
qint64 nowUs=100*usPerSecond,sleepUs=0;
QString bootFile,replayFile,fixtureRoot;
int counterSegment=-1;

void suspendAt(Suspend stage) {
    if (interrupt!=stage) return;
    interrupt=Suspend::None;
    sleepUs+=longSleepUs;
    // At a boundary the rounded monotonic stamp can still equal the old one.
    if (stage!=Suspend::BeforeComplete) nowUs+=10*usPerMs;
}

QJsonObject reading(int cpu) {
    const QJsonObject policy{{"mono_us",nowUs},{"full_mono_us",nowUs},{"end_us",nowUs}};
    const QJsonObject times{{"cpu_c",nowUs},{"gpu_c",nowUs},{"gpu_w",nowUs},{"cpu_mhz",nowUs}};
    return {{"cpu_c",cpu},{"gpu_c",90},{"gpu_w",123},{"cpu_mhz",600},{"core_mhz",QJsonArray{600}},
            {"gpu_thermal",true},{"_times",times},{"_policies",policy},{"elapsed_ms",nowUs/usPerMs},
            {"fans",QJsonObject{{"ktc_xmg fan1",3000}}},{"extra",QJsonObject{{"drive",80}}}};
}

bool hasEvent(const QJsonObject &sample,const QString &kind) {
    for (const auto &event:sample.value("events").toArray())
        if (event.toObject().value("kind")==kind) return true;
    return false;
}

void verify(Suspend stage) {
    Telemetry telemetry;
    IncidentRing ring;
    counterSegment=-1;
    auto first=reading(65);
    telemetry.complete(first,nowUs);
    assert(first["segment"]==0 && quality::usable(first,"cpu_c"));
    ring.push(first);

    nowUs+=defaultIntervalMs*usPerMs;
    const auto start=nowUs;
    auto interrupted=reading(95);
    interrupt=stage;
    suspendAt(Suspend::BeforeComplete);
    const curve::Duty duty{80,80};
    telemetry.skippedIntervals(1);
    telemetry.complete(interrupted,start,duty,duty,start,start);
    assert(interrupt==Suspend::None);
    assert(interrupted["segment"]==1 && interrupted["seq"]==3 && interrupted["skipped_intervals"]==1);
    assert(interrupted.value("quality")["cpu_c"]["state"]=="stale");
    assert(interrupted.value("sources")["powercap"]=="stale");
    for (const auto *key:{"cpu_c","gpu_c","gpu_w","gpu_thermal","cpu_mhz","core_mhz","cpu_pct",
                          "cpu_w","fan_request1_pct","fan_readback1_pct"}) {
        assert(interrupted.value(key).isNull() && !quality::usable(interrupted,key));
    }
    assert(interrupted["fans"].toObject().isEmpty() && interrupted["extra"].toObject().isEmpty());
    assert(!interrupted.contains("cpu_policy") && !interrupted.contains("energy"));
    assert(interrupted["diagnoses"].toArray().isEmpty());
    int resumes=0,overflows=0,kernel=0;
    for (const auto &event:interrupted["events"].toArray()) {
        const auto kind=event.toObject().value("kind");
        if (kind=="resume") ++resumes;
        else if (kind=="overflow") ++overflows;
        else if (kind=="kernel") ++kernel;
        else assert(false);
    }
    assert(resumes==1 && overflows==1 && kernel==1);

    QTemporaryFile recording;
    assert(recording.open());
    replayFile=recording.fileName();
    const auto line=QJsonDocument(interrupted).toJson(QJsonDocument::Compact)+'\n';
    assert(recording.write(line)==line.size() && recording.flush());
    const auto capture=replay(replayFile);
    assert(capture.error.isEmpty() && capture.rows.size()==1);
    assert(capture.rows.front()["diagnoses"].toArray().isEmpty());

    ring.push(interrupted);
    const auto page=console::historyPage(ring,interrupted["session_id"].toString(),60,interrupted["mono_us"].toInteger(),0);
    const auto rows=page["rows"].toArray();
    assert(page["ok"]==true && rows.size()==1);
    const auto boundary=rows.first().toObject();
    assert(boundary["cpu_c"].isNull() && boundary["gpu_w"].isNull());
    console::Statistics statistics;
    statistics.append(boundary);
    assert(statistics.result()["cpu_c"].isNull());

    nowUs+=defaultIntervalMs*usPerMs;
    auto fresh=reading(70);
    auto times=fresh.value("_times").toObject();
    times["extra.drive"]=start;
    fresh["_times"]=times;
    auto policy=fresh.value("_policies").toObject();
    policy["full_mono_us"]=start;
    fresh["_policies"]=policy;
    telemetry.complete(fresh,nowUs);
    assert(fresh["segment"]==1 && fresh["seq"]==4 && quality::usable(fresh,"cpu_c"));
    assert(!quality::usable(fresh,"extra.drive") && !fresh.contains("cpu_policy"));
    assert(fresh["cpu_pct"].isNull() && fresh["cpu_w"].isNull());
    assert(fresh["cpu_mhz"].isNull() && fresh["core_mhz"].isNull() && !hasEvent(fresh,"low_clock"));
    for (const auto &event:fresh["events"].toArray()) assert(event.toObject()["kind"]!="resume");
    statistics.append(console::compact(fresh,0));
    const auto peak=statistics.result().value("cpu_c").toObject();
    assert(peak["count"]==1 && peak["max"]==70);
    nowUs+=defaultIntervalMs*usPerMs;
    auto next=reading(71);
    telemetry.complete(next,nowUs);
    assert(quality::usable(next,"cpu_pct") && quality::usable(next,"cpu_w"));
}

void checkClockFaults() {
    sleepUs=0;
    Telemetry telemetry;
    const auto sample=[&](Fault trigger) {
        nowUs+=tickUs;
        auto row=reading(96);
        fault=trigger;
        telemetry.complete(row,nowUs);
        assert(trigger==Fault::AlwaysPreempt || fault==Fault::None);
        fault=Fault::None;
        return row;
    };
    const auto normal=sample(Fault::None);
    const auto delayed=sample(Fault::Preempt);
    assert(delayed["segment"]==normal["segment"] && !hasEvent(delayed,"resume"));
    assert(quality::usable(delayed,"cpu_c"));
    // A wide interval on both attempts cannot prove a resume or freshness.
    const auto uncertain=sample(Fault::AlwaysPreempt);
    assert(hasEvent(uncertain,"clock_error") && !hasEvent(uncertain,"resume"));
    assert(!quality::usable(uncertain,"cpu_c") && uncertain["diagnoses"].toArray().isEmpty());
    assert(quality::usable(sample(Fault::None),"cpu_c"));
    sleepUs+=longSleepUs;
    const auto failed=sample(Fault::FailBoot);
    assert(hasEvent(failed,"clock_error") && !hasEvent(failed,"resume") && hasEvent(failed,"kernel"));
    assert(failed["cpu_c"].isNull() && failed["diagnoses"].toArray().isEmpty());
    assert(!sessionFresh(sessionAgeMs(failed,0)));
    const auto activity=console::historyEvents(failed,console::compact(failed,0));
    assert(hasEvent(activity,"clock_error") && !activity.contains("omitted"));
    // The failed read must not consume the actual offset change.
    const auto boundary=sample(Fault::None);
    assert(hasEvent(boundary,"resume") && !quality::usable(boundary,"cpu_c"));
    const auto fresh=sample(Fault::None);
    assert(quality::usable(fresh,"cpu_c") && !quality::usable(fresh,"cpu_w"));
}

void cppcAcrossSuspend() {
    sleepUs=0;
    QTemporaryDir root;
    assert(root.isValid());
    fixtureRoot=root.path()+'/';
    const auto dir=fixtureRoot+"devices/system/cpu/cpu0/";
    const auto put=[&](const QString &name,const QByteArray &bytes) {
        QFile file(dir+name);
        assert(QDir().mkpath(QFileInfo(file).absolutePath()));
        assert(file.open(QIODevice::WriteOnly|QIODevice::Truncate));
        assert(file.write(bytes)==bytes.size());
    };
    put("cache/index3/size","32768K");
    put("cache/index3/shared_cpu_list","0");
    put("acpi_cppc/nominal_freq","2500");
    put("acpi_cppc/nominal_perf","76");
    put("acpi_cppc/reference_perf","76");
    put("acpi_cppc/feedback_ctrs","ref:0 del:0");
    Sensors sensors(root.path());
    Telemetry collector;
    IncidentRing ring;
    auto seed=sensors.read();
    collector.complete(seed,nowUs);
    nowUs+=tickUs;
    put("acpi_cppc/feedback_ctrs","ref:1000000000 del:1000000000");
    // Before the first sleep, reading BOOTTIME one microsecond before
    // MONOTONIC used to produce the uninitialised offset sentinel.
    fault=Fault::CrossMicrosecond;
    auto interrupted=sensors.read();
    assert(fault==Fault::None && interrupted["cpu_mhz"]==2500);
    sleepUs+=longSleepUs;
    collector.complete(interrupted,nowUs);
    assert(hasEvent(interrupted,"resume"));
    ring.push(interrupted);
    const auto next=[&](const QByteArray &counters,bool baseline=false) {
        nowUs+=tickUs;
        put("acpi_cppc/feedback_ctrs",counters);
        auto row=sensors.read();
        if (baseline) assert(row["cpu_mhz"].isNull());
        collector.complete(row,nowUs);
        ring.push(row);
        return row;
    };
    // 240 million delivered cycles per billion reference cycles at
    // 2500 MHz imply 600 MHz, but the first interval includes sleep.
    const auto first=next("ref:2000000000 del:1240000000",true);
    assert(first["cpu_mhz"].isNull() && !quality::usable(first,"cpu_mhz"));
    assert(!hasEvent(first,"low_clock"));
    const auto second=next("ref:3000000000 del:1480000000");
    assert(second["cpu_mhz"]==600 && !ring.sustainedLowClock());
    const auto third=next("ref:4000000000 del:1720000000");
    assert(third["cpu_mhz"]==600 && ring.sustainedLowClock());
    fixtureRoot.clear();
}

void watchAcrossSuspend(qint64 sleepDuration,bool beforePublication) {
    QTemporaryDir directory;
    assert(directory.isValid() && qputenv("XDG_RUNTIME_DIR",QFile::encodeName(directory.path())));
    HudPublisher publisher;
    assert(publisher.ready());
    Telemetry collector;
    IncidentRing ring;
    detail::WatchSample frame;
    const auto sample=[&](bool pause) {
        nowUs+=tickUs;
        const auto start=sample_clock::bootMs();
        auto row=reading(95);
        const auto begin=nowUs;
        nowUs+=usPerMs;
        collector.complete(row,begin);
        if (pause) sleepUs+=sleepDuration;
        nowUs+=2*usPerMs;
        return frame.accept(std::move(row),start,ring);
    };
    assert(sample(false) && frame.fresh() && frame.ageMs()==2);
    assert(sample(beforePublication)==!beforePublication);
    if (!beforePublication) {
        assert(ring.sustainedLowClock());
        publisher.publish(frame.row(),frame.recordedBootUs());
        assert(std::string_view(hud::readStatus())!=hud::unavailable);
        sleepUs+=sleepDuration;
    }
    assert(!frame.fresh() && frame.current().isEmpty());
    assert(sessionStatus(frame.row(),frame.ageMs())["ready"]==false);
    assert(!frame.mark(ring,0,0) && !frame.mark(ring,0,0,MarkSource::LowClock));
    assert(ring.rows().empty() && ring.size()==(beforePublication?1U:2U));
    publisher.publish(frame.row(),frame.recordedBootUs());
    assert(std::string_view(hud::readStatus())==hud::unavailable);
    assert(sample(false) && hasEvent(frame.row(),"resume") && !frame.fresh());
    assert(ring.size()==1 && hasEvent(ring.history().back(),"kernel"));
    assert(sample(false) && frame.fresh() && frame.mark(ring,0,0));
    assert(qunsetenv("XDG_RUNTIME_DIR"));
}
}

// All devices, services and counters are in-process fixtures.
namespace ktc {
struct KernelJournal::Impl {};
KernelJournal::KernelJournal(const QString &) {}
KernelJournal::~KernelJournal()=default;
QJsonObject KernelJournal::drain() {
    const QJsonObject event{{"source","journal"},{"boot_id","boot"},{"mono_us",nowUs},{"kind","kernel"}};
    return {{"events",QJsonArray{event}}};
}
struct Limits::Impl {};
Limits::Limits(const QString &) {}
Limits::Limits(const QString &,Clock) {}
Limits::~Limits()=default;
QJsonObject Limits::readPackage(qint64) {return {};}
QJsonObject Limits::read(const QString &,qint64,int segment) {
    const bool ready=counterSegment==segment;
    counterSegment=segment;
    const QJsonObject power{{"state",ready?"valid":"stale"},{"unit","W"},{"source","powercap"}};
    suspendAt(Suspend::DuringLimits);
    return {{"values",QJsonObject{{"cpu_w",ready?QJsonValue(35):QJsonValue()}}},
            {"quality",QJsonObject{{"cpu_w",power}}},{"status",QJsonObject{{"powercap",power.value("state")}}}};
}
QStringList amdFlags(quint32) {return {};}
SystemResources::SystemResources(QString,QString) {}
QString SystemResources::supplyName(bool) const {return {};}
void SystemResources::append(QJsonObject &row,QJsonObject &,bool resumed,QJsonObject *) {
    row["cpu_pct"]=resumed?QJsonValue():QJsonValue(30);
}
namespace energy {
struct Observer::State {};
Observer::Observer()=default;
Observer::~Observer()=default;
void Observer::append(QJsonObject &row,QJsonArray &,bool resumed) {
    if (!resumed) row["energy"]=QJsonObject{{"mono_us",nowUs}};
    suspendAt(Suspend::DuringEnergy);
}
void Observer::reset() {}
void Observer::start(bool) {}
void Observer::refresh() {}
QJsonObject Observer::readNow() {return {};}
bool Observer::initialized() const {return false;}
QJsonObject Observer::current() const {return {};}
void publishRequest(const QJsonObject &) {}
}
}

extern "C" int __real_clock_gettime(clockid_t,timespec *);
extern "C" int __wrap_clock_gettime(clockid_t id,timespec *ts) {
    if (id!=CLOCK_BOOTTIME && id!=CLOCK_MONOTONIC) return __real_clock_gettime(id,ts);
    const auto trigger=id==CLOCK_BOOTTIME?fault:Fault::None;
    if (id==CLOCK_BOOTTIME) {
        if (trigger!=Fault::AlwaysPreempt) fault=Fault::None;
        if (trigger==Fault::FailBoot) return -1;
        if (trigger==Fault::Preempt || trigger==Fault::AlwaysPreempt) nowUs+=pauseUs;
    }
    const auto stamp=nowUs+(id==CLOCK_BOOTTIME?sleepUs:0);
    if (trigger==Fault::CrossMicrosecond) ++nowUs;
    ts->tv_sec=stamp/ktc::usPerSecond;
    ts->tv_nsec=std::chrono::nanoseconds(std::chrono::microseconds(stamp%ktc::usPerSecond)).count();
    return 0;
}
extern "C" bool __real__ZN5QFile4openE6QFlagsIN13QIODeviceBase12OpenModeFlagEE(QFile *,QIODevice::OpenMode);
extern "C" bool __wrap__ZN5QFile4openE6QFlagsIN13QIODeviceBase12OpenModeFlagEE(QFile *file,QIODevice::OpenMode mode) {
    if (file->fileName()=="/proc/sys/kernel/random/boot_id") file->setFileName(bootFile);
    else assert(file->fileName()==replayFile || (!fixtureRoot.isEmpty() && file->fileName().startsWith(fixtureRoot)));
    return __real__ZN5QFile4openE6QFlagsIN13QIODeviceBase12OpenModeFlagEE(file,mode);
}
int main() {
    QTemporaryFile boot;
    assert(boot.open() && boot.write("boot")==4 && boot.flush());
    bootFile=boot.fileName();
    for (const auto stage:{Suspend::BeforeComplete,Suspend::DuringLimits,Suspend::DuringEnergy})
        verify(stage);
    checkClockFaults();
    cppcAcrossSuspend();
    for (const bool before:{false,true}) {
        watchAcrossSuspend(longSleepUs,before);
        watchAcrossSuspend(pauseUs,before);
    }
}
