#include "sensors.hpp"
#include "fanlimits.h"

#include <QCoreApplication>
#include <QDir>
#include <QJsonArray>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QScopeGuard>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>

namespace {
struct RpmFixture {
    struct stat target{};
    int reads=0;
    int error=0;
    qint64 firstUs=0;
};
thread_local RpmFixture *fixture=nullptr;
}

// Interpose only on the selected fixture inode. Delegate unrelated reads,
// including inotify and all other channels, to the normal libc call.
extern "C" ssize_t __real_read(int,void *,size_t);
extern "C" ssize_t __wrap_read(int fd,void *bytes,size_t size) {
    struct stat file{};
    if (fixture && !::fstat(fd,&file) && file.st_dev==fixture->target.st_dev &&
        file.st_ino==fixture->target.st_ino && ++fixture->reads==1) {
        fixture->firstUs=ktc::sample_clock::readUs(CLOCK_MONOTONIC);
        errno=fixture->error;
        return -1;
    }
    return __real_read(fd,bytes,size);
}

namespace {
using namespace Qt::StringLiterals;

void require(bool condition, const char *message) {
    if (condition) return;
    std::fprintf(stderr, "Sensor-Test fehlgeschlagen: %s\n", message);
    std::exit(EXIT_FAILURE);
}

void put(const QString &path, const QByteArray &data) {
    require(QDir().mkpath(QFileInfo(path).absolutePath()), "cannot create fixture");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly | QIODevice::Truncate), "cannot open fixture");
    require(file.write(data) == data.size(), "cannot write fixture");
}

void benchmarkReads() {
    QTemporaryDir temp;
    require(temp.isValid(),"RPM fixture directory");
    const auto hw=temp.path()+u"/class/hwmon/hwmon0/"_s;
    const auto second=hw+u"fan2_input"_s;
    put(hw+u"name"_s,KTC_DRIVER);
    put(hw+u"fan1_input"_s,"2100");
    put(second,"2200");
    ktc::Sensors sensors(temp.path());
    std::atomic_bool stop=false;
    RpmFixture f;
    require(!::stat(QFile::encodeName(second),&f.target),"select second RPM input");
    const auto clear=qScopeGuard([] { fixture=nullptr; });
    fixture=&f;
    f.error=EAGAIN;
    const auto row=sensors.readForBenchmark(stop);
    const auto times=ktc::fan_limits::RpmTimes::fromSample(row);
    require(f.reads==2 && row["fans"].toObject()[KTC_DRIVER " fan2"]==2200,
            "one rejected read followed by a fresh value");
    require(times.fan1Us>0 && times.fan1Us<=times.fan2Us && times.fan2Us<=f.firstUs,
            "RPM timestamp remains at the original read");
    f.reads=0;
    f.error=EIO;
    const auto failed=sensors.readForBenchmark(stop);
    require(f.reads==1 && !failed["fans"].toObject().contains(KTC_DRIVER " fan2") &&
            failed["_states"].toObject()["fans." KTC_DRIVER " fan2"]=="unavailable",
            "I/O failure is not retried or replaced by the previous value");
    f.reads=0;
    f.error=EAGAIN;
    stop=true;
    const auto cancelled=sensors.readForBenchmark(stop);
    require(f.reads==1 && !cancelled["fans"].toObject().contains(KTC_DRIVER " fan2"),
            "no retry after cancellation");
    f.reads=0;
    require(sensors.read()["fans"].toObject()[KTC_DRIVER " fan2"]==2200 && f.reads==0,
            "direct control sampler does not enter the retry path");
}

