#include "stepanalysis.hpp"
#include "steps.hpp"
#include "telemetry.hpp"
#include <cassert>

namespace {
using namespace ktc;
QJsonObject sample(int seq,int step,int clock) {
    QJsonObject row{{"step",step},{"duty_pct",steps::dutyPct[step-1]},{"seq",seq},
        {"mono_us",seq*500'000},{"elapsed_ms",seq*500},{"boot_id","boot"},{"session_id","test"},
        {"segment",0},{"cpu_mhz",clock},{"cpu_c",70},{"gpu_c",65},{"cpu_w",40},{"gpu_w",80},
        {"gpu_pct",30},{"amd_status",0},{"gpu_thermal",false},{"gpu_power_cap",false},
        {"gpu_power_brake",false},{"throughput",7000},{"cpu_throughput",555}};
    QJsonObject quality;
    for (const auto &key:row.keys()) {
        const auto unit=key=="cpu_throughput"?QString("MiB/s"):
                        key=="throughput"?QString("GFLOP/s"):expectedUnit(key);
        quality[key]=QJsonObject{{"age_ms",0},{"state","valid"},{"source","fixture"},{"unit",unit}};
    }
    row["quality"]=quality;
    return row;
}

void disturbance() {
    auto lower=sample(2,1,1000);
    lower["gpu_w"]=120;
    lower["cpu_c"]=74;
    auto drop=sample(3,2,605);
    drop["amd_status"]=2048;
    drop["gpu_power_cap"]=true;
    drop["aborted"]=true;
    auto report=steps::analyze({QJsonObject{},sample(1,1,4150),lower,drop});
    assert(report["samples"]==3 && report["below_1ghz"]==1 && report["near_600mhz"]==1);
    const auto stages=report["stages"].toArray();
    assert(stages.size()==2);
    const auto first=stages.at(0).toObject(), second=stages.at(1).toObject();
    assert(first["min_cpu_mhz"]==1000 && first["max_cpu_c"]==74 && first["avg_gpu_w"]==100);
    assert(first["avg_cpu_throughput"]==555 && first["avg_throughput"]==7000);
    assert(second["step"]==2 && second["amd_flags"].toObject()["EDC_CPU"]==1);
    assert(second["gpu_flags"].toObject()["gpu_power_cap"]==1);
    assert(second["gpu_flags"].toObject()["gpu_thermal"]==0);
    const auto event=report["first_drop"].toObject();
    assert(event["previous"].toObject()["cpu_mhz"]==1000);
    assert(event["current"].toObject()["cpu_mhz"]==605);
    assert(event["current"].toObject()["amd_flags"].toArray().contains("EDC_CPU"));
    assert(!report["message"].toString().isEmpty());
}
void workerDrop() {
    auto row=sample(1,2,3600);
    row["core_mhz"]=QJsonArray{4900,605};
    auto quality=row["quality"].toObject();
    quality["core_mhz"]=QJsonObject{{"source","CPPC"},{"unit","MHz"},{"state","valid"},{"age_ms",1}};
    row["quality"]=quality;
    const auto result=steps::analyze({row},1);
    assert(result["below_1ghz"]==0 && result["worker"].toObject()["near_600mhz"]==1);
    assert(result["first_drop"].toObject()["current"].toObject()["worker_mhz"]==605);
    assert(result["message"].toString().contains("605"));
    assert(steps::analyze({row},2)["first_drop"].isNull());
}
void gaps() {
    workerDrop();
    assert(steps::analyze({})["first_drop"].isNull());
    auto gap=sample(1,1,600);
    auto quality=gap["quality"].toObject();
    for (const auto *key:{"cpu_mhz","gpu_thermal","amd_status","cpu_w"}) {
        auto q=quality[key].toObject();
        q["age_ms"]=curve::maxAgeMs+1;
        quality[key]=q;
    }
    auto invalid=quality["gpu_w"].toObject();
    invalid["state"]="error";
    quality["gpu_w"]=invalid;
    gap["quality"]=quality;
    auto report=steps::analyze({gap});
    assert(report["first_drop"].isNull() && report["valid_clocks"]==0);
    const auto stage=report["stages"].toArray().first().toObject();
    assert(stage["min_cpu_mhz"].isNull() && stage["avg_cpu_w"].isNull());
    assert(stage["avg_gpu_w"].isNull() && stage["amd_flags"].isNull());
    assert(!stage["gpu_flags"].toObject().contains("gpu_thermal"));
    assert(steps::analyze({gap,sample(4,1,650)})["first_drop"].toObject()["previous"].isNull());
    auto bad=sample(2,1,600);
    bad["duty_pct"]=-1;
    auto beyond=sample(3,1,600);
    beyond["step"]=int(steps::count)+1;
    report=steps::analyze({bad,beyond,sample(4,1,0),sample(5,1,4100)});
    assert(report["invalid_steps"]==2 && report["valid_clocks"]==1 && report["below_1ghz"]==0);
    report=steps::analyze({sample(1,1,549),sample(2,1,550),sample(3,1,650),sample(4,1,651)});
    assert(report["below_1ghz"]==4 && report["near_600mhz"]==2);
    assert(report["first_drop"].toObject()["current"].toObject()["cpu_mhz"]==549);
}
}
int main() { disturbance(); gaps(); }
