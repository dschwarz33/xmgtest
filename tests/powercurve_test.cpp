#include "powercurve_limits.h"
#include "powertelemetry.hpp"
#include "../driver/xne16a25.h"
#include <QJsonDocument>
#include <cassert>
#include <cmath>
#include <limits>

namespace {
using namespace ktc;
using namespace ktc::curve;

PowerSample watts(qint64 tick,double cpu=60,double gpu=160) {
    const auto stamp=(tick+1)*defaultIntervalMs*usPerMs;
    return {cpu,gpu,stamp,stamp,defaultIntervalMs*usPerMs};
}
QJsonObject sample(qint64 ms,double cpu=60,double gpu=45) {
    return {{"elapsed_ms",ms},{"cpu_c",cpu},{"gpu_c",gpu},
            {"fans",QJsonObject{{KTC_DRIVER " fan1",4000},{KTC_DRIVER " fan2",3900}}}};
}
void encoding() {
    for (auto settings:{gaming(),early(),quiet()}) {
        const auto legacy=toJson(settings);
        assert(!legacy.contains("predictive") && !fromJson(legacy)->predictive);
        settings.predictive=true;
        const auto optIn=toJson(settings);
        assert(optIn["version"]==3 && optIn["predictive"]==true);
        assert(fromJson(QJsonDocument::fromJson(QJsonDocument(optIn).toJson()).object())==settings);
        for (auto bad:{QJsonValue(false),QJsonValue(1),QJsonValue("true"),QJsonValue(),QJsonValue(QJsonValue::Undefined)}) {
            auto copy=optIn;
            copy["predictive"]=bad;
            assert(!fromJson(copy));
        }
        auto mixed=legacy;
        mixed["predictive"]=true;
        assert(!fromJson(mixed));
        auto copy=optIn;
        copy["temperatures"]=toJson(settings.layout==Layout::Quiet?gaming():quiet())["temperatures"];
        assert(!fromJson(copy));
        copy=optIn;
        copy["active"]=true;
        assert(!fromJson(copy));
    }
}

void validation() {
    PowerAssist a;
    auto next=[&](qint64 i,double cpu,double gpu) {
        const auto p=watts(i,cpu,gpu);
        return a.update(p,p.cpuUs);
    };
    assert(next(1,30,60)==0);
    assert(next(2,70,160)==0);
    assert(next(3,30,60)==0); // One burst must not trigger assistance.
    assert(next(4,50,50)==0);
    assert(next(5,41,60)==0);
    assert(next(6,60,85)==1);
    assert(next(7,40,150)==5);
    assert(next(8,50,160)==9);
    assert(next(9,60,170)==11);
    assert(next(10,100,200)==12);
    assert(next(11,20,60)==0);

    const auto check=[](PowerSample p,qint64 now) {
        PowerAssist b;
        assert(b.update(watts(1),watts(1).cpuUs)==0);
        assert(b.update(p,now)==0 && !b.extra());
        assert(b.update(watts(4),watts(4).cpuUs)==0);
        assert(b.update(watts(5),watts(5).cpuUs)==12);
    };
    const auto normal=watts(2);
    const auto now=normal.cpuUs;
    for (const auto w:{-1.,0.,std::nan(""),std::numeric_limits<double>::infinity(),1e10}) {
        check(watts(2,w,160),now);
        check(watts(2,60,w),now);
    }
    check(watts(2,power_limits::plausibleCpuW+1,160),now);
    check(watts(2,60,power_limits::plausibleGpuW+1),now);
    check(normal,now-1);
    check(normal,now+power_limits::maxAge.count()+1);
    check(normal,std::numeric_limits<qint64>::min());
    check(watts(1),now);
    for (auto field:{&PowerSample::cpuUs,&PowerSample::gpuUs}) {
        for (auto bad:{std::numeric_limits<qint64>::min(),qint64{0},watts(1).cpuUs,now+1}) {
            auto p=normal;
            p.*field=bad;
            check(p,now);
        }
    }
    for (auto bad:{power_limits::minInterval.count()-1,power_limits::maxAge.count()+1}) {
        auto p=normal;
        p.intervalUs=bad;
        check(p,now);
    }
    auto skew=normal;
    skew.cpuUs+=power_limits::maxSkew.count()+1;
    check(skew,skew.cpuUs);
    PowerAssist gap;
    assert(gap.update(watts(1),watts(1).cpuUs)==0);
    assert(gap.update(watts(4),watts(4).cpuUs)==0);
    assert(gap.update(watts(5),watts(5).cpuUs)==12);
    assert(!gap.update({},watts(6).cpuUs) && !gap.extra());
    assert(!gap.update(watts(5),watts(6).cpuUs) && !gap.extra());
    assert(gap.update(watts(7),watts(7).cpuUs)==0);
}

QJsonObject completed(qint64 tick) {
    const auto p=watts(tick);
    QJsonObject cpu{{"mono_us",p.cpuUs},{"source","powercap"},{"state","valid"},
                    {"unit","W"},{"age_ms",0},{"interval_us",p.intervalUs}};
    QJsonObject gpu{{"mono_us",p.gpuUs},{"source","NVML"},{"state","valid"},{"unit","W"},{"age_ms",0}};
    return {{"schema",telemetrySchema},{"cpu_w",p.cpuW},{"gpu_w",p.gpuW},{"mono_us",p.cpuUs},
            {"quality",QJsonObject{{"cpu_w",cpu},{"gpu_w",gpu}}}};
}

void metadata() {
    QJsonObject raw{{"gpu_w",160},{"_times",QJsonObject{{"gpu_w",123}}},
                    {"_states",QJsonObject{{"gpu_w","valid"}}}};
    assert(rawGpuPower(raw) && rawGpuPower(raw)->stampUs==123);
    for (const auto key:{"_times","_states","gpu_w"}) {
        auto bad=raw;
        bad.remove(key);
        assert(!rawGpuPower(bad));
    }
    raw["_states"]=QJsonObject{{"gpu_w","stale"}};
    assert(!rawGpuPower(raw));
    const auto row=completed(2);
    assert(completedPower(row) && completedPower(row)->cpuUs==watts(2).cpuUs);
    for (auto key:{"cpu_w","gpu_w","mono_us","quality","schema"}) {
        auto bad=row;
        bad.remove(key);
        assert(!completedPower(bad));
    }
    for (auto key:{"cpu_w","gpu_w"}) {
        for (auto attr:{"source","unit","state","mono_us","age_ms"}) {
            auto bad=row;
            auto quality=bad["quality"].toObject();
            auto q=quality[key].toObject();
            q[attr]="stale";
            quality[key]=q;
            bad["quality"]=quality;
            assert(!completedPower(bad));
        }
    }
    auto skipped=row;
    skipped["skipped_intervals"]=1;
    assert(!completedPower(skipped));
}

void control() {
    auto settings=gaming();
    settings.fan2=early().fan2;
    settings.predictive=true;
    Controller c;
    const Duty base{70,84}, elevated{82,96}, full{100,100};
    auto tick=[&](qint64 i) {
        const auto ms=i*defaultIntervalMs;
        return c.update(settings,sample(ms),ms,completedPower(completed(i)),watts(i+1).cpuUs);
    };
    assert(tick(1)==base && tick(2)==elevated);
    assert(tick(3)==elevated); // No compounding, even under sustained load.
    // This section exercises the requested curve before a device handoff.
    // A real START instead acknowledges 100 %, covered in invariant().
    assert((c.update(settings,sample(2000),2000)==Duty{81,95} && !c.powerExtra()));
    assert((tick(5)==Duty{80,94} && c.powerExtra()==0));
    assert(tick(6)==elevated);
    assert(c.update(settings,sample(3500,85),3500)==full);
    c.reset();
    assert(tick(8)==base);
    assert(!c.acknowledge(elevated,4000)); // START must confirm full speed.
    assert(!tick(9));
    c.reset();
    assert(tick(10)==base);
    auto hot=sample(5500);
    hot["gpu_thermal"]=true;
    assert(c.update(settings,hot,5500)==full);
    c.reset();
    assert(tick(12)==base);
    auto failed=sample(6500);
    failed["cpu_c"]=QJsonValue();
    assert(!c.update(settings,failed,6500,watts(13),watts(13).cpuUs));
    assert(!tick(14));
    c.reset();
    assert(tick(1)==base && c.acknowledge(full,500));
    assert(tick(2)==full && !c.acknowledge(elevated,1000)); // Bad STEP during startup hold.
    assert(!tick(3));
    c.reset();
    assert(tick(15)==base);
    failed=sample(8000);
    failed["fans"]=QJsonObject{};
    assert(!c.update(settings,failed,8000,watts(16),watts(16).cpuUs));
}

void invariant() {
    // Identical thermal input and simulated acknowledgements in both paths.
    // An intermittent watt sensor can never reduce either fan's protection.
    for (auto base:{gaming(),early(),quiet()}) {
        auto enabled=base;
        enabled.predictive=true;
        Controller normal,assisted;
        const Duty full{100,100};
        int raised=0;
        for (int i=0;i<600;++i) {
            const auto t=i*defaultIntervalMs;
            const auto temperature=45+(i/5)%50;
            auto row=sample(t,temperature);
            const auto p=i%9 ? std::optional(watts(i)) : std::nullopt;
            auto a=normal.update(base,row,t,p,watts(i+1).cpuUs);
            auto b=assisted.update(enabled,row,t,p,watts(i+1).cpuUs);
            assert(a && b && !normal.powerExtra());
            assert(b->fan1>=a->fan1 && b->fan2>=a->fan2 && b->fan1<=100 && b->fan2<=100);
            if (temperature>=85) assert(*b==full);
            if (*a!=*b) ++raised;
            assert(normal.acknowledge(i?*a:full,t));
            assert(assisted.acknowledge(i?*b:full,t));
        }
        assert(raised>0);
    }
}
}
int main() {
    encoding();
    validation();
    metadata();
    control();
    invariant();
}
