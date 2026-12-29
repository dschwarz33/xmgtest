#include "benchmark.hpp"
#include "thermalcurve.hpp"

#include <QJsonDocument>
#include <cassert>
#include <cmath>
#include <limits>

namespace {
using ktc::benchmark;
using ktc::compareRuns;
using ktc::thermal::Curve;
using ktc::thermal::Signal;

QJsonObject plan(int id) {
    return {{"mode","cooling"},{"baseline_s",2},{"load_s",2},{"measure_s",3},{"cooldown_s",2},
            {"machine","test"},{"power_source","AC"},{"intake_source","external"},{"workload","controlled"},
            {"workload_version","1"},{"load_point","fixed"},{"setup","fixture"},{"firmware","test"},
            {"kernel","test"},{"driver","test"},{"block_id",QString::number(id)},{"throughput_unit","items/s"},
            {"baseline_span_k",2},{"temp_span_k",2},{"power_span_w",4},{"rpm_span",200},{"intake_span_k",1},
            {"baseline_match_k",2},{"power_match_w",3},{"rpm_match",150},{"intake_match_k",1},
            {"stationary_basis","stable test fixture"},{"max_half_drift_k",0.25},{"technical_tolerance_k",2}};
}

ktc::Samples rows(int id, double temperature) {
    ktc::Samples out;
    for (int i=0;i<=18;++i) {
        const bool loaded=i>=4 && i<14;
        const auto stamp=1000000+i*500000;
        QJsonObject s{{"session_id",QString::number(id)},{"boot_id","boot"},{"mono_us",stamp},
            {"segment",0},{"seq",i+1},{"profile","balanced"},{"fan_mode","mainboard"},{"fan_errno",0},
            {"cpu_epp","balance_power"},{"cpu_boost",true},{"ac_online",true},{"cpu_c",loaded?temperature:45.},
            {"gpu_c",loaded?57:40},{"cpu_w",45},{"gpu_w",90},{"ambient_c",20},{"throughput",loaded?200:0},
            {"fans",QJsonObject{{"ktc_xmg fan1",3000},{"ktc_xmg fan2",3200}}}};
        QJsonObject q;
        for (const auto &k:QStringList{"cpu_c","gpu_c","cpu_w","gpu_w","ambient_c","throughput","fan_errno",
                 "profile","fan_mode","cpu_epp","cpu_boost","ac_online","fans.ktc_xmg fan1","fans.ktc_xmg fan2"}) {
            const auto unit=k.endsWith("_c")?"°C":k.endsWith("_w")?"W":k.startsWith("fans.")?"rpm":
                k=="throughput"?"items/s":k=="fan_errno"?"count":k=="cpu_boost" || k=="ac_online"?"bool":"text";
            q[k]=QJsonObject{{"mono_us",stamp},{"age_ms",0},{"state","valid"},{"unit",unit},{"source","fixture"}};
        }
        s["quality"]=q;
        out.push_back(s);
    }
    return out;
}

QJsonObject run(int id,double c) {
    const auto r=benchmark(plan(id),rows(id,c));
    assert(r["ok"]==true && r["comparable"]==true && r["stationary_protocol_met"]==true);
    assert(r["thermal_curve"].toObject()["verified"]==true);
    return r;
}

QJsonArray group(int first,double centre) {
    return {run(first,centre-1),run(first+1,centre),run(first+2,centre+1)};
}

void bins() {
    Curve c(0,1000,2000,3000);
    c.add(Signal::CpuC,-1,-500,0);
    c.add(Signal::CpuC,60,0,375);
    c.add(Signal::CpuC,80,375,900);
    c.add(Signal::CpuC,40,900,3100);
    c.add(Signal::GpuC,45,0,2999);
    const auto data=c.result();
    const auto cpu=data["cpu_c"].toArray();
    assert(cpu.size()==ktc::thermal::binCount);
    assert(cpu[0]==60 && cpu[1]==70 && cpu[2]==80 && cpu[3]==64 && cpu.last()==40);
    assert(!data.contains("gpu_c") && data["verified"]==false);
    assert(run(1,60)["thermal_curve"].toObject()["cpu_c"].toArray()==QJsonArray({60,60,60,60,60,60,60,60,45,45,45,45}));

    auto s=rows(1,60);
    for (auto &r:s) {
        auto quality=r["quality"].toObject();
        auto power=quality["cpu_w"].toObject();
        power["source"]="powercap";
        power["interval_us"]=500000;
        quality["cpu_w"]=power;
        r["quality"]=quality;
    }
    // The powercap reading at 2.5 seconds describes [2.0,2.5).
    s[5]["cpu_w"]=54;
    auto t=benchmark(plan(1),s)["thermal_curve"].toObject();
    assert(t["verified"]==true && t["cpu_w"].toArray()[0]==54 && t["cpu_w"].toArray()[1]==45);
    // The very first baseline sample primes the cumulative energy counter.
    s.front()["cpu_w"]=QJsonValue::Null;
    assert(benchmark(plan(1),s)["thermal_curve"].toObject()["verified"]==true);
    s[5]["cpu_w"]=QJsonValue::Null;
    t=benchmark(plan(1),s)["thermal_curve"].toObject();
    assert(!t.contains("cpu_w") && t["verified"]==false);
    for (const auto &key:QStringList{"cpu_epp","cpu_boost","ac_online"}) {
        auto changed=rows(1,60);
        changed[4][key]=key=="cpu_epp"?QJsonValue("performance"):QJsonValue(false);
        assert(benchmark(plan(1),changed)["thermal_curve"].toObject()["verified"]==false);
    }
    auto stale=rows(1,60);
    auto q=stale[5]["quality"].toObject();
    auto fan=q["fans.ktc_xmg fan1"].toObject();
    fan["cache_ms"]=5000;
    q["fans.ktc_xmg fan1"]=fan;
    stale[5]["quality"]=q;
    assert(benchmark(plan(1),stale)["thermal_curve"].toObject()["verified"]==false);
}

void decisions() {
    const auto clean=group(1,60), warm=group(4,66), old=group(7,68);
    QJsonObject request{{"reference",clean},{"current",warm}};
    const auto check=[&] {
        const auto result=compareRuns(request);
        assert(result["ok"]==true);
        return result["cooling_check"].toObject();
    };
    assert(check()["state"]=="warning");
    request["degraded"]=old;
    const auto alarm=check();
    assert(alarm["state"]=="warning");
    assert(std::abs(alarm["distance_clean_k"].toDouble()-6/std::sqrt(3.))<1e-8);
    assert(std::abs(alarm["distance_degraded_k"].toDouble()-2/std::sqrt(3.))<1e-8);
    assert(std::abs(alarm["separation_k"].toDouble()-8/std::sqrt(3.))<1e-8);
    request["current"]=QJsonArray{run(4,66)};
    assert(check()["state"]=="repeat");
    request["current"]=QJsonArray{run(4,61)};
    assert(check()["state"]=="inconclusive");
    request["current"]=group(4,59);
    assert(check()["state"]=="inconclusive");
    request["current"]=QJsonArray{run(4,59.9),run(5,60.1),run(6,60)};
    assert(check()["state"]=="clear");
    request["current"]=group(4,64);
    assert(check()["state"]=="inconclusive");
    request["current"]=group(4,65);
    // One current curve is exactly equidistant even though the centroid is not.
    assert(check()["state"]=="inconclusive");
    request["current"]=warm;
    request["degraded"]=group(7,60);
    assert(check()["state"]=="inconclusive");
    request["degraded"]=warm;
    assert(check()["state"]=="unavailable");
    request["degraded"]=QJsonArray{};
    assert(compareRuns(request)["ok"]==false);
    request["degraded"]=old;
    for (const auto &key:QStringList{"thermal_curve","phases","half_drift_k","stationary_protocol_met"}) {
        auto current=warm;
        auto bad=current.first().toObject();
        bad.remove(key);
        current[0]=bad;
        request["current"]=current;
        assert(check()["state"]=="unavailable");
    }
    for (const auto &key:QStringList{"gpu_w","fan1_rpm","cpu_c","gpu_c","cpu_epp","cpu_boost","verified"}) {
        auto bad=warm.first().toObject();
        auto curve=bad["thermal_curve"].toObject();
        if (curve[key].isArray()) {
            auto v=curve[key].toArray();
            v[key.endsWith("_c")?4:0]=key=="fan1_rpm"?4000:100;
            curve[key]=v;
        } else curve[key]=key=="cpu_epp"?QJsonValue("performance"):QJsonValue(false);
        bad["thermal_curve"]=curve;
        request["current"]=QJsonArray{bad,warm[1],warm[2]};
        assert(check()["state"]=="unavailable");
    }
    // Alternating implausible values preserve both the mean and half drift.
    auto altered=warm.first().toObject();
    auto curve=altered["thermal_curve"].toObject();
    auto values=curve["cpu_c"].toArray();
    for (int i=4;i<8;++i) values[i]=i%2?75:55;
    curve["cpu_c"]=values;
    altered["thermal_curve"]=curve;
    request["current"]=QJsonArray{altered,warm[1],warm[2]};
    assert(check()["state"]=="unavailable");
    // The baseline shift explains most of the difference in the two
    // absolute temperatures. The curve separation itself is too small.
    auto near=group(7,64.5);
    for (int i=0;i<near.size();++i) {
        auto r=near.at(i).toObject();
        auto m=r["metrics"].toObject();
        m["baseline_cpu_c"]=47;
        r["metrics"]=m;
        near[i]=r;
    }
    request["current"]=warm;
    request["degraded"]=near;
    assert(check()["state"]=="inconclusive");
    request["degraded"]=old;
    auto simulated=warm.first().toObject();
    simulated["simulation"]=true;
    request["current"]=QJsonArray{simulated,warm[1],warm[2]};
    assert(check()["state"]=="unavailable");
    request["current"]=warm;
    request["degraded"]=old;
    const auto roundTrip=QJsonDocument::fromJson(QJsonDocument(request).toJson()).object();
    assert(compareRuns(roundTrip)["cooling_check"].toObject()==alarm);
}
} // namespace
int main() {
    bins();
    decisions();
}
