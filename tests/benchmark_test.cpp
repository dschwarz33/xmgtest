#include "benchmark.hpp"

#include <cassert>
#include <cmath>

namespace {
QJsonObject protocol() {
    return {{"mode","cooling"},{"baseline_s",2},{"load_s",2},{"measure_s",3},{"cooldown_s",2},
            {"block_id","test-1"},{"machine","test"},{"workload","synthetic"},{"workload_version","1"},
            {"load_point","mixed"},{"setup","table"},{"power_source","AC"},{"firmware","bios"},
            {"driver","test"},{"kernel","test"},{"fan_mode","mainboard"},{"intake_source","external"},
            {"throughput_unit","items/s"},{"baseline_span_k",2},{"temp_span_k",2},
            {"power_span_w",4},{"rpm_span",200},{"intake_span_k",1},{"baseline_match_k",2},
            {"power_match_w",3},{"rpm_match",150},{"intake_match_k",1}};
}
ktc::Samples sampleRun(int number=1, double cpu=60, double power=45) {
    ktc::Samples rows;
    for (int i=0; i<=18; ++i) {
        const auto step = i*500;
        const bool loaded = step>=2000 && step<7000;
        QJsonObject row{{"mono_us",1000*step},{"seq",i+1},{"segment",0},{"boot_id","boot"},
                        {"fan_mode","mainboard"},{"fan_errno",0},{"session_id",QString::number(number)},{"profile","balanced"},
                        {"cpu_c",loaded ? cpu : 45},{"gpu_c",loaded ? 57 : 40},
                        {"cpu_w",power},{"gpu_w",90},{"throughput",loaded ? 200 : 0},{"ambient_c",20},
                        {"fans",QJsonObject{{"ktc_xmg fan1",3000},{"ktc_xmg fan2",3200}}}};
        QJsonObject quality{{"profile",QJsonObject{{"state","valid"}}},
                            {"fan_mode",QJsonObject{{"state","valid"}}}};
        for (const auto &name : QStringList{"cpu_c","gpu_c","ambient_c","cpu_w","gpu_w",
                "throughput","fans.ktc_xmg fan1","fans.ktc_xmg fan2"}) {
            const auto unit = name.endsWith("_c") ? "°C" : name.endsWith("_w") ? "W" :
                              name=="throughput" ? "items/s" : "rpm";
            quality[name]=QJsonObject{{"state","valid"},{"unit",unit},{"age_ms",0},{"source","fixture"}};
        }
        row["quality"]=quality;
        rows.push_back(row);
    }
    return rows;
}
void quality(ktc::Samples &rows, const QString &key, const QString &field, QJsonValue v, size_t index=10) {
    auto q = rows[index]["quality"].toObject();
    auto metric = q[key].toObject();
    metric[field]=v;
    q[key]=metric;
    rows[index]["quality"]=q;
}
QJsonObject result(int run, double c, double w=45, const QString &mode="cooling") {
    auto p = protocol();
    p["block_id"]="day-"+QString::number(run);
    p["mode"]=mode;
    return ktc::benchmark(p,sampleRun(run,c,w));
}
void replay() {
    using ktc::benchmark;
    const auto p = protocol();
    auto rows = sampleRun();
    auto run = benchmark(p,rows);
    assert(run["ok"]==true && run["comparable"]==true && run["mode"]=="cooling");
    assert(run["phase"]=="Complete" && run["phases"].toArray().size()==6);
    assert(run["phases"].toArray()[3].toObject()["phase"]=="Measure");
    assert(run["phases"].toArray()[3].toObject()["offset_us"]==4000000);
    const auto metrics = run["metrics"].toObject();
    assert(metrics["delta_cpu_k"]==40 && metrics["delta_gpu_k"]==37);
    assert(metrics["throughput"]==200 && metrics["baseline_cpu_c"]==45);
    assert(metrics["fan1_rpm"]==3000 && metrics["fan2_rpm"]==3200);
    assert(!metrics.contains("resistance"));
    auto stable=p;
    stable["max_half_drift_k"]=0.25;
    stable["stationary_basis"]="Vorab festgelegtes Testfenster";
    auto checked=benchmark(stable,rows);
    assert(checked["stationary_protocol_met"]==true);
    assert(std::abs(checked["metrics"].toObject()["apparent_cpu_k_per_w"].toDouble()-40./45)<1e-10);
    rows[13]["cpu_c"]=61;
    assert(benchmark(stable,rows)["stationary_protocol_met"]==false);
    rows=sampleRun();
    for (int i=1;i<int(rows.size());++i) {
        auto q=rows[i]["quality"].toObject();
        auto t=q["throughput"].toObject();
        t["interval_us"]=500000;
        q["throughput"]=t;
        rows[i]["quality"]=q;
        rows[i]["throughput"]=i>8 && i<=14 ? 120 : 999;
    }
    rows[0].remove("throughput");
    assert(benchmark(p,rows)["metrics"].toObject()["throughput"]==120);
    quality(rows,"throughput","interval_us",-1);
    assert(benchmark(p,rows)["phase"]=="Aborted");
    rows=sampleRun();
    auto shortRecipe=p;
    shortRecipe["measure_s"]=1;
    rows.back()["aborted"]=true;
    assert(benchmark(shortRecipe,rows)["phase"]=="Aborted");
    rows=sampleRun();
    // Weight by the actual time interval. A peak lasts 0.75 s over a 3 s window.
    rows[10]["cpu_c"]=62;
    rows[11]["mono_us"]=5750000;
    assert(benchmark(p,rows)["metrics"].toObject()["cpu_c"]==60.5);
    rows[10]["cpu_c"]=70;
    assert(benchmark(p,rows)["comparable"]==false);
    rows=sampleRun();
    rows.pop_back();
    assert(benchmark(p,rows)["phase"]=="Aborted");
    assert(benchmark(p,{})["phase"]=="Aborted");
    for (const auto &key : QStringList{"segment","mono_us","boot_id","session_id","profile","fan_mode","seq"}) {
        rows=sampleRun();
        rows[10][key]="changed";
        assert(benchmark(p,rows)["phase"]=="Aborted");
    }
    rows=sampleRun();
    quality(rows,"gpu_w","unit","mW");
    assert(benchmark(p,rows)["phase"]=="Aborted");
    rows=sampleRun();
    quality(rows,"cpu_c","age_ms",5000);
    assert(benchmark(p,rows)["phase"]=="Aborted");
    rows=sampleRun();
    quality(rows,"cpu_c","state","error");
    assert(benchmark(p,rows)["phase"]=="Aborted");
    rows=sampleRun();
    quality(rows,"cpu_w","state","stale");
    run=benchmark(p,rows);
    assert(run["ok"]==true && run["mode"]=="system" && run["comparable"]==false);
    assert(run["metrics"].toObject()["cpu_w"].isNull());
    rows=sampleRun();
    for (auto &row:rows) {row.remove("ambient_c");row.remove("throughput");}
    run=benchmark(p,rows);
    assert(run["comparable"]==false && run["metrics"].toObject()["delta_cpu_k"].isNull());
    auto external=p;
    external["intake_c"]=25;
    external["measured_throughput"]=102;
    run=benchmark(external,rows);
    assert(run["comparable"]==true && run["metrics"].toObject()["delta_cpu_k"]==35);
    external["abort_cpu_c"]=60;
    assert(benchmark(external,rows)["phase"]=="Aborted");
    const QJsonObject minimal{{"mode","system"},{"baseline_s",2},{"load_s",2},
                              {"measure_s",3},{"cooldown_s",2}};
    run=benchmark(minimal,rows);
    assert(run["ok"]==true && run["comparable"]==false);
}
void powercapTiming() {
    const auto p=protocol();
    auto rows=sampleRun();
    constexpr qint64 ms=ktc::microsecondsPerSecond/ktc::millisecondsPerSecond;
    constexpr qint64 period=500*ms;
    constexpr qint64 normalDelay=125*ms;
    constexpr qint64 slowQuery=250*ms;
    for (size_t i=0; i<rows.size(); ++i) {
        const qint64 completed=ktc::microsecondsPerSecond+qint64(i)*period;
        rows[i]["mono_us"]=completed;
        auto q=rows[i]["quality"].toObject();
        q["cpu_w"]=QJsonObject{{"state","valid"},{"unit","W"},{"source","powercap"},
            {"mono_us",completed-normalDelay},{"age_ms",normalDelay/ms},{"interval_us",period}};
        rows[i]["quality"]=q;
        rows[i]["cpu_w"]=i>=9 && i<=15 ? 45 : 999;
    }
    // Only 375 ms at 44 W and 125 ms at 48 W inside [4,7] s.
    // The 47 W interval crosses the midpoint at 5.5 s.
    rows[9]["cpu_w"]=44;
    rows[12]["cpu_w"]=47;
    rows[15]["cpu_w"]=48;
    const auto run=ktc::benchmark(p,rows);
    assert(run["benchmark_schema"]==ktc::benchmarkSchema && run["comparable"]==true);
    const auto watts=run["metrics"].toObject()["cpu_w"].toDouble();
    constexpr double expected=(0.375*44+2*45+0.5*47+0.125*48)/3;
    assert(std::abs(watts-expected)<1e-10);
    assert(run["spans"].toObject()["cpu_w"]==4);
    for (size_t i:{9,12,14}) {
        rows[i]["mono_us"]=rows[i]["mono_us"].toInteger()+slowQuery;
        quality(rows,"cpu_w","age_ms",(normalDelay+slowQuery)/ms,i);
    }
    assert(ktc::benchmark(p,rows)["metrics"].toObject()["cpu_w"]==watts);

    auto incomplete=[&](const QString &key,const QJsonValue &value) {
        auto missing=rows;
        quality(missing,"cpu_w",key,value);
        const auto report=ktc::benchmark(p,missing);
        assert(report["ok"]==true && report["comparable"]==false);
        assert(report["metrics"].toObject()["cpu_w"].isNull());
    };
    incomplete("state","stale");
    incomplete("interval_us",period-1);
    auto corrupt=[&](const QString &key,const QJsonValue &value) {
        auto bad=rows;
        quality(bad,"cpu_w",key,value);
        assert(ktc::benchmark(p,bad)["phase"]=="Aborted");
    };
    corrupt("interval_us",period+1); // overlap by one microsecond
    corrupt("interval_us",0);
    corrupt("interval_us",QJsonValue::Undefined);
    corrupt("mono_us",QJsonValue::Undefined);
    corrupt("mono_us",rows[10]["mono_us"].toInteger()+1);
    corrupt("age_ms",normalDelay/ms+1);
    corrupt("source","other");
}
void combinedReplay() {
    auto p=protocol();
    p["runner_workload"]="combined";
    p["throughput_unit"]="GFLOP/s";
    p["cpu_throughput_unit"]="MiB/s";
    auto rows=sampleRun();
    for (int i=0;i<int(rows.size());++i) {
        auto &row=rows[i];
        auto q=row["quality"].toObject();
        row.remove("throughput");
        q.remove("throughput");
        // Measurements span (4,7] s. The intentionally different warm-up
        // values must never leak into either measurement-window mean.
        if (i>4 && i<=14) {
            row["throughput"]=i>8 ? 7000 : 9000;
            row["cpu_throughput"]=i>8 ? 400 : 200;
            const QJsonObject gpu{{"unit","GFLOP/s"},{"source","CUDA FP32 FMA"},{"state","valid"},
                                  {"interval_us",500000},{"age_ms",0}};
            auto cpu=gpu;
            cpu["unit"]="MiB/s";
            cpu["source"]="SHA-256";
            q["throughput"]=gpu;
            q["cpu_throughput"]=cpu;
        }
        row["quality"]=q;
    }
    const auto run=ktc::benchmark(p,rows);
    const auto metrics=run["metrics"].toObject();
    assert(run["ok"]==true && run["comparable"]==true);
    assert(metrics["throughput"]==7000 && metrics["cpu_throughput"]==400);
    for (const auto &key:QStringList{"throughput","cpu_throughput"}) {
        for (const auto &attribute:QStringList{"interval_us","source","unit","state"}) {
            auto bad=rows;
            quality(bad,key,attribute,QJsonValue::Undefined);
            assert(ktc::benchmark(p,bad)["phase"]=="Aborted");
        }
        auto bad=rows;
        bad[14].remove(key);
        assert(ktc::benchmark(p,bad)["phase"]=="Aborted");
        bad[14][key]=0;
        assert(ktc::benchmark(p,bad)["phase"]=="Aborted");
    }
    auto altered=rows;
    quality(altered,"cpu_throughput","interval_us",400000);
    assert(ktc::benchmark(p,altered)["phase"]=="Aborted");
    auto manual=p;
    manual["measured_throughput"]=3;
    assert(ktc::benchmark(manual,rows)["phase"]=="Aborted");
    auto next=[&](const QString &id,int gpu,int cpu) {
        auto recipe=p;
        recipe["block_id"]=id;
        auto series=rows;
        for (auto &row:series) {
            row["session_id"]=id;
            if (!row.contains("throughput")) continue;
            row["throughput"]=gpu;
            row["cpu_throughput"]=cpu;
        }
        return ktc::benchmark(recipe,series);
    };
    const auto refs=QJsonArray{run,next("second",6000,300)};
    auto current=next("third",7500,250);
    const auto compare=[&] {
        return ktc::compareRuns({{"reference",refs},{"current",QJsonArray{current}}});
    };
    const auto out=compare();
    assert(out["ok"]==true && out["cpu_throughput_unit"]=="MiB/s");
    assert(out["secondary_changes"].toObject()["throughput"]==1000);
    assert(out["secondary_changes"].toObject()["cpu_throughput"]==-100);
    auto values=current["metrics"].toObject();
    values.remove("cpu_throughput");
    current["metrics"]=values;
    assert(compare()["ok"]==false);
}
void comparison() {
    auto compare=[](QJsonArray baseline,QJsonArray current) {
        return ktc::compareRuns({{"reference",baseline},{"current",current}});
    };
    const QJsonArray refs{result(1,59),result(2,60),result(3,61)};
    auto older=[](int id) {
        auto run=result(id,60);
        run["benchmark_schema"]=ktc::legacyBenchmarkSchema;
        return run;
    };
    assert(compare({older(1),older(2)},{older(3)})["ok"]==true);
    assert(compare(refs,{older(4)})["ok"]==false);
    assert(compare({older(1),older(2)},{result(3,60)})["ok"]==false);
    auto unknown=older(1);
    unknown["benchmark_schema"]=ktc::benchmarkSchema+1;
    assert(compare({unknown,older(2)},{older(3)})["ok"]==false);
    auto out=compare(refs,{result(4,66)});
    assert(out["ok"]==true && out["reference_n"]==3 && out["current_n"]==1);
    assert(out["difference_k"]==6 && out["cohen_d"].isNull() && !out.contains("difference_ci_95_k"));
    assert(std::abs(out["prediction_95_k"].toArray()[1].toDouble()-(40+4.302653*std::sqrt(4./3.)))<1e-5);
    out=compare(refs,{result(4,61),result(5,62),result(6,63)});
    assert(out["ok"]==true && out["difference_k"]==2 && out["cohen_d"]==2);
    assert(std::abs(out["hedges_g"].toDouble()-1.595769)<1e-5);
    assert(std::abs(out["difference_ci_95_k"].toArray()[1].toDouble()-(2+2.776445*std::sqrt(2./3.)))<1e-5);
    assert(!out.contains("prediction_95_k"));
    assert(out["secondary_changes"].toObject()["cpu_c"]==2);
    auto partner=[](int id,int pair,double c) {
        auto trial=result(id,c);
        auto recipe=trial["protocol"].toObject();
        recipe["pair_id"]=QString::number(pair);
        recipe["pair_plan"]="A und B pro Tag, Geräteaufbau identisch";
        recipe["technical_tolerance_k"]=5;
        recipe["block_id"]="day-"+QString::number(pair);
        trial["protocol"]=recipe;
        return trial;
    };
    QJsonObject pairs{{"paired",true},{"reference",QJsonArray{partner(1,1,60),partner(2,2,61),partner(3,3,59)}},
                      {"current",QJsonArray{partner(5,2,63),partner(6,3,62),partner(4,1,61)}}};
    auto paired=ktc::compareRuns(pairs);
    assert(paired["ok"]==true && paired["cohen_dz"]==2 && paired["cohen_d"].isNull());
    assert(paired["df"]==2 && paired["verdict"]=="within_tolerance");
    assert(std::abs(paired["difference_ci_95_k"].toArray()[1].toDouble()-(2+4.302653/std::sqrt(3.)))<1e-5);
    pairs["paired"]=false;
    assert(ktc::compareRuns(pairs)["ok"]==false);
    pairs["paired"]=true;
    pairs["current"]=QJsonArray{partner(4,1,62),partner(5,2,63),partner(6,2,64)};
    assert(ktc::compareRuns(pairs)["ok"]==false);
    assert(compare(refs,{result(1,59)})["ok"]==false);
    assert(compare(refs,{result(4,60,60)})["ok"]==false);
    assert(compare(refs,{result(4,60,45,"system")})["ok"]==false);
    assert(compare({result(1,60,45,"system"),result(2,62,45,"system")},
                   {result(3,64,75,"system")})["ok"]==true);
    auto altered = result(4,65);
    auto p = altered["protocol"].toObject();
    p["block_id"]="day-2";
    altered["protocol"]=p;
    assert(compare(refs,{altered})["ok"]==false);
    p["block_id"]="day-4";
    p["firmware"]="other";
    altered["protocol"]=p;
    assert(compare(refs,{altered})["ok"]==false);
    assert(compare({result(1,60)},{result(2,60)})["ok"]==false);
    out=compare({result(1,60),result(2,60)},{result(3,61)});
    assert(out["ok"]==true && !out.contains("prediction_95_k") && out["cohen_d"].isNull());
}
}
int main() {
    replay();
    powercapTiming();
    combinedReplay();
    comparison();
}
