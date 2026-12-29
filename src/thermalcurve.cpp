#include "thermalcurve.hpp"
#include "benchmark.hpp"
#include "quality.hpp"
#include "reference.hpp"
#include "benchmarklimits.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <string_view>
#include <vector>

namespace ktc::thermal {
namespace {
using Series = std::array<double,binCount>;
using Table = std::array<Series,signalCount>;
// The first two channels are the temperatures used in the distance, in K
// relative to the corresponding baseline. The other four are controls only.
constexpr auto temperatureCount = static_cast<size_t>(Signal::CpuW);
using Shape = std::array<Series,temperatureCount>;
const std::array<QString,signalCount> names{"cpu_c","gpu_c","cpu_w","gpu_w","fan1_rpm","fan2_rpm"};
using namespace benchmark_limits;
bool inRange(size_t channel, double value) {
    if (channel<temperatureCount) return value>=minTemperatureC && value<=maxTemperatureC;
    return value>0 && value<=(channel<static_cast<size_t>(Signal::Fan1) ? maxPowerW : maxFanRpm);
}

double distance(const Shape &a, const Shape &b) {
    double sum=0;
    for (size_t i=0;i<a.size();++i)
        for (int j=0;j<binCount;++j) {
            const auto d=a[i][j]-b[i][j];
            sum+=d*d;
        }
    return std::sqrt(sum/(temperatureCount*binCount));
}

// All participating groups share these ranges. Each time slice must have
// comparable load and airflow, including the transient and recovery phases.
struct Conditions {
    Table low{}, high{};
    QString epp;
    QJsonValue boost;
    bool first=true;

    bool read(const QJsonObject &run, Shape &out) {
        const auto p=run["protocol"].toObject();
        const auto m=run["metrics"].toObject();
        const auto curve=run["thermal_curve"].toObject();
        const auto spans=run["spans"].toObject();
        const auto drift=run["half_drift_k"].toObject();
        const auto driftLimit=p["max_half_drift_k"].toDouble();
        if (run["benchmark_schema"]!=benchmarkSchema || run["stationary_protocol_met"]!=true ||
            p["stationary_basis"].toString().trimmed().isEmpty() || !(driftLimit>0 && driftLimit<=maxTemperatureC) ||
            p["runner_workload"]=="steps" || curve["verified"]!=true ||
            !curve["cpu_boost"].isBool() || curve["cpu_epp"].toString().trimmed().isEmpty())
            return false;
        if (first) {
            epp=curve["cpu_epp"].toString();
            boost=curve["cpu_boost"];
        } else if (curve["cpu_epp"]!=epp || curve["cpu_boost"]!=boost) return false;
        for (size_t i=0;i<signalCount;++i) {
            const auto &key=names[i];
            const auto values=curve[key].toArray();
            if (values.size()!=binCount) return false;
            Series series{};
            for (int j=0;j<binCount;++j) {
                const auto v=values.at(j);
                if (!v.isDouble() || !inRange(i,v.toDouble())) return false;
                series[j]=v.toDouble();
                if (i<temperatureCount) {
                    out[i][j]=series[j]-m["baseline_"+key].toDouble();
                } else {
                    const auto limit=p[key.endsWith("_w")?"power_match_w":"rpm_match"].toDouble();
                    low[i][j]=first ? series[j] : std::min(low[i][j],series[j]);
                    high[i][j]=first ? series[j] : std::max(high[i][j],series[j]);
                    if (high[i][j]-low[i][j]>limit) return false;
                }
            }
            // Equal durations let us cross-check the stored mean and drift
            // against the summary even when raw files are no longer present.
            const auto begin=series.begin()+measureBegin, end=series.begin()+measureEnd;
            const auto [minBin,maxBin]=std::minmax_element(begin,end);
            const auto bound=i<temperatureCount ? "temp_span_k" : key.endsWith("_w") ? "power_span_w" : "rpm_span";
            const auto span=spans[key].toDouble(-1);
            if (span<0 || span>p[bound].toDouble() || *maxBin-*minBin>span+roundoff) return false;
            const auto mid=begin+binsPerPhase/2;
            const auto early=std::accumulate(begin,mid,0.)/(mid-begin);
            const auto late=std::accumulate(mid,end,0.)/(end-mid);
            if (std::abs(std::midpoint(early,late)-m[key].toDouble())>roundoff) return false;
            if (i<temperatureCount && (!drift[key].isDouble() || std::abs(drift[key].toDouble())>driftLimit ||
                std::abs(late-early-drift[key].toDouble())>roundoff)) return false;
        }
        first=false;
        return true;
    }
};

struct Curves {
    // Each independent run has the same weight. Retain only the 24
    // temperature offsets per run for matching and reference dispersion.
    Shape centre{};
    std::vector<Shape> runs;

