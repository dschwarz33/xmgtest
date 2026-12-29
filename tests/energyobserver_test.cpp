#include "energyobserver.hpp"
#include "energy_limits.h"
#include "telemetry.hpp"
#include "profiles.hpp"
#include <QCoreApplication>
#include <cassert>

using namespace ktc;
namespace {
QJsonObject reading(const QString &driver="tuned") {
    return {{"active","performance"},{"owner",":1.9"},{"tuned","child"},
            {"profiles",QJsonArray{QJsonObject{{"Profile","performance"},{"Driver",driver}}}}};
}
QJsonObject line(int n,const QString &epp) {
    return {{"id","policy"+QString::number(n)},{"cpus",QString::number(n)},{"driver","amd-pstate-epp"},
        {"governor","powersave"},{"available_governors","performance powersave"},{"epp",epp},
        {"boost",true},{"min_khz",1480264},{"max_khz",5460527}};
}
void expectations() {
    tuned::Snapshot conf;
    conf.ac["performance"]="child";
    conf.battery["performance"]="battery";
    auto &settings=conf.effective["child"];
    settings={{"cpu/governor","schedutil|powersave"},{"cpu/energy_performance_preference","performance"},{"cpu/boost","1"}};
    auto rows=QJsonArray{line(0,"performance"),line(23,"performance")};
    QJsonObject policy{{"coverage","complete"},{"policies",rows}};
    auto verify=[&](QJsonObject state,QJsonValue ac,const QString &expected) {
        energy::verify(state,policy,ac,conf);
        assert(state["verification"]==expected);
        return state;
    };
    verify(reading(),true,"verified");
    verify(reading(),false,"mismatch");
    verify(reading(),{},"partial");
    verify(reading("other"),true,"partial");
    rows[1]=line(23,"power");
    policy["policies"]=rows;
    assert(verify(reading(),true,"mismatch").value("deviations").toArray()==QJsonArray{"policy23/epp"});
    policy["coverage"]="changed";
    verify(reading(),true,"partial");
    policy["coverage"]="complete";
    settings["cpu/energy_performance_preference"]="${f:dynamic}";
    verify(reading(),true,"partial");
    settings["cpu/energy_performance_preference"]="performance";
    auto entry=line(23,"performance");
    entry.remove("min_khz");
    policy["policies"]=QJsonArray{entry};
    verify(reading(),true,"partial");
    policy["policies"]=QJsonArray{line(23,"performance")};
    settings["acpi/platform_profile"]="performance";
    verify(reading(),true,"partial");
    policy["platform_profile"]="quiet";
    verify(reading(),true,"mismatch");
    policy["state"]="stale";
    verify(reading(),true,"partial");
}
void commands() {
    energy::Observer observer;
    const auto base=monotonicUs();
    QJsonObject row{{"boot_id","boot"},{"mono_us",base}};
    QJsonArray events;
    auto old=ppd::request("manual",":1.2","balanced","performance");
    old["mono_us"]=base;
    auto next=ppd::request("application",":1.3","performance","power-saver");
    next["mono_us"]=base+1;
    auto reply=ppd::outcome(next,true,"power-saver",{});
    reply["reply_us"]=base+3;
    energy::publishRequest(old);
    energy::publishRequest(next);
    auto late=ppd::outcome(old,true,"performance",{});
    late["reply_us"]=base+2;
    energy::publishRequest(late);
    energy::publishRequest(reply);
    energy::publishRequest(reply);
    row["mono_us"]=base+4;
    observer.append(row,events,false);
    assert(row["energy_transitions"].toArray().size()==3);
    assert(row.value("energy_request")["id"]==next["id"]);
    assert(row.value("energy_request")["status"]=="confirmed");
    row={{"mono_us",qint64(base+std::chrono::duration_cast<std::chrono::microseconds>(energy::settleTime).count()+5)}};
    observer.append(row,events,false);
    assert(row.value("energy_request")["status"]=="partial");
    row={{"mono_us",base+6}};
    observer.append(row,events,true);
    observer.append(row,events,false);
    assert(!row.contains("energy_request"));
    for (qsizetype i=0;i<=energy::requestCapacity;++i) energy::publishRequest(next);
    events={};
    observer.append(row,events,false);
    assert(events.first().toObject()["kind"]=="overflow");
}
}
int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    expectations();
    commands();
}
