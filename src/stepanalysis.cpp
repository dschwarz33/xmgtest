#include "stepanalysis.hpp"
#include "limits.hpp"
#include "steps.hpp"
#include "telemetry.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace ktc::steps {
namespace {
constexpr int nearLowMHz=550, nearHighMHz=650;
constexpr auto maxGapUs=curve::maxAgeMs*usPerMs;
constexpr std::array gpuFlags{"gpu_thermal","gpu_power_brake","gpu_power_cap"};
constexpr std::array metrics{"cpu_mhz","cpu_c","gpu_c","cpu_w","gpu_w","gpu_pct",
                             "cpu_throughput","throughput"};

QJsonValue reading(const QJsonObject &row,const QString &key) {
    const auto quality=row["quality"].toObject().value(key).toObject();
    const auto age=quality["age_ms"].toInteger(-1);
    const auto unit=key=="throughput" ? QString("GFLOP/s") :
                    key=="cpu_throughput" ? QString("MiB/s") : expectedUnit(key);
    if (quality["state"]!="valid" || age<0 || age>curve::maxAgeMs ||
        quality["source"].toString().isEmpty() || quality["unit"]!=unit) return {};
    const auto value=row.value(key);
    if (unit=="bool") return value.isBool() ? value : QJsonValue();
    if (key=="amd_status") {
        const auto bits=value.toInteger(-1);
        if (bits<0 || bits>std::numeric_limits<quint32>::max()) return {};
    }
    const double number=value.toDouble(-1);
    if (!std::isfinite(number) || number<0 || (key=="cpu_mhz" && number==0) ||
        (unit=="%" && number>100)) return {};
    return value;
}

bool adjacent(const QJsonObject &before,const QJsonObject &now) {
    const auto a=before["mono_us"].toInteger(-1),b=now["mono_us"].toInteger(-1);
    return a>=0 && b>a && b-a<=maxGapUs && before["session_id"]==now["session_id"] &&
           before["boot_id"]==now["boot_id"] && before["segment"]==now["segment"] &&
           before["seq"].toInteger(-1)>=0 && now["seq"].toInteger(-1)>0 &&
           now["seq"].toInteger(-1)-1==before["seq"].toInteger();
}

QJsonValue workerReading(const QJsonObject &row,int id) {
    const auto q=row["quality"].toObject()["core_mhz"].toObject();
    const auto age=q["age_ms"].toInteger(-1);
    if (q["source"]!="CPPC" || q["unit"]!="MHz" || q["state"]!="valid" ||
        age<0 || age>curve::maxAgeMs) return {};
    const auto cores=row["core_mhz"].toArray();
    if (id<0 || id>=cores.size()) return {};
    const double value=cores[id].toDouble();
    return value>0 && value<=maxCoreMHz ? QJsonValue(value) : QJsonValue();
}

QJsonObject snapshot(const QJsonObject &row,int id) {
    QJsonObject out;
    if (id>=0) out["worker_mhz"]=workerReading(row,id);
    for (const auto *key:{"step","duty_pct","elapsed_ms","time","seq"}) out[key]=row.value(key);
    for (const auto *key:metrics) out[key]=reading(row,key);
    for (const auto *key:gpuFlags) out[key]=reading(row,key);
    for (const auto *key:{"gpu_mhz","cpu_limit_mhz","gpu_limit_w","gpu_instant_w","cpu_pct","amd_soc_c","ccd1_c","ccd2_c","amd_status"})
        out[key]=reading(row,key);
    if (const auto bits=out.value("amd_status");bits.isDouble())
        out["amd_flags"]=QJsonArray::fromStringList(amdFlags(static_cast<quint32>(bits.toInteger())));
    return out;
}

struct Stats {
    int samples=0, validClocks=0, below=0, near=0;
    void add(QJsonValue clock) {
        ++samples;
        if (!clock.isDouble()) return;
        ++validClocks;
        const auto mhz=clock.toDouble();
        if (mhz<lowClockMHz) ++below;
        if (mhz>=nearLowMHz && mhz<=nearHighMHz) ++near;
    }
    QJsonObject json() const {
        return {{"samples",samples},{"valid_clocks",validClocks},
                {"below_1ghz",below},{"near_600mhz",near}};
    }
};

void increment(QJsonObject &counts,const QString &name) {
    counts[name]=counts.value(name).toInt()+1;
}

struct Stage {
    Stats stats;
    QJsonObject valid,amd,gpu,values;
    void add(const QJsonObject &row) {
        for (const auto *field:metrics) {
            const QString key=QString::fromLatin1(field);
            const auto sample=reading(row,key);
            if (key=="cpu_mhz") stats.add(sample);
            if (!sample.isDouble()) continue;
            increment(valid,key);
            const auto value=sample.toDouble();
            if (key=="cpu_mhz") values[key]=std::min(values.value(key).toDouble(value),value);
            else if (key.endsWith("_c")) values[key]=std::max(values.value(key).toDouble(value),value);
            else {
                // Per-sample arithmetic means. Missing values never contribute a zero.
                const auto mean=values.value(key).toDouble();
                values[key]=mean+(value-mean)/valid.value(key).toInt();
            }
        }
        const auto bits=reading(row,"amd_status");
        if (bits.isDouble()) {
            increment(valid,"amd_status");
            for (const auto &flag:amdFlags(static_cast<quint32>(bits.toInteger()))) increment(amd,flag);
        }
        for (const auto *key:gpuFlags) {
            const auto flag=reading(row,key);
            if (!flag.isBool()) continue;
            increment(valid,key);
            gpu[key]=gpu.value(key).toInt()+int(flag.toBool());
        }
    }
    QJsonObject json(int index) const {
        auto out=stats.json();
        out["step"]=index+1;
        out["duty_pct"]=dutyPct[index];
        out["valid"]=valid;
        out["amd_flags"]=valid.contains("amd_status") ? QJsonValue(amd) : QJsonValue();
        out["gpu_flags"]=gpu;
        for (const auto *field:metrics) {
            const QString key=QString::fromLatin1(field);
            const auto prefix=key=="cpu_mhz"?"min_":key.endsWith("_c")?"max_":"avg_";
            out[prefix+key]=values.contains(key)?values.value(key):QJsonValue();
        }
        return out;
    }
};
}

