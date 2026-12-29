#include "reference.hpp"
#include "benchmark.hpp"
#include "records.hpp"

#include <QFile>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <future>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>

namespace {
QJsonObject fixture(const QString &id) {
    QJsonObject p{{"mode","cooling"},{"block_id",id},{"fan_mode","mainboard"}};
    for (const auto *key:{"machine","workload","workload_version","load_point","setup","power_source",
                          "firmware","driver","kernel","intake_source","throughput_unit"}) p[key]="test";
    for (const auto *key:{"baseline_span_k","temp_span_k","power_span_w","rpm_span","intake_span_k",
                          "baseline_match_k","power_match_w","rpm_match","intake_match_k"}) p[key]=2;
    QJsonArray phases;
    qint64 us=0;
    for (const auto &phase:QStringList{"Prepare","Baseline","Load","Measure","Cooldown","Complete"}) {
        phases.append(QJsonObject{{"phase",phase},{"offset_us",us}});
        if (phase=="Prepare" || phase=="Complete") continue;
        p[phase.toLower()+"_s"]=2;
        us+=2*ktc::microsecondsPerSecond;
    }
    QJsonObject sources;
    for (const auto *key:{"cpu_c","gpu_c","ambient_c","cpu_w","gpu_w","fan1_rpm","fan2_rpm","throughput"})
        sources[key]="test";
    const QJsonObject metrics{{"cpu_c",60},{"gpu_c",50},{"ambient_c",20},{"baseline_cpu_c",45},
        {"baseline_gpu_c",42},{"cpu_w",45},{"gpu_w",80},{"fan1_rpm",3000},{"fan2_rpm",3100},
        {"throughput",100},{"delta_cpu_k",40},{"delta_gpu_k",30}};
    return {{"benchmark_schema",ktc::benchmarkSchema},{"ok",true},{"mode","cooling"},{"phase","Complete"},{"phases",phases},
            {"issues",QJsonArray{}},{"comparable",true},{"sources",sources},{"metrics",metrics},
            {"session_id",id},{"protocol",p},{"profile","balanced"}};
}
void save(const QString &path,const QJsonObject &obj) {
    QFile f(path);
    assert(f.open(QIODevice::WriteOnly));
    const auto bytes=QJsonDocument(obj).toJson();
    assert(f.write(bytes)==bytes.size());
}
} // namespace

int main() {
    using namespace ktc;
    QTemporaryDir dir;
    assert(dir.isValid());
    const auto a=dir.filePath("a.json"),b=dir.filePath("b.json"),target=dir.filePath("ref.json");
    const QStringList args{target,"Testdaten",a,b};
    auto legacyA=fixture("a"),legacyB=fixture("b");
    legacyA["benchmark_schema"]=legacyBenchmarkSchema;
    legacyB["benchmark_schema"]=legacyBenchmarkSchema;
    save(a,legacyA);
    save(b,legacyB);
    const auto legacyTarget=dir.filePath("ref-v1.json");
    assert(referenceCommand({legacyTarget,"Vorversion",a,b})["ok"]==true);
    assert(readReference(legacyTarget)["ok"]==true);
    save(a,fixture("a"));
    assert(!referenceCommand(args)["ok"].toBool());
    save(b,fixture("b"));
    assert(!referenceCommand({target,"",a,b})["ok"].toBool());
    assert(!referenceCommand({target,"test",a,a})["ok"].toBool());
    assert(!referenceCommand({target,"test",a})["ok"].toBool());
    for (const auto *flag:{"simulation","comparable","profile","phases"}) {
        auto invalid=fixture("b");
        invalid[flag]=QString(flag)=="simulation";
        save(b,invalid);
        assert(!referenceCommand(args)["ok"].toBool());
    }
    auto invalid=fixture("b");
    auto metrics=invalid["metrics"].toObject();
    metrics["cpu_w"]=60;
    invalid["metrics"]=metrics;
    save(b,invalid);
    assert(!referenceCommand(args)["ok"].toBool());
    save(b,fixture("b"));
    auto task=std::async(std::launch::async,[args]{return referenceCommand(args);});
    const auto left=referenceCommand(args), right=task.get();
    assert(left["ok"]!=right["ok"]);
    const auto good=readReference(target);
    assert(good["ok"]==true && good["count"]==2 && good["reason"]=="Testdaten");
    assert(good["version_id"].toString().size()==64);
    assert(good["version_id"]==(left["ok"].toBool()?left:right)["version_id"]);
    assert(good["reference"]==QJsonArray({fixture("a"),fixture("b")}));
    assert(!referenceCommand(args)["ok"].toBool());
    assert(readReference(target)==good);
    auto modified=good;
    modified.remove("ok");
    modified.remove("message");
    modified["reason"]="Geändert";
    save(b,modified);
    assert(!readReference(b)["ok"].toBool());
    auto combined=[](const QString &id) {
        auto run=fixture(id);
        auto p=run["protocol"].toObject();
        p["runner_workload"]="combined";
        p["throughput_unit"]="GFLOP/s";
        p["cpu_throughput_unit"]="MiB/s";
        run["protocol"]=p;
        auto sources=run["sources"].toObject();
        sources["throughput"]="CUDA FP32 FMA";
        sources["cpu_throughput"]="SHA-256";
        run["sources"]=sources;
        auto fields=run["metrics"].toObject();
        fields["cpu_throughput"]=350;
        run["metrics"]=fields;
        return run;
    };
    const auto mixed=dir.filePath("combined.json");
    const QStringList mixedArgs{mixed,"Kombinierter Test",a,b};
    save(a,combined("A"));
    auto incomplete=combined("B");
    auto fields=incomplete["metrics"].toObject();
    fields.remove("cpu_throughput");
    incomplete["metrics"]=fields;
    save(b,incomplete);
    assert(!referenceCommand(mixedArgs)["ok"].toBool());
    save(b,combined("B"));
    assert(referenceCommand(mixedArgs)["ok"].toBool());
    assert(readReference(mixed)["reference"].toArray().last()==combined("B"));
    QFile oversized(b);
    assert(oversized.open(QIODevice::WriteOnly) && oversized.resize(4*1024*1024+1));
    oversized.close();
    assert(!readReference(b)["ok"].toBool());
    assert(!referenceCommand({dir.filePath("too-big"),"Test",a,b})["ok"].toBool());
}
