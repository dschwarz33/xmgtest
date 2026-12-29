#include "profilecompare.hpp"
#include "capture.hpp"
#include "benchmark.hpp"
#include "telemetry.hpp"
#include <QCoreApplication>
#include <QDateTime>
#include <QFile>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <cassert>
#include <cmath>

namespace {
using namespace ktc;
using namespace ktc::comparison;
const QString a="xmg-leistung",b="balanced";

QString timestamp(int index,int seconds=0) {
    return QDateTime::fromString("2026-12-16T11:00:00.000Z",Qt::ISODateWithMs)
        .addSecs(index*60+seconds).toString(Qt::ISODateWithMs);
}

QJsonObject fixture(int index,bool isA) {
    return {{"ok",true},{"session",QString::number(index)},{"start",timestamp(index)},{"end",timestamp(index,10)},
            {"tuned",isA?a:b},{"workload","cpu"},{"conditions","same"},{"selection",isA?"xmg":"balanced"},
            {"cpu_mib_s",isA?110:100}};
}
QJsonObject state(bool active) {
    const QJsonObject policy{{"id","policy12"},{"cpus","7 12"},{"driver","amd-pstate-epp"},
        {"governor","powersave"},{"epp",active?"performance":"balance_performance"},{"min_khz",600000},
        {"max_khz",5460000},{"boost",true}};
    const auto holds=active?QJsonArray{QJsonObject{{"ApplicationId","xmg-thermik"},{"Profile","performance"}}}:QJsonArray{};
    return {{"ac_online",true},{"energy",QJsonObject{{"owner",":1.7"},{"tuned_owner",":1.8"},
        {"active",active?"performance":"balanced"},{"tuned",active?a:b},{"expected_tuned",active?a:b},{"verification","partial"},{"holds",holds}}},
        {"cpu_policy",QJsonObject{{"state","valid"},{"coverage","complete"},{"policies",QJsonArray{policy}}}}};
}

void sequencing() {
    Plan p{":1.7",":1.8",a,b,"cpu","table","hash",standardPairs};
    std::atomic_bool stop=false;
    bool held=false;
    int cleanup=0,seals=0,called=0;
    QString order;
    auto read=[&]{return state(held);};
    auto enter=[&](bool requested) {
        assert(!held);
        held=requested;
        order+=held?'A':'B';
        return QString{};
    };
    auto trial=[&](bool requested,int index) {
        ++called;
        assert(requested==held);
        return fixture(index,requested);
    };
    auto release=[&] {
        held=false;
        ++cleanup;
        return QString{};
    };
    Operations ops{read,enter,trial,release};
    auto execute=[&]{
        cleanup=seals=called=0;
        stop=false;
        order.clear();
        const auto report=sequence(p,ops,stop,[&]{assert(!held);++seals;});
        assert(seals==1);
        return report;
    };
    auto result=execute();
    assert(result["ok"]==true && order=="ABBAABBA" && cleanup==8 && called==8);
    assert(result["pairs"]==4 && result["channels"].toArray().first().toObject()["winner"]=="A");
    p.a=p.b;
    assert(execute()["ok"]==false && !cleanup && !called);
    p.a=a;
    ops.read=[&]{auto s=read();s["ac_online"]=false;return s;};
    assert(execute()["ok"]==false && !cleanup && !called);
    ops.read=[&]{auto s=read();auto e=s["energy"].toObject();e["owner"]=":1.99";s["energy"]=e;return s;};
    assert(execute()["ok"]==false && !cleanup && !called);
    ops.read=[&]{auto s=read();auto e=s["energy"].toObject();e["holds"]=QJsonArray{"foreign"};s["energy"]=e;return s;};
    assert(execute()["ok"]==false && !cleanup && !called);
    ops.read=[&]{auto s=read();auto e=s["energy"].toObject();e.remove("expected_tuned");s["energy"]=e;return s;};
    assert(execute()["ok"]==false && !cleanup && !called);
    ops.read=read;
    ops.enter=[&](bool side){enter(side);stop=true;return QString{};};
    assert(execute()["ok"]==false && cleanup==1 && !called);
    ops.enter=[&](bool side){enter(side);return QString("late confirmation");};
    assert(execute()["ok"]==false && cleanup==1 && !called);
    ops.enter=enter;
    ops.trial=[&](bool side,int index){stop=true;return trial(side,index);};
    assert(execute()["ok"]==false && cleanup==1 && called==1);
    ops.trial=[](bool,int) -> QJsonObject {throw 1;};
    assert(execute()["ok"]==false && cleanup==1 && !called);
    ops.trial=trial;
    ops.returnToBaseline=[&]{release();return QString("manual selection");};
    result=execute();
    assert(result["ok"]==false && cleanup==1 && called==1 && result["message"].toString().contains("manual selection"));
    ops.returnToBaseline=release;
    ops.read=[&]{auto s=read();if(cleanup) s["ac_online"]=false;return s;};
    assert(execute()["ok"]==false && cleanup==1 && called==1);
}

void outcomes() {
    QList<QJsonObject> runs;
    const auto report=[&]{return statistics(runs,a,b);};
    auto metric=[&]{return report()["channels"].toArray().first().toObject();};
    const QString schedule="ABBAABBA";
    for (int i=0;i<schedule.size();++i) runs<<fixture(i,schedule[i]=='A');
    const auto original=runs;
    assert(metric()["winner"]=="A" && metric()["median"]==10 && metric()["spread"]==0);
    assert(statistics(runs,a,a)["ok"]==false);
    runs[7]["cpu_mib_s"]=99;
    assert(metric()["winner"]=="open" && metric()["spread"]==5.5);
    runs=original;
    const QList<int> values{100,109,110,119};
    for (int i=0;i<schedule.size();++i) runs[i]["cpu_mib_s"]=values[i/2]+(schedule[i]=='A');
    assert(metric()["winner"]=="open" && metric()["median"]==1 && metric()["repeat"].toDouble()>7.7);
    runs=original;
    runs[0]["conditions"]="different workload";
    assert(report()["ok"]==false);
    runs=original;
    runs[0]["session"]=runs[1].value("session");
    assert(report()["ok"]==false);
    runs=original;
    runs[0]["tuned"]=b;
    assert(report()["ok"]==false);
    runs=original;
    runs.removeLast();
    assert(report()["ok"]==false);
    runs=original.mid(0,2);
    assert(metric()["winner"]=="open" && metric()["spread"].isNull());
    runs=original;
    for (auto &run:runs) {
        run["workload"]="combined";
        run["gpu_gflops"]=run["tuned"]==a?400:500;
    }
    assert(report()["conflict"]==true && report()["channels"].toArray().size()==2);
    for (auto &run:runs) {
        run["workload"]="game";
        run["p99_ms"]=run["tuned"]==a?10:17;
        run["frame_source"]=run.value("session");
    }
    assert(metric()["winner"]=="A" && metric()["median"]==7);
}

QJsonObject sample(int index,int second,bool active) {
    const qint64 stamp=(second+1)*usPerSecond;
    auto row=state(active);
    QJsonObject q;
    const auto add=[&](const QString &key,QJsonValue value,QString source="fixture",QString unit={}) {
        row[key]=value;
        q[key]=QJsonObject{{"unit",unit.isEmpty()?expectedUnit(key):unit},{"state","valid"},{"source",source},
                           {"mono_us",stamp},{"age_ms",0}};
    };
    auto e=row["energy"].toObject();
    e["mono_us"]=stamp;
    e["age_ms"]=0;
    row["energy"]=e;
    auto cpu=row["cpu_policy"].toObject();
    for (const auto *field:{"mono_us","full_mono_us","end_us"}) cpu[field]=stamp;
    cpu["age_ms"]=0;
    auto policy=cpu["policies"].toArray().first().toObject();
    policy["max_mono_us"]=stamp;
    cpu["policies"]=QJsonArray{policy};
    row["cpu_policy"]=cpu;
    add("ac_online",true,"power_supply/AC0");
    add("fan_mode","mainboard");
    add("fan_errno",0);
    add("profile",active?"performance":"balanced","PowerProfiles");
    add("cpu_c",62);
    add("gpu_c",58);
    add("gpu_w",110,"NVML");
    add("cpu_mhz",4400);
    add("gpu_power_cap",true);
    row["schema"]=telemetrySchema;
    row["seq"]=second+1;
    row["boot_id"]="fixture";
    row["session_id"]=QString::number(index);
    row["segment"]=0;
    row["time"]=timestamp(index,second);
    row["begin_us"]=stamp;
    row["mono_us"]=stamp;
    row["elapsed_ms"]=second*millisecondsPerSecond;
    row["events"]=QJsonArray{};
    row["fans"]=QJsonObject{};
    row["extra"]=QJsonObject{};
    if (second>0) {
        add("throughput",active?110:100,"SHA-256","MiB/s");
        add("cpu_w",50,"powercap");
        for (const auto *key:{"cpu_w","throughput"}) {
            auto field=q[key].toObject();
            field["interval_us"]=usPerSecond;
            q[key]=field;
        }
    }
    row["quality"]=q;
    return row;
}
void imported() {
    QTemporaryDir dir;
    QJsonObject host;
    for (const auto *key:{"board","sku","cpu","gpu","bios","ec","software","kernel","nvidia","fan_driver"})
        host[key]="test";
    const QJsonObject protocol{{"load_s",2},{"baseline_s",5},{"measure_s",5},{"cooldown_s",2},
                              {"workload","SHA-256"},{"load_point","1T"},{"workload_version","1"},{"setup","table"},
                              {"mode","system"},{"runner_workload","cpu"},{"power_source","AC0"},
                              {"throughput_unit","MiB/s"},{"simulation",false}};
    for (int i=0;i<2;++i) {
        Samples rows;
        for (int t=0;t<=14;++t) rows.push_back(sample(i,t,!i));
        const auto assessment=benchmark(protocol,rows);
        const auto result=extract(rows,host,protocol,assessment);
        assert(result["ok"]==true);
        assert(result["gpu_enforced_limit_w"].isNull());
        assert(result["cpu_mhz"]==4400 && result["reported_limits"].toObject()["gpu_power_cap"]==5);
        const auto folder=dir.filePath(QString::number(i));
        assert(saveBundle(rows,host,folder).isEmpty());
        QFile file(folder+"/protocol.json");
        assert(file.open(QIODevice::WriteOnly));
        const auto bytes=QJsonDocument(protocol).toJson();
        assert(file.write(bytes)==bytes.size());
        rows[1]["ac_online"]=false;
        assert(extract(rows,host,protocol,assessment)["ok"]==false);
        rows[1]["ac_online"]=true;
        rows[1]["energy"]=QJsonObject{};
        assert(extract(rows,host,protocol,assessment)["ok"]==false);
    }
    const auto report=importFolder(dir.path(),a,b);
    assert(report["ok"]==true && report["pairs"]==1);
    assert(importFolder(dir.path(),a,"throughput-performance")["ok"]==false);
    QFile incomplete(dir.filePath("comparison.json"));
    assert(incomplete.open(QIODevice::WriteOnly));
    assert(incomplete.write(R"({"phase":"Aborted"})")>0);
    incomplete.close();
    assert(importFolder(dir.path(),a,b)["ok"]==false);
    Samples rows;
    for (int t=0;t<=5;++t) {
        auto row=sample(0,t,true);
        if (t>0) {
            auto q=row["quality"].toObject();
            for (const auto *key:{"mango_count","mango_mean_ms"}) {
                row[key]=QString(key)=="mango_count"?100:10;
                q[key]=QJsonObject{{"state","valid"},{"unit",expectedUnit(key)},{"source","MangoHud CSV"},
                    {"age_ms",0},{"mono_us",row.value("mono_us")}};
            }
            row["quality"]=q;
        }
        rows.push_back(row);
    }
    auto game=protocol;
    game["runner_workload"]="game";
    host["mangohud"]=QJsonObject{{"source","MangoHud Classic"},{"matched",500},{"gaps",0},
        {"alignment","manual"},{"sha256","some"},{"p99_ms",12},{"peak_ms",15},{"percentile_method","nearest_rank"}};
    const auto result=extract(rows,host,game,{});
    assert(result["ok"]==true && result["p99_ms"]==12 && result["fps"]==100 && result["frames"]==500);
    rows[2]["mango_count"]=99;
    assert(extract(rows,host,game,{})["ok"]==false);
}
}

int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    sequencing();
    outcomes();
    imported();
}
