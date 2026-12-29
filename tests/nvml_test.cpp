#include "sensors_nvml.hpp"
#include "nvml_fake.hpp"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <cassert>
#include <thread>

namespace {
using namespace std::chrono_literals;
using namespace nvml_test;
using ktc::detail::Nvidia;

thread_local Nvidia::Clock::time_point now{};
void put(const QString &file,const QByteArray &value) {
    assert(QDir().mkpath(QFileInfo(file).absolutePath()));
    QFile f(file);
    assert(f.open(QIODevice::WriteOnly|QIODevice::Truncate));
    assert(f.write(value)==value.size());
}
QJsonObject sample(Nvidia &sensor) {
    QJsonObject out{{"cpu_c",55},{"gpu_mhz",123}};
    sensor.appendTo(out);
    assert(out["cpu_c"]==55);
    return out;
}
void missing(Nvidia &sensor) {
    const auto out=sample(sensor);
    assert(out["gpu_mhz"].isNull() && out["gpu_w"].isNull());
    assert(out["gpu_configured_limit_w"].isNull() && out["gpu_enforced_limit_w"].isNull());
    assert(out["_nvml_states"].toObject()["gpu_w"]=="unavailable");
}
void valid(Nvidia &sensor) {
    const auto out=sample(sensor);
    assert(out["gpu_mhz"]==1500 && out["gpu_w"]==42);
    assert(out["_nvml_states"].toObject()["gpu_fan_pct"]=="unsupported");
}
void recovery(const Nvidia::Runtime &runtime,Fault fault) {
    calls()={};
    const bool initFailure=fault==Fault::Init;
    {
        Nvidia sensor(true,runtime);
        if (!initFailure && fault!=Fault::MissingDevice) valid(sensor);
        const int oldFans=calls().fans, oldClocks=calls().clocks;
        calls().fault=fault;
        missing(sensor);
        // No further calls with a handle known to be stale.
        assert(calls().fans==oldFans);
        if (fault==Fault::Lost || fault==Fault::FieldLost) assert(calls().clocks==oldClocks);
        assert(calls().init==1 && calls().shutdown==(initFailure?0:1));
        calls().fault=Fault::None;
        now+=999ms;
        missing(sensor);
        assert(calls().init==1);
        now+=1ms;
        for (int n=0;n<100;++n) {
            valid(sensor);
            now+=500ms;
        }
        // Unsupported fan readings are tried only once per handle.
        assert(calls().fans==oldFans+1);
        assert(calls().init==2 && calls().handles==(initFailure?1:2));
    }
    assert(calls().shutdown==(initFailure?1:2));
}
void accuracy(Nvidia::Runtime runtime) {
    calls()={};
    now=Nvidia::Clock::time_point{1h};
    calls().wallUs=1'800'000'000'000'000LL;
    runtime.wallNow=[] {return Nvidia::WallClock::time_point{std::chrono::microseconds{calls().wallUs}};};
    Nvidia sensor(true,runtime);
    const auto good=sample(sensor);
    assert(good["gpu_c"]==52 && good["gpu_pct"]==90 && good["gpu_used_mib"]==2000);
    assert(good["gpu_configured_limit_w"]==175 && good["gpu_enforced_limit_w"]==140.5);
    if (supportsFields()) assert(good["gpu_default_limit_w"]==95 && good["gpu_limit_w"]==115);
    if (supportsRequestedLimit()) assert(good["gpu_requested_limit_w"]==158);
    assert(good["gpu_thermal"]==false && good["gpu_power_brake"].isNull());
    if (supportsMemoryV2()) {
        assert(good["gpu_allocated_mib"]==1556 && good["gpu_reserved_mib"]==444);
        assert(calls().legacyMemory==0);
        calls().fault=Fault::InclusiveMemory;
        const auto inclusive=sample(sensor);
        assert(inclusive["gpu_used_mib"]==2000 && inclusive["gpu_allocated_mib"]==1556);
    }
    calls().fault=Fault::BadMemory;
    const auto badMemory=sample(sensor);
    assert(badMemory["gpu_used_mib"].isNull() && badMemory["gpu_allocated_mib"].isNull());
    assert(badMemory["_nvml_states"]["gpu_used_mib"]=="error");
    calls().fault=Fault::BadValues;
    const auto bad=sample(sensor);
    assert(bad["gpu_enforced_limit_w"].isNull() && bad["_nvml_states"]["gpu_enforced_limit_w"]=="error");
    assert(bad["gpu_c"].isNull() && bad["gpu_pct"].isNull());
    assert(bad["_nvml_states"]["gpu_c"]=="error" && bad["_nvml_states"]["gpu_pct"]=="error");
    if (supportsFields()) {
        const qint64 start=std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count();
        assert(good["gpu_instant_w"]==115 && good["_nvml_times"]["gpu_instant_w"]==start-1000);
        calls().fault=Fault::OldField;
        const auto old=sample(sensor);
        assert(old["gpu_instant_w"].isNull() && old["_nvml_states"]["gpu_instant_w"]=="stale");
        assert(old["gpu_limit_w"]==115 && old["_nvml_times"]["gpu_instant_w"]==start-60'000'000);
        calls().fault=Fault::FutureField;
        const auto future=sample(sensor);
        assert(future["gpu_instant_w"].isNull() && future["_nvml_states"]["gpu_instant_w"]=="error");
        calls().fault=Fault::None;
        calls().onFields=[] {calls().wallUs+=1'000'000;};
        const auto jump=sample(sensor);
        assert(jump["gpu_limit_w"].isNull() && jump["_nvml_states"]["gpu_limit_w"]=="stale");
        calls().onFields=[] {now+=50ms;calls().wallUs+=50'000;};
        const auto timing=sample(sensor);
        assert(timing["_nvml_times"]["gpu_mhz"]==start+50'000);
        assert(timing["_nvml_times"]["gpu_w"]==start);
        calls().onFields=nullptr;
    }
    calls().fault=Fault::NoEnforcedLimit;
    const auto partial=sample(sensor);
    assert(partial["gpu_enforced_limit_w"].isNull() && partial["gpu_configured_limit_w"]==175);
    assert(partial["_nvml_states"]["gpu_enforced_limit_w"]=="unsupported");
    const auto attempts=calls().enforced;
    calls().fault=Fault::None;
    assert(sample(sensor)["gpu_enforced_limit_w"].isNull() && calls().enforced==attempts);
    calls().onTemperature=[] {now+=1650ms;};
    const auto delayed=sample(sensor);
    assert(delayed["gpu_w"].isNull() && delayed["_nvml_states"]["gpu_w"]=="stale");
    assert(delayed["gpu_c"].isNull() && delayed["_nvml_states"]["gpu_c"]=="stale");
    calls()={};
    calls().fault=Fault::Legacy;
    Nvidia legacy(true,runtime);
    const auto fallback=sample(legacy);
    assert(fallback["gpu_used_mib"]==2000 && fallback["gpu_allocated_mib"].isNull());
    assert(fallback["_nvml_states"]["gpu_reserved_mib"]=="unsupported");
    assert(fallback["gpu_c"]==52 && calls().legacyTemperature==1 && calls().legacyMemory==1);
}

void backoff(const Nvidia::Runtime &runtime) {
    calls()={};
    Nvidia sensor(true,runtime);
    calls().fault=Fault::MissingDevice;
    int attempts=0;
    for (auto delay:{1s,2s,4s,8s,16s,32s,60s,60s}) {
        missing(sensor);
        ++attempts;
        now+=delay-1ms;
        missing(sensor);
        assert(calls().init==attempts && calls().shutdown==attempts);
        now+=1ms;
    }
    calls().fault=Fault::None;
    valid(sensor);
    calls().fault=Fault::Lost;
    missing(sensor);
    now+=1s;
    calls().fault=Fault::None;
    valid(sensor);
}
}

int main(int argc,char **argv) {
    assert(argc==2);
    QTemporaryDir root;
    assert(root.isValid());
    const Nvidia::Runtime runtime{root.path(),QString::fromLocal8Bit(argv[1]),[]{return now;}};
    assert(QFileInfo(runtime.library).isAbsolute() && QFileInfo(runtime.library).isFile());
    const auto card=root.filePath("class/drm/card1/device/");
    const auto status=card+"power/runtime_status";
    put(card+"vendor","0x10de\n");
    {
        Nvidia sensor(true,runtime);
        missing(sensor); // Power state not exposed yet.
        now+=1s;
        for (auto state:{"suspended","suspending","resuming"}) {
            put(status,state);
            missing(sensor);
            assert(calls().init==0);
        }
        put(status,"active");
        valid(sensor);
        put(status,"suspended");
        missing(sensor);
        assert(calls().power==1 && calls().configured==1 && calls().enforced==1);
        put(status,"active");
        calls().fault=Fault::Lost;
        missing(sensor);
        now+=1s;
        put(status,"suspended");
        missing(sensor);
        assert(calls().init==1);
        put(status,"active");
        calls().fault=Fault::None;
        valid(sensor);
        assert(calls().init==2);
    }
    for (const auto fault:{Fault::Init,Fault::MissingDevice,Fault::Lost,Fault::LimitLost,Fault::Uninitialized,Fault::DriverStopped})
        recovery(runtime,fault);
    if (supportsFields()) recovery(runtime,Fault::FieldLost);
    backoff(runtime);
    accuracy(runtime);
    {
        // The CLI and the dashboard have independent sensors. No shared retry timer.
        std::jthread failed([&]{backoff(runtime);});
        std::jthread live([&]{recovery(runtime,Fault::Lost);});
    }
    calls()={};
    const auto pci=root.filePath("bus/pci/devices/0000:01:00.0/");
    put(pci+"vendor","0x10de");
    put(pci+"class","0x030200");
    put(pci+"power/runtime_status","suspended");
    assert(QFile::remove(card+"vendor"));
    Nvidia earlyLogin(true,runtime);
    missing(earlyLogin);
    assert(calls().init==0);
    put(pci+"power/runtime_status","active");
    valid(earlyLogin);
}
