#include "quality.hpp"
#include "sessionlimits.h"
#include "capture.hpp"
#include "session.hpp"
#include <QCoreApplication>
#include <QTemporaryDir>
#include <QFile>
#include <QJsonDocument>
#include <cassert>
using namespace ktc;
// Guard the actual CLI dispatch against allocating a full capture. A process
// RSS limit would also count unrelated Qt and sanitizer allocations.
static int materializations=0;
Capture realReplay(const QString &,const QByteArray &) asm("__real__ZN3ktc6replayERK7QStringRK10QByteArray");
Capture wrappedReplay(const QString &,const QByteArray &) asm("__wrap__ZN3ktc6replayERK7QStringRK10QByteArray");
Capture wrappedReplay(const QString &path,const QByteArray &fingerprint) {
    ++materializations;
    return realReplay(path,fingerprint);
}
namespace {
void checkReplayCommand(const QString &path) {
    const auto before=materializations;
    const auto report=analyze("replay",{path});
    assert(materializations==before);
    const auto full=replay(path);
    assert(materializations==before+1);
    assert(report==describeCapture(full));
    if (!full.error.isEmpty()) {
        // Even a failure after the final row invalidates every partial result.
        assert(report["ok"]==false && !report.contains("summary") && !report.contains("last"));
        return;
    }
    assert(report["ok"]==true && report["samples"].toInteger()==qint64(full.rows.size()));
    assert(report["summary"]==summary(full.rows) && report["gameplay"]==gameplaySummary(full.rows));
    assert(report["last"]==full.rows.back() && report["host"]==full.host);
}

QJsonObject point(int seconds,QString boot="a",int segment=0) {
    const qint64 us=usPerSecond*seconds;
    auto row=makeSample({{"cpu_c",77.5},{"cpu_mhz",603},{"gpu_c",70},{"gpu_power_cap",true},
                      {"gpu_power_brake",true},{"fans",QJsonObject{}},{"extra",QJsonObject{}}},
                       "balanced",seconds*1000);
    QJsonObject q;
    for (const auto &key:{"cpu_c","gpu_c","cpu_mhz","gpu_power_cap","gpu_power_brake","profile"})
        q[key]=QJsonObject{{"unit",expectedUnit(key)},{"state","valid"},{"age_ms",0},{"source","fixture"},{"mono_us",us}};
    row["quality"]=q;row["schema"]=telemetrySchema;row["seq"]=seconds;
    row["session_id"]="session";row["mono_us"]=us;row["begin_us"]=us;
    row["segment"]=segment;row["boot_id"]=boot;
    row["events"]=QJsonArray{};
    return row;
}

void qualityChecks(const QTemporaryDir &tmp) {
    auto row=point(61);
    const auto at=row["mono_us"].toInteger();
    auto metadata=row["quality"].toObject();
    auto annotate=[&](const QString &key,int age) {
        metadata[key]=QJsonObject{{"unit",expectedUnit(key)},{"state","valid"},
            {"age_ms",age},{"source","fixture"},{"mono_us",at-age*usPerMs}};
    };
    constexpr int oldMs=60*millisecondsPerSecond;
    annotate("cpu_mhz",oldMs);
    annotate("gpu_thermal",oldMs);
    row["gpu_thermal"]=true;
    row["quality"]=metadata;
    assert(!quality::usable(row,"cpu_mhz") && !quality::usable(row,"gpu_thermal"));
    const auto stats=summary({row});
    assert(stats["cpu_below_1ghz_samples"].isNull() && stats["gpu_thermal_samples"].isNull());
    // Replay may retain the raw values for diagnostics, but must downgrade
    // both expired states before any consumer can count them.
    const auto path=tmp.filePath("old.jsonl");
    QString error;
    assert(saveSamples({row},path,error));
    checkReplayCommand(path);
    const auto loaded=replay(path);
    assert(loaded.error.isEmpty() && loaded.rows.size()==1);
    const auto &back=loaded.rows.front();
    assert(back["quality"]["cpu_mhz"]["state"]=="stale");
    assert(back["quality"]["gpu_thermal"]["state"]=="stale");
    assert(back["diagnoses"].toArray().size()==2); // Only power_cap and power_brake.
    assert(summary(loaded.rows)["gpu_thermal_samples"].isNull());
    int remaining=curve::maxAgeMs;
    const auto view=quality::liveView(row,remaining);
    assert(view["cpu_c"]==77.5 && !view.contains("cpu_mhz") && !view.contains("gpu_thermal"));
    assert(row["gpu_thermal"]==true && row.value("quality")["gpu_thermal"]["state"]=="valid");

    // Different source periods and cache budgets, including time spent
    // in the delivery queue. The next expiry is before the whole row expires.
    constexpr auto fan="fans.ktc_xmg fan1";
    row["fans"]=QJsonObject{{"ktc_xmg fan1",2300}};
    row["extra"]=QJsonObject{{"SSD",43}};
    annotate(fan,400);
    auto rpm=metadata.value(fan).toObject();
    rpm["cache_ms"]=1000;
    metadata[fan]=rpm;
    annotate("extra.SSD",5500);
    annotate("profile",10500);
    annotate("cpu_c",1400);
    row["quality"]=metadata;
    remaining=curve::maxAgeMs;
    const auto fresh=quality::liveView(row,remaining);
    assert(fresh["fans"]["ktc_xmg fan1"]==2300 && remaining==101);
    assert(quality::usable(row,fan,100) && !quality::usable(row,fan,101));
    remaining=curve::maxAgeMs-200;
    const auto late=quality::liveView(row,remaining);
    assert(!late.contains("cpu_c") && late["gpu_c"]==70);
    assert(late["fans"].toObject().isEmpty() && late["profile"]=="balanced");
    assert(late["extra"]["SSD"]==43);
    remaining=0;
    assert(quality::liveView(row,remaining).isEmpty());

    // A tighter per-source deadline is allowed, extending it from a file is not.
    rpm["max_age_ms"]=1200;
    metadata[fan]=rpm;
    row["quality"]=metadata;
    assert(!quality::usable(row,fan));
    rpm["max_age_ms"]=oldMs;
    metadata[fan]=rpm;
    row["quality"]=metadata;
    assert(!quality::usable(row,fan));

    auto idle=point(1);
    metadata=idle["quality"].toObject();
    auto channel=metadata["cpu_mhz"].toObject();
    channel["source"]="CPPC";
    metadata["core_mhz"]=channel;
    idle["core_mhz"]=QJsonArray{QJsonValue(),QJsonValue()};
    idle["quality"]=metadata;
    const auto idlePath=tmp.filePath("idle.jsonl");
    assert(saveSamples({idle},idlePath,error));
    const auto idleReplay=replay(idlePath);
    assert(idleReplay.error.isEmpty() && idleReplay.rows.size()==1);
    assert(idleReplay.rows.front()["quality"]["core_mhz"]["state"]=="unavailable");
    assert(!quality::usable(idleReplay.rows.front(),"core_mhz"));
    const auto roundtrip=tmp.filePath("idle-roundtrip.jsonl");
    assert(saveSamples(idleReplay.rows,roundtrip,error));
    assert(replay(roundtrip).error.isEmpty());

    auto future=point(2);
    future["energy"]=QJsonObject{{"mono_us",future["mono_us"].toInteger()+1},{"age_ms",0},
                                 {"owner",":1.2"},{"active","balanced"}};
    const auto invalidPath=tmp.filePath("future-energy.jsonl");
    assert(saveSamples({future},invalidPath,error));
    assert(!replay(invalidPath).error.isEmpty());
}

void streaming(const QTemporaryDir &tmp) {
    const auto path=tmp.filePath("timeline.jsonl");
    const auto bundle=tmp.filePath("timeline");
    const Samples samples{point(1),point(2),point(3,"a",1)};
    QString error;
    assert(saveSamples(samples,path,error));
    assert(saveBundle(samples,{{"sku","one"}},bundle).isEmpty());
    checkReplayCommand(path);
    checkReplayCommand(bundle);
    PackedSamples compact;
    for (const auto &row:samples) assert(compact.append(row));
    const auto packedPath=tmp.filePath("packed.jsonl");
    assert(compact.save(packedPath,error));
    const auto full=replay(path);
    assert(full.error.isEmpty());
    size_t count=0;
    const auto info=scanCapture(path,[&](const QJsonObject &row) {
        assert(row==full.rows.at(count++));
    });
    assert(count==samples.size() && info.error.isEmpty() && !info.fingerprint.isEmpty());
    assert(replay(path,info.fingerprint).rows==full.rows);
    // Replay recomputes diagnoses. Both encodings must yield identical bytes
    // (fingerprint) and the same fully validated rows.
    const auto packed=replay(packedPath,info.fingerprint);
    assert(packed.error.isEmpty() && packed.rows==full.rows);
    auto skip=[](const QJsonObject &){};
    const auto original=scanCapture(bundle,skip);
    assert(original.error.isEmpty() && original.host["sku"]=="one");
    assert(original.fingerprint!=info.fingerprint);

    // Same schema and same byte length, but a different measurement.
    QFile plain(path);
    assert(plain.open(QIODevice::ReadOnly));
    auto bytes=plain.readAll();
    plain.close();
    assert(bytes.contains("77.5"));
    bytes.replace("77.5","78.5");
    assert(plain.open(QIODevice::WriteOnly|QIODevice::Truncate));
    assert(plain.write(bytes)==bytes.size());
    plain.close();
    assert(replay(path).error.isEmpty());
    const auto changed=replay(path,info.fingerprint);
    assert(!changed.error.isEmpty() && changed.rows.empty());
    assert(!scanCapture(path,skip,info.fingerprint).error.isEmpty());

    // A changed metadata file invalidates a bundle even with identical rows.
    QFile manifest(bundle+"/metadata.json");
    auto metadata=readObject(manifest.fileName());
    metadata["host"]=QJsonObject{{"sku","two"}};
    assert(manifest.open(QIODevice::WriteOnly|QIODevice::Truncate));
    assert(manifest.write(QJsonDocument(metadata).toJson())>0);
    manifest.close();
    assert(replay(bundle).host["sku"]=="two");
    assert(!scanCapture(bundle,skip,original.fingerprint).error.isEmpty());
    metadata["samples"]=1;
    assert(manifest.open(QIODevice::WriteOnly|QIODevice::Truncate));
    assert(manifest.write(QJsonDocument(metadata).toJson())>0);
    manifest.close();
    assert(!scanCapture(bundle,skip).error.isEmpty());
    checkReplayCommand(bundle);
    assert(QFile::remove(path));
    assert(!scanCapture(path,skip,info.fingerprint).error.isEmpty());
}
}
int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    {
        Telemetry collector;
        // Simulated acknowledgements keep the hardware probe out of this test.
        const curve::Duty duty{100,100};
        auto sample=[&] {
            QJsonObject data;
            collector.complete(data,monotonicUs(),duty,duty);
            return data;
        };
        assert(sample()["seq"]==1);
        collector.skippedIntervals(3);
        const auto gap=sample();
        assert(gap["seq"]==5 && gap["skipped_intervals"]==3);
        bool overflow=false;
        for (const auto &event:gap["events"].toArray())
            overflow |= event.toObject()["kind"]=="overflow" && event.toObject()["source"]=="sampler";
        assert(overflow);
        const auto next=sample();
        assert(next["seq"]==6 && !next.contains("skipped_intervals"));
    }
    QTemporaryDir tmp;
    assert(tmp.isValid());
    streaming(tmp);
    qualityChecks(tmp);
    IncidentRing armed;
    armed.push(point(1));
    assert(!armed.sustainedLowClock());
    armed.push(point(2));
    assert(armed.sustainedLowClock());
    assert(armed.mark(2,0,2*usPerSecond,MarkSource::LowClock));
    assert(armed.rows().back()["events"].toArray()[0].toObject()["source"]=="CPPC/L3");
    assert(!armed.sustainedLowClock());
    armed.release();
    armed.push(point(4));
    assert(!armed.sustainedLowClock());
    armed.push(point(5,"a",1));
    assert(!armed.sustainedLowClock());
    auto missing=point(6,"a",1);
    missing["cpu_mhz"]=QJsonValue::Null;
    armed.push(missing);
    assert(!armed.sustainedLowClock());
    auto frame=[](int second,int fps,double gap) {
        auto sample=point(second);
        sample["present"]="measured";
        sample["fps"]=fps;
        sample["worst_ms"]=gap;
        auto quality=sample["quality"].toObject();
        for (const auto *key:{"fps","worst_ms","present"})
            quality[key]=QJsonObject{{"state","valid"},{"age_ms",0},{"unit",expectedUnit(key)},
                                     {"source","XPresent"},{"mono_us",second*usPerSecond}};
        sample["quality"]=quality;
        return sample;
    };
    IncidentRing game;
    for (int t=1;t<=5;++t) game.push(frame(t,100,12));
    assert(game.stutter().isEmpty());
    assert(!game.mark(5,1,5*usPerSecond,MarkSource::Stutter));
    game.push(frame(6,46,26.175));
    assert(!game.stutter().isEmpty() && game.sustainedLowClock());
    assert(game.stutterAt(6*usPerSecond) && game.history().back()["events"].toArray().isEmpty());
    assert(game.mark(6,1,6*usPerSecond,MarkSource::Stutter));
    assert(!game.mark(0,0,6*usPerSecond,MarkSource::LowClock));
    auto detected=game.rows().back()["events"].toArray().last().toObject();
    assert(detected["kind"]=="marker" && detected["source"]=="XPresent");
    assert(detected["reason"]=="fps_drop" && detected["cpu_mhz"]==603);
    assert(detected["baseline_fps"]==100 && detected["detected_us"]==6*usPerSecond);
    game.push(frame(7,48,27));
    assert(game.ready() && game.stutter().isEmpty());
    const auto gamePath=tmp.filePath("game");
    assert(saveBundle(game.rows(),{},gamePath).isEmpty());
    const auto report=describeCapture(replay(gamePath));
    checkReplayCommand(gamePath);
    assert(report["events"].toObject()["marker"]==1);
    assert(!report["events"].toObject().contains("stutter"));
    assert(report["gameplay"].toObject()==game.gameplay());
    assert(game.gameplay()["incidents"]==1 && game.gameplay()["with_low_clock"]==1);
    game.release();
    assert(!game.mark(5,1,7*usPerSecond,MarkSource::Stutter));
    assert(game.stutterAt(6*usPerSecond) && !game.stutterAt(7*usPerSecond));
    game.push(point(6+maxBeforeS));
    assert(game.stutterAt(6*usPerSecond));
    game.push(point(7+maxBeforeS));
    assert(!game.stutterAt(6*usPerSecond));
    IncidentRing ring;
    assert(!ring.mark(0,0,0));
    for (int i=1;i<=600;++i) ring.push(point(i));
    assert(ring.size()==301);
    assert(!ring.mark(301,0,600*usPerSecond));
    assert(!ring.mark(2,-1,600*usPerSecond));
    assert(ring.mark(2,2,600*usPerSecond));
    assert(!ring.mark(2,2,600*usPerSecond));
    assert(ring.pending() && ring.rows().size()==3);
    ring.push(point(601));ring.push(point(602));ring.push(point(603));
    assert(ring.ready() && ring.rows().size()==5 && !ring.interrupted());
    assert(ring.rows().at(2)["events"].toArray().first().toObject()["kind"]=="marker");
    const auto dest=tmp.filePath("incident");
    assert(saveBundle(ring.rows(),{{"sku","test"}},dest).isEmpty());
    assert(!saveBundle(ring.rows(),{},dest).isEmpty());
    auto loaded=replay(dest);
    assert(loaded.error.isEmpty() && loaded.rows.size()==5 && loaded.host["sku"]=="test");
    assert(describeCapture(loaded)["events"].toObject()["marker"]==1);
    assert(describeCapture(loaded)["gameplay"].toObject()["incidents"].isNull());
    const auto notes=loaded.rows.back()["diagnoses"].toArray();
    assert(notes.size()==3);
    for (const auto &e:notes) assert(e.toObject()["kind"]!="thermal");
    ring.release();
    assert(ring.mark(2,0,603*usPerSecond) && ring.ready());
    ring.release();
    assert(ring.mark(2,1,603*usPerSecond));
    ring.push(point(604,"a",1));
    assert(ring.interrupted() && ring.ready() && ring.size()==1);
    ring.release();
    // A delayed row of the same segment must not complete a missing tail.
    ring.release();
    assert(ring.mark(2,1,604*usPerSecond));
    ring.push(point(610,"a",1));
    assert(ring.ready() && ring.interrupted() && ring.rows().size()==1);
    const auto firstId=ring.incidentId();
    assert(!firstId.isEmpty());
    assert(ring.rows().front()["events"].toArray().last().toObject()["incident_id"]==firstId);
    ring.release();
    assert(ring.incidentId().isEmpty());
    assert(ring.mark(0,1,610*usPerSecond));
    const auto secondId=ring.incidentId();
    assert(!secondId.isEmpty() && secondId!=firstId);
    const auto cutoff=(611+session_limits::postGrace.count())*usPerSecond;
    assert(ring.remainingUs(cutoff-1)==1 && ring.remainingUs(cutoff)==0);
    ring.interrupt();
    ring.push(point(611,"a",1));
    assert(ring.ready() && ring.interrupted() && ring.rows().size()==1);
    assert(ring.incidentId()==secondId);
    ring.release();
    assert(ring.mark(0,1,611*usPerSecond));
    ring.push(point(613,"a",1));
    assert(ring.ready() && !ring.interrupted() && ring.rows().size()==2);
    ring.release();
    ring.push(point(1,"b"));
    assert(ring.size()==1);
    auto bad=point(2);
    auto quality=bad["quality"].toObject();
    auto cpu=quality["cpu_c"].toObject();
    cpu["unit"]="K";
    quality["cpu_c"]=cpu;
    bad["quality"]=quality;
    int n=0;
    const auto reject=[&](const Samples &rows){
        QString error;
        const auto path=tmp.filePath(QString("bad%1.jsonl").arg(++n));
        assert(saveSamples(rows,path,error));
        assert(!replay(path).error.isEmpty());
        checkReplayCommand(path);
    };
    reject({bad});reject({point(1),point(2,"b")});reject({point(2),point(1)});
    reject({point(1),point(1)});
    auto stale=point(5);
    auto meta=stale["quality"].toObject();
    auto field=meta["cpu_mhz"].toObject();
    field["state"]="stale";
    meta["cpu_mhz"]=field;
    stale["quality"]=meta;
    assert(evidence(stale).size()==2);
    assert(!summary({stale}).contains("cpu_mhz"));
    field["state"]="valid";
    field["age_ms"]=0;
    field["mono_us"]=0;
    meta["cpu_mhz"]=field;
    stale["quality"]=meta;
    reject({stale});

    auto mixed=point(2);
    mixed["cpu_throughput"]=400;
    mixed["throughput"]=7000;
    auto q=mixed["quality"].toObject();
    const QJsonObject gpu{{"unit","GFLOP/s"},{"source","CUDA FP32 FMA"},{"state","valid"},
                          {"interval_us",usPerSecond},{"mono_us",2*usPerSecond},{"age_ms",0}};
    auto sha=gpu;
    sha["unit"]="MiB/s";
    sha["source"]="SHA-256";
    q["throughput"]=gpu;
    q["cpu_throughput"]=sha;
    mixed["quality"]=q;
    const auto path=tmp.filePath("combined");
    assert(saveBundle({point(1),mixed},{},path).isEmpty());
    const auto combined=replay(path);
    assert(combined.error.isEmpty() && combined.rows.size()==2);
    assert(combined.rows.back()["cpu_throughput"]==400 && combined.rows.back()["throughput"]==7000);
    assert(summary(combined.rows)["cpu_throughput"].toObject()["mean"]==400);
    QFile csv(path+"/samples.csv");
    assert(csv.open(QIODevice::ReadOnly));
    const auto columns=csv.readLine().trimmed().split(';');
    assert(columns.contains("cpu_throughput") && columns.contains("throughput"));
    sha["unit"]="GFLOP/s";
    q["cpu_throughput"]=sha;
    mixed["quality"]=q;
    reject({point(1),mixed});
    q.remove("cpu_throughput");
    mixed["quality"]=q;
    reject({point(1),mixed});
}