void temperatureReads() {
    QTemporaryDir temp;
    require(temp.isValid(),"read count directory");
    const auto hw=temp.path()+u"/class/hwmon/hwmon0/"_s;
    const auto path=hw+u"temp1_input"_s;
    put(hw+u"name"_s,"k10temp");
    put(hw+u"temp1_label"_s,"Tctl");
    put(path,"54000");
    ktc::Sensors sensors(temp.path());
    const auto check=[&](const QByteArray &text,const QString &state) {
        put(path,text);
        const int fd=::inotify_init1(IN_CLOEXEC|IN_NONBLOCK);
        require(fd>=0,"inotify descriptor");
        const auto close=qScopeGuard([fd]{::close(fd);});
        // Include closes so two adjacent opens cannot be coalesced.
        require(::inotify_add_watch(fd,QFile::encodeName(path),IN_OPEN|IN_CLOSE_NOWRITE)>=0,
                "watch input");
        const auto sample=sensors.read();
        inotify_event event{};
        require(::read(fd,&event,sizeof event)==sizeof event && event.mask==IN_OPEN,"one open");
        require(::read(fd,&event,sizeof event)==sizeof event && event.mask==IN_CLOSE_NOWRITE,"one close");
        require(::read(fd,&event,sizeof event)==-1 && errno==EAGAIN,"no duplicate attribute reads");
        if (state.isEmpty()) require(sample["cpu_c"]==54,"valid temperature");
        else require(sample["cpu_c"].isNull() && sample["_states"].toObject()["cpu_c"]==state,
                     "temperature error matches the original sample");
    };
    check("54000",{});
    check("bad",u"error"_s);
    check("200000",u"error"_s);
    check("",u"unavailable"_s);
}

void addCpu(const QString &cpu, const QByteArray &cache, const QByteArray &group) {
    put(cpu + u"/cache/index3/size"_s,cache);
    put(cpu + u"/cache/index3/shared_cpu_list"_s,group);
    put(cpu + u"/acpi_cppc/nominal_freq"_s,"2500");
    put(cpu + u"/acpi_cppc/nominal_perf"_s,"76");
    put(cpu + u"/acpi_cppc/reference_perf"_s,"76");
    put(cpu + u"/acpi_cppc/feedback_ctrs"_s,"ref:0 del:0\n");
}
} // namespace

