#include "thermal_notice.hpp"
#include "telemetry.hpp"
#include <QJsonArray>
#include <cassert>

using namespace ktc;
using namespace ktc::thermal_notice;
namespace {
QJsonObject row(qint64 ms,int flags=0,bool gpu=false) {
    const auto now=ms*usPerMs;
    const auto field=[&](const char *unit) {
        return QJsonObject{{"unit",unit},{"source","test"},{"state","valid"},{"mono_us",now},{"age_ms",0}};
    };
    return {{"schema",telemetrySchema},{"mono_us",now},{"amd_status",flags},{"gpu_thermal",gpu},
            {"gpu_power_brake",true},{"gpu_power_cap",true},{"cpu_c",100},{"gpu_c",99},
            {"quality",QJsonObject{{"amd_status",field("bitmask")},{"gpu_thermal",field("bool")},
                                   {"gpu_power_cap",field("bool")},{"gpu_power_brake",field("bool")}}}};
}
}
int main() {
    const Options both{true,true};
    Filter filter;
    // AMD power, current, PROCHOT and unknown bits, GPU power and external
    // brake signals and hot temperatures do not qualify for a notification.
    for (int bit:{0,1,2,3,7,8,9,10,11,12,16,24}) {
        const auto at=bit+1;
        assert(!filter.observe(row(at,1<<bit),both,at*usPerMs).any());
    }
    for (int bit:{4,5,6}) assert(Filter{}.observe(row(50,1<<bit),both,50*usPerMs).amd);
    const auto hot=row(100,16,true);
    assert(!Filter{}.observe(hot,{},100*usPerMs).any());
    assert(!Filter{}.observe(hot,{true,false},100*usPerMs).nvidia);
    assert(!Filter{}.observe(hot,{false,true},100*usPerMs).amd);
    assert(!Filter{}.observe(hot,both,99*usPerMs).any());
    assert(!Filter{}.observe(hot,both,10000*usPerMs).any());
    auto missing=hot;
    missing["quality"]=QJsonObject{};
    assert(!filter.observe(missing,both,100*usPerMs).any());
    const auto rising=filter.observe(row(101,16,true),both,101*usPerMs);
    assert(rising.amd && rising.nvidia && !rising.intel);
    assert(!filter.observe(hot,both,102*usPerMs).any());
    const auto check=[&](qint64 ms,bool on){
        return filter.observe(row(ms,on?16:0,on),both,ms*usPerMs);
    };
    for (int t=1000;t<=12000;t+=500) assert(!check(t,false).any());
    assert(!check(13000,true).any());
    assert(!check(400000,true).any());
    // Unknown data and a gap in delivery never constitute recovery.
    assert(!check(401000,false).any());
    assert(!check(415000,false).any());
    assert(!check(416000,true).any());
    for (int t=417000;t<=428000;t+=500) assert(!check(t,false).any());
    assert(check(429000,true).nvidia);
    Filter processor;
    auto intel=row(1500);
    const auto event=[](qint64 ms) {
        return QJsonObject{{"source","intel_thermal"},{"kind","thermal"},{"mono_us",ms*usPerMs},{"delta",1}};
    };
    intel["events"]=QJsonArray{event(1499),event(1499)};
    assert(processor.observe(intel,both,1500*usPerMs).intel);
    intel=row(2500);
    intel["events"]=QJsonArray{event(2499)};
    assert(!processor.observe(intel,both,2500*usPerMs).any());
    intel["events"]=QJsonArray{event(1)};
    assert(!Filter{}.observe(intel,both,2500*usPerMs).any());
}