QJsonObject analyze(const Samples &rows,int workerCpu) {
    std::array<Stage,count> stages;
    Stats all,worker;
    QJsonValue workerMin;
    int invalidSteps=0;
    QJsonValue firstDrop;
    const QJsonObject *previous=nullptr;
    for (const auto &row:rows) {
        const auto step=row["step"].toInt();
        if (!row.contains("step")) { previous=nullptr; continue; }
        if (step<1 || step>int(count) || row["duty_pct"].toInt(-1)!=dutyPct[step-1]) {
            ++invalidSteps;
            previous=nullptr;
            continue;
        }
        stages[step-1].add(row);
        const auto clock=reading(row,"cpu_mhz");
        all.add(clock);
        const auto measured=workerReading(row,workerCpu);
        worker.add(measured);
        if (measured.isDouble() && (!workerMin.isDouble() || measured.toDouble()<workerMin.toDouble()))
            workerMin=measured;
        if ((all.below || worker.below) && firstDrop.isNull()) {
            QJsonValue before;
            if (previous && adjacent(*previous,row)) before=snapshot(*previous,workerCpu);
            firstDrop=QJsonObject{{"current",snapshot(row,workerCpu)},{"previous",before}};
        }
        previous=&row;
    }
    QJsonArray summaries;
    for (int i=0;i<int(count);++i)
        if (stages[i].stats.samples) summaries.append(stages[i].json(i));
    auto report=all.json();
    if (workerCpu>=0) {
        auto core=worker.json();
        core["id"]=workerCpu;
        core["min_mhz"]=workerMin;
        report["worker"]=core;
    }
    report["stages"]=summaries;
    report["first_drop"]=firstDrop;
    report["invalid_steps"]=invalidSteps;
    QString text;
    const auto current=firstDrop.toObject().value("current").toObject();
    if (current.value("worker_mhz").toDouble(lowClockMHz)<lowClockMHz)
        text=QString("Testkern %1 in Stufe %2 bei %3 MHz. Ursache offen.")
            .arg(workerCpu).arg(current["step"].toInt()).arg(current["worker_mhz"].toDouble());
    else if (!all.validClocks) text="Keine gültigen Taktwerte unter Stufenlast.";
    else if (!all.below) text="Kein Takt unter 1 GHz erfasst.";
    else {
        const auto event=firstDrop.toObject()["current"].toObject();
        text=QString("Erstmals unter 1 GHz in Stufe %1 mit %2 MHz. Ursache offen.")
            .arg(event["step"].toInt()).arg(event["cpu_mhz"].toDouble());
    }
    if (all.samples) text+=QString(" Takt gültig in %1 von %2 Proben.").arg(all.validClocks).arg(all.samples);
    if (invalidSteps) text+=QString(" Ungültige Stufenangaben in %1 Proben.").arg(invalidSteps);
    report["message"]=text;
    return report;
}
}