    bool collect(const QJsonArray &group, Conditions &conditions) {
        runs.reserve(group.size());
        for (const auto &entry:group) {
            auto &shape=runs.emplace_back();
            if (!conditions.read(entry.toObject(),shape)) return false;
            for (size_t i=0;i<centre.size();++i)
                for (int j=0;j<binCount;++j) centre[i][j]+=shape[i][j]/group.size();
        }
        return true;
    }

    double radius() const {
        double maximum=0;
        for (const auto &shape:runs) maximum=std::max(maximum,distance(centre,shape));
        return maximum;
    }
};
} // namespace

Curve::Curve(qint64 loadStart, qint64 measureStart, qint64 cooldownStart, qint64 end) {
    // Protocol validation bounds the duration to one hour in whole seconds,
    // so all subdivisions are exact integer microseconds.
    const std::array boundaries{loadStart,measureStart,cooldownStart,end};
    for (int i=0;i<binCount;++i) {
        const auto phase=i/binsPerPhase;
        edges[i]=boundaries[phase]+(boundaries[phase+1]-boundaries[phase])/binsPerPhase*(i%binsPerPhase);
    }
    edges.back()=end;
}

void Curve::observe(const QJsonObject &row) {
    if (!verified) return;
    const auto policy=row["cpu_epp"].toString().trimmed();
    const bool first=epp.isEmpty();
    if (first) {
        epp=policy;
        boost=row["cpu_boost"];
    }
    if (policy.isEmpty() || policy!=epp || !boost.isBool() || row["cpu_boost"]!=boost ||
        row["ac_online"]!=true || row["fan_errno"]!=0) {
        verified=false;
        return;
    }
    for (const auto *key:{"cpu_c","gpu_c","cpu_w","gpu_w","fans.ktc_xmg fan1","fans.ktc_xmg fan2",
                          "fan_mode","fan_errno","profile","cpu_epp","cpu_boost","ac_online"}) {
        // A cumulative counter may only be primed at the first baseline
        // sample. Coverage is always checked for every actual curve bin.
        if (first && std::string_view(key)=="cpu_w" && !row["cpu_w"].isDouble()) continue;
        if (!quality::usable(row,key)) {
            verified=false;
            return;
        }
    }
}

void Curve::add(Signal signal, double value, qint64 from, qint64 to) {
    const auto index=static_cast<size_t>(signal);
    if (index>=signalCount || from>=to || to<=edges.front() || from>=edges.back()) return;
    const auto first=std::upper_bound(edges.begin(),edges.end(),std::max(edges.front(),from));
    for (auto i=first-edges.begin()-1;i<binCount && edges[i]<to;++i) {
        const auto duration=std::min(to,edges[i+1])-std::max(from,edges[i]);
        auto &bin=data[index][i];
        bin.duration+=duration;
        bin.integral+=value*duration;
    }
}

QJsonObject Curve::result() const {
    QJsonObject out{{"cpu_epp",epp},{"cpu_boost",boost}};
    bool complete=verified;
    for (size_t i=0;i<signalCount;++i) {
        QJsonArray values;
        for (int j=0;j<binCount;++j) {
            const auto &bin=data[i][j];
            if (bin.duration<=0 || bin.duration!=edges[j+1]-edges[j]) break;
            values.append(bin.integral/bin.duration);
        }
        if (values.size()==binCount) out[names[i]]=values;
        else complete=false;
    }
    out["verified"]=complete;
    return out;
}

QJsonObject assess(const QJsonObject &request,const QJsonObject &comparison,const QJsonObject &degradedComparison) {
    QJsonObject result;
    auto finish=[&](const QString &state,const QString &message) {
        result["state"]=state;
        result["message"]=message;
        return result;
    };
    const auto clean=request["reference"].toArray(), current=request["current"].toArray();
    const auto degraded=request["degraded"].toArray();
    if (comparison["mode"]!="cooling" || comparison["paired"]!=false)
        return finish("unavailable","Die Kühlprüfung benötigt unabhängige Gruppen im Modus cooling.");
    const auto error=validateCoolingGroups(clean,current,degraded);
    if (!error.isEmpty()) return finish("unavailable",error);
    const auto tolerance=clean.first().toObject()["protocol"].toObject()["technical_tolerance_k"].toDouble();
    if (!(tolerance>0 && tolerance<=maxTemperatureC))
        return finish("unavailable","Vor dem Test eine technische Toleranz in Kelvin festlegen.");
    Conditions conditions;
    Curves good, now, old;
    if (!good.collect(clean,conditions) || !now.collect(current,conditions) ||
        !old.collect(degraded,conditions))
        return finish("unavailable","Vollständige Kurven mit geprüfter Plateauphase, gleichem Energieprofil und passender Leistung und Drehzahl sind erforderlich.");

    const auto cleanDistance=distance(good.centre,now.centre);
    result["distance_clean_k"]=cleanDistance;
    if (!degraded.isEmpty()) {
        result["degraded_n"]=degraded.size();
        const auto separation=distance(good.centre,old.centre);
        result["distance_degraded_k"]=distance(old.centre,now.centre);
        result["separation_k"]=separation;
        // Do not classify overlapping reference clouds or amplify a
        // negligible shape difference caused by a shifted baseline.
        if (degradedComparison["verdict"]!="higher" || separation<=tolerance ||
            separation<=good.radius()+old.radius()+roundoff)
            return finish("inconclusive","Die Messungen vor der Reinigung grenzen sich nicht eindeutig von der sauberen Referenz ab.");
    }

    const auto referenceMean=comparison["mean_reference_k"].toDouble();
    if (current.size()==1) {
        const auto prediction=comparison["prediction_95_k"].toArray();
        if (prediction.size()==2 && comparison["mean_current_k"].toDouble()>prediction.last().toDouble() &&
            comparison["difference_k"].toDouble()>tolerance)
            return finish("repeat","Einzellauf auffällig. Bitte bei gleichen Bedingungen unabhängig wiederholen.");
        return finish("inconclusive","Eine Einzelmessung reicht für einen Wartungshinweis nicht aus.");
    }
    if (comparison["verdict"]=="within_tolerance" || comparison["verdict"]=="lower")
        return finish("clear","Die CPU-Erwärmung gegenüber der Ansaugluft liegt innerhalb der Toleranz oder niedriger.");
    if (comparison["verdict"]!="higher")
        return finish("inconclusive","Eine erhöhte CPU-Erwärmung ist nicht ausreichend belegt.");

    // A single extreme run must not drive a maintenance warning. Every new
    // run must support the direction and, if available, the curve match.
    for (size_t i=0;i<now.runs.size();++i) {
        const auto run=current.at(qsizetype(i)).toObject();
        if (run["metrics"].toObject()["delta_cpu_k"].toDouble()<=referenceMean+tolerance)
            return finish("inconclusive","Die erhöhte Erwärmung bestätigt sich nicht in allen Wiederholungen.");
        if (!degraded.isEmpty()) {
            const auto &shape=now.runs[i];
            if (distance(shape,old.centre)+roundoff>=distance(shape,good.centre))
                return finish("inconclusive","Die CPU ist wärmer, aber die Kurven liegen nicht durchgehend näher am Zustand vor der Reinigung.");
        }
    }
    return finish("warning",degraded.isEmpty()
        ? "Kühlung prüfen. Die CPU erwärmt sich wiederholt stärker als bei der Referenz. Luftzufuhr und Lüfter prüfen."
        : "Kühlung prüfen. Die CPU erwärmt sich wiederholt stärker und die Kurven liegen näher am Zustand vor der Reinigung.");
}
} // namespace ktc::thermal