int main(int argc, char **argv) {
    QCoreApplication application(argc, argv);
    benchmarkReads();
    temperatureReads();
    QTemporaryDir temp;
    require(temp.isValid(),"temporary directory");
    const auto root = temp.path();
    const auto empty = ktc::Sensors(root).read();
    require(empty.value(u"gpu_c").isNull() && empty.value(u"cpu_c").isNull() &&
            empty.value(u"cpu_mhz").isNull() && empty.value(u"cpu_epp").isNull() &&
            empty.value(u"cpu_boost").isNull(), "missing inputs");
    require(empty.value(u"fans").isObject() && empty.value(u"fans").toObject().isEmpty(),
            "no fans");

    const auto cpu = root + u"/devices/system/cpu/"_s;
    const auto hw = root + u"/class/hwmon/"_s;
    addCpu(cpu + u"cpu0"_s,"32768K","0");
    addCpu(cpu + u"cpu1"_s,"98304K","1-2");
    addCpu(cpu + u"cpu2"_s,"98304K","1-2");
    put(cpu + u"cpufreq/boost"_s,"1\n");
    put(cpu + u"cpu0/cpufreq/energy_performance_preference"_s,"balance_performance\n");
    put(hw + u"hwmon8/name"_s,"k10temp\n");
    put(hw + u"hwmon8/temp1_label"_s,"Tctl");
    put(hw + u"hwmon8/temp1_input"_s,"85375\n");
    put(hw + u"hwmon8/temp3_label"_s,"Tccd1");
    put(hw + u"hwmon8/temp3_input"_s,"78875");
    put(hw + u"hwmon8/temp4_label"_s,"Tccd2");
    put(hw + u"hwmon8/temp4_input"_s,"-274000");
    put(hw + u"hwmon9/name"_s,"nvme");
    put(hw + u"hwmon9/temp1_label"_s,"Composite");
    put(hw + u"hwmon9/temp1_input"_s,"49250");
    put(hw + u"hwmon9/temp2_label"_s,"Sensor 1");
    put(hw + u"hwmon9/temp2_input"_s,"39000");
    put(hw + u"hwmon10/name"_s,"mock");
    put(hw + u"hwmon10/fan1_input"_s,"0");
    put(hw + u"hwmon10/fan2_input"_s,"5644");
    put(hw + u"hwmon10/fan3_input"_s,"-1");

    ktc::Sensors sensor(root);
    const auto first = sensor.read();
    require(first.value(u"cpu_c").toDouble() == 85.375 &&
            first.value(u"ccd1_c").toDouble() == 78.875 &&
            first.value(u"ccd2_c").isNull(), "temperatures and invalid readings");
    require(first.value(u"cpu_mhz").isNull(), "first CPPC sample must be a baseline");
    require(first.value(u"cpu_boost").toBool() &&
            first.value(u"cpu_epp").toString() == u"balance_performance", "CPU policy");
    const auto fans = first.value(u"fans").toObject();
    require(fans == ktc::fanSnapshot(root), "single fan query agrees with sensors");
    const auto states=first.value("_states").toObject();
    require(!states.contains("fans.mock fan1") && states["fans.mock fan3"]=="error",
            "valid zero and invalid RPM have distinct quality");
    require(fans.size() == 2 && fans.value(u"mock fan1").toInt(-1) == 0 &&
            fans.value(u"mock fan2").toInt() == 5644, "valid RPM including a real zero");
    const auto extra = first.value(u"extra").toObject();
    require(extra.size() == 1 && extra.value(u"NVMe 1").toDouble() == 49.25, "SSD composite");

    const auto ref0 = cpu + u"cpu0/acpi_cppc/feedback_ctrs"_s;
    const auto ref1 = cpu + u"cpu1/acpi_cppc/feedback_ctrs"_s;
    const auto ref2 = cpu + u"cpu2/acpi_cppc/feedback_ctrs"_s;
    put(ref0,"ref:1000000000 del:200000000");
    put(ref1,"ref:1000000000 del:1600000000");
    put(ref2,"ref:1000000000 del:1200000000");
    const auto all=sensor.read();
    require(all.value(u"cpu_mhz").toInt()==3500,"median of largest L3 group");
    require(all["core_mhz"].toArray()==QJsonArray({500,4000,3000}),"per CPU by logical index");
    put(ref1,"ref:2000000000 del:1842000000");
    put(ref2,"ref:0 del:0");
    require(sensor.read().value(u"cpu_mhz").toInt() == 605,"clock collapse and counter reset");
    put(ref1,"broken");
    put(hw + u"hwmon10/fan2_input"_s,"unavailable");
    put(cpu + u"cpufreq/boost"_s,"0");
    const auto last = sensor.read();
    require(last["core_mhz"].toArray().at(1).isNull(),"skip missing feedback");
    require(last.value(u"cpu_mhz").isNull(),"missing rate must not show the last value");
    require(last.value(u"fans").toObject().size()==1,"missing fan must not look stopped");
    put(hw + u"hwmon11/name"_s,KTC_DRIVER);
    put(hw + u"hwmon11/fan1_input"_s,"3500");
    put(hw + u"hwmon11/fan2_input"_s,"3400");
    put(hw + u"hwmon10/fan4_input"_s,"3550");
    sensor.refreshHwmon();
    const auto rescanned=sensor.read();
    require(rescanned["fans"].toObject()["mock fan4"]==3550,"manual sensor discovery");
    const auto rpm=ktc::fan_limits::RpmTimes::fromSample(rescanned);
    require(rpm.current(ktc::sample_clock::readUs(CLOCK_MONOTONIC)),"fresh controller RPM after rescan");
    require(last.value(u"cpu_boost").isBool() && !last.value(u"cpu_boost").toBool(),"boost off");

    put(cpu+u"online"_s,"0-2");
    (void)sensor.read();
    addCpu(cpu+u"cpu3"_s,"128000K","3");
    put(cpu+u"online"_s,"0-3");
    const auto changed=sensor.read();
    require(changed["cpu_mhz"].isNull() && changed["core_mhz"].toArray().size()==4,"reseed after hotplug");
    const auto ref3=cpu+u"cpu3/acpi_cppc/feedback_ctrs"_s;
    put(ref3,"ref:1000000000 del:1600000000");
    require(sensor.read()["cpu_mhz"]==4000,"new largest L3 group");
    put(ref3,"ref:2000000000 del:1600000001");
    auto invalid=sensor.read();
    require(invalid["cpu_mhz"].isNull() && invalid["core_mhz"].toArray()[3].isNull(),"never record rounded zero");
}
