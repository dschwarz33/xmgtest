#include "runner.hpp"
#include "energypolicy.hpp"
#include "steps.hpp"
#include <sched.h>
#include "gpuwork.hpp"
#include "combinedwork.hpp"
#include "benchmark.hpp"
#include "capture.hpp"
#include "driver.hpp"
#include "fanclient.hpp"
#include "fanlimits.h"
#include "limits.hpp"
#include "present.hpp"
#include "profiles.hpp"
#include "sensors.hpp"
#include "../driver/xne16a25.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLockFile>
#include <QScopeGuard>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fcntl.h>
#include <optional>
#include <thread>
#include <utility>
#include <time.h>

namespace ktc {
namespace {
using Progress = std::function<void(const QJsonObject &)>;
constexpr int baselineSeconds=10, loadSeconds=5, measureSeconds=15, cooldownSeconds=10;
constexpr int minPhaseSeconds=2, maxPhaseSeconds=120, maxCpuLoadSeconds=60;
constexpr int minActiveBaselineSeconds=5;
constexpr int maxGpuLoadSeconds=int(gpu_detail::maxDurationUs/usPerSecond);
constexpr int gpuBusyAtStartPct=65;
constexpr double operationsPerGiga=1e9;
constexpr char gpuUnit[]="GFLOP/s";
constexpr char gpuSource[]="CUDA FP32 FMA";
constexpr int maxAgeMs=curve::maxAgeMs;
constexpr auto safetyWindowUs=maxAgeMs*usPerMs;
constexpr auto samplePeriodUs=defaultIntervalMs*usPerMs;
constexpr auto cancelPeriodUs=25*usPerMs;
constexpr auto profilePeriodUs=2*usPerSecond;
constexpr int bytesPerMiB=1024*1024, blockBytes=bytesPerMiB/4;
constexpr int maxProtocolBytes=64*1024;
constexpr int maxReplayTemperatureC=150;
constexpr int countStartSamples=3;
// Conservative stop policy for this particular test. These are NOT silicon ratings.
constexpr int cpuStopC=curve::temperatures.back();
constexpr int gpuStopC=80;
constexpr int startupHeadroomC=5;
// Short, moderate combined pilot. These are application cutoffs, not power settings.
constexpr int pairStartCpuC=77, pairStartGpuC=70;
constexpr int pairStopCpuC=84, pairStopGpuC=78;
constexpr int pairBusyCpuPct=20, pairBusyGpuPct=35;
constexpr int cpuRestMultiplier=3;
constexpr qint64 maxHashUs=50*usPerMs;
constexpr int minIntakeC=0;
constexpr char workVersion[]="1";
constexpr char throughputUnit[]="MiB/s";
const QString cpuName="AMD Ryzen 9 9955HX3D 16-Core Processor";
const QString gpuName="NVIDIA GeForce RTX 5090 Laptop GPU";

struct Plan {
    QString workload, output;
    QJsonObject protocol;
    qint64 loadAt=0, measureAt=0, cooldownAt=0, endAt=0;
    bool poe=false;
    const runner::Trial *trial=nullptr;
    bool simulate() const {return workload=="simulate";}
    bool cpu() const {return workload=="cpu";}
    bool gpu() const {return workload=="gpu";}
    bool stepped() const {return workload=="steps";}
    bool combined() const {return workload=="combined" || stepped();}
    bool needsCuda() const {return gpu() || combined();}
    bool activeTest() const {return cpu() || needsCuda();}
    QString phase(qint64 elapsed) const {
        if (elapsed<loadAt) return "Baseline";
        if (elapsed<measureAt) return "Load";
        if (elapsed<cooldownAt) return "Measure";
        if (elapsed<endAt) return "Cooldown";
        return "Complete";
    }
};

QJsonObject fail(const QString &reason) {
    return {{"ok",false},{"phase","Aborted"},{"message",reason}};
}

QString parse(QStringList args,Plan &plan) {
    QSet<QString> seen;
    QString path;
    std::optional<double> intake;
    while (!args.isEmpty()) {
        const auto key=args.takeFirst();
        if (seen.contains(key)) return "Doppelte Option.";
        seen.insert(key);
        if (key=="--apply" || key=="--poe2") continue;
        if (args.isEmpty() || args.first().isEmpty() || args.first().startsWith("--"))
            return "Fehlender Wert für "+key;
        const auto value=args.takeFirst();
        if (key=="--workload") plan.workload=value;
        else if (key=="--output") plan.output=QFileInfo(value).absoluteFilePath();
        else if (key=="--protocol") path=value;
        else if (key=="--intake-c") {
            bool ok=false;
            intake=QString(value).replace(',','.').toDouble(&ok);
            if (!ok || !std::isfinite(*intake)) return "Ungültige Ansauglufttemperatur.";
        } else return "Unbekannte Option für den Messlauf.";
    }
    if (!plan.activeTest() && !plan.simulate() && plan.workload!="observe")
        return "Lastart auswählen (simulate, observe, cpu, gpu, combined oder steps).";
    if (plan.activeTest()!=seen.contains("--apply"))
        return "Nur interne Lasttests benötigen und akzeptieren --apply.";
    plan.poe=seen.contains("--poe2");
    if (plan.poe && plan.workload!="observe") return "--poe2 ist nur bei observe möglich.";
    const QFileInfo destination(plan.output);
    if (plan.output.isEmpty() || destination.fileName().isEmpty() || destination.exists() ||
        destination.isSymLink() || !destination.dir().exists())
        return "Einen neuen Ordner in einem vorhandenen Verzeichnis angeben.";
    auto &p=plan.protocol;
    if (plan.stepped()) {
        if (!path.isEmpty()) return "Der Stufentest verwendet ausschließlich den festen Ablauf.";
        QJsonArray duties;
        for (const int duty:steps::dutyPct) duties.append(duty);
        p={{"mode","system"},{"machine","XMG NEO 16 A25"},{"label","Stufenlast mit konstanter CPU-Arbeit"},
           {"baseline_s",baselineSeconds},{"load_s",steps::warmupSeconds},
           {"measure_s",steps::totalSeconds-steps::warmupSeconds},{"cooldown_s",cooldownSeconds},
           {"step_s",steps::seconds},{"duties_pct",duties},{"fan_mode","mainboard"},
           {"abort_ccd_c",steps::stopCcdC}};
    } else if (!path.isEmpty()) {
        if (QFileInfo(path).size()>maxProtocolBytes || (p=readObject(path)).isEmpty())
            return "Ungültiges, unlesbares oder zu großes Protokoll.";
    } else {
        const auto ramp=plan.combined()?runner::combinedLoadSeconds:plan.gpu()?runner::gpuLoadSeconds:loadSeconds;
        const auto measure=plan.combined()?runner::combinedMeasureSeconds:plan.gpu()?runner::gpuMeasureSeconds:measureSeconds;
        p={{"mode","system"},{"baseline_s",baselineSeconds},{"load_s",ramp},
           {"measure_s",measure},{"cooldown_s",cooldownSeconds}};
    }
    if (p.value("mode")!="system" && p.value("mode")!="cooling")
        return "Protokollmodus system oder cooling erforderlich.";
    for (const auto *field:{"baseline_s","load_s","measure_s","cooldown_s"}) {
        const int seconds=p.value(field).toInt();
        if (seconds<minPhaseSeconds || (seconds>maxPhaseSeconds && !plan.stepped()))
            return "Pro Phase sind 2 bis 120 ganze Sekunden erlaubt.";
    }
    plan.loadAt=p.value("baseline_s").toInteger()*usPerSecond;
    plan.measureAt=plan.loadAt+p.value("load_s").toInteger()*usPerSecond;
    plan.cooldownAt=plan.measureAt+p.value("measure_s").toInteger()*usPerSecond;
    plan.endAt=plan.cooldownAt+p.value("cooldown_s").toInteger()*usPerSecond;
    for (const auto *key:{"max_age_ms","max_gap_ms"}) {
        if (!p.contains(key)) continue;
        const int value=p.value(key).toInt(-1);
        if (value<1 || value>maxIntervalMs || (QString(key)=="max_gap_ms" && value<defaultIntervalMs))
            return "Zeitgrenzen passen nicht zum Abfrageintervall.";
    }
    for (const auto *key:{"abort_cpu_c","abort_gpu_c","baseline_span_k","temp_span_k","power_span_w",
                           "rpm_span","intake_span_k","baseline_match_k","power_match_w","rpm_match",
                           "intake_match_k","measured_throughput"})
        if (p.contains(key) && !(p.value(key).toDouble()>0)) return "Ungültige Vorgabe für "+QString(key);
    for (const auto *key:{"abort_cpu_c","abort_gpu_c"})
        if (p.value(key).toDouble()>maxReplayTemperatureC) return "Ungültige Abbruchtemperatur.";
    if (intake) {
        p["intake_c"]=*intake;
        p["intake_source"]="Manuelle Angabe am Lufteinlass";
    }
    if (p.contains("intake_c") && (!p.value("intake_c").isDouble() ||
        p.value("intake_c").toDouble()<minIntakeC || p.value("intake_c").toDouble()>runner::maxIntakeC))
        return "Für die Ansaugluft sind 0 bis 50 °C zulässig.";
    p.remove("host");
    p["runner_workload"]=plan.workload;
    p["simulation"]=plan.simulate();
    if (plan.activeTest()) {
        const auto maxLoadSeconds=plan.stepped()?steps::totalSeconds:plan.combined()?runner::maxCombinedSeconds:
                                  plan.gpu()?maxGpuLoadSeconds:maxCpuLoadSeconds;
        if (plan.combined() && (p.contains("measured_throughput") || p.contains("measured_cpu_throughput")))
            return "Der Kombitest misst beide Durchsätze selbst.";
        if (plan.loadAt<minActiveBaselineSeconds*usPerSecond ||
            plan.cooldownAt-plan.loadAt>maxLoadSeconds*usPerSecond)
            return QString("Mindestens %1 s Leerlauf und höchstens %2 s Last inklusive Messung erforderlich.")
                .arg(minActiveBaselineSeconds).arg(maxLoadSeconds);
        if (p.contains("fan_mode") && p.value("fan_mode")!="mainboard")
            return "Die interne Last ist nur mit Mainboardautomatik möglich.";
        const double cpuLimit=plan.stepped()?steps::stopCpuC:plan.combined()?pairStopCpuC:cpuStopC;
        const double gpuLimit=plan.stepped()?steps::stopGpuC:plan.combined()?pairStopGpuC:gpuStopC;
        p["abort_cpu_c"]=std::min(cpuLimit,p.value("abort_cpu_c").toDouble(cpuLimit));
        p["abort_gpu_c"]=std::min(gpuLimit,p.value("abort_gpu_c").toDouble(gpuLimit));
        if (plan.needsCuda()) {
            p["workload"]="KTC CUDA FP32 FMA";
            p["load_point"]=QString("RTX 5090 Laptop · %1 Blöcke × %2 Threads · %3 FMA je Thread · getaktete Last")
                .arg(gpu_detail::blocks).arg(gpu_detail::threads).arg(gpu_detail::iterations*gpu_detail::fmasPerLoop);
            if (plan.combined()) {
                p["workload"]="KTC SHA-256 + CUDA FP32 FMA";
                p["load_point"]=QString("CPU · 1 Thread · %1 KiB SHA-256 · Pause × %2 + ")
                    .arg(blockBytes/1024).arg(cpuRestMultiplier)+p["load_point"].toString();
                p["cpu_throughput_unit"]=throughputUnit;
                if (plan.stepped()) {
                    p["workload"]="KTC SHA-256 + CUDA FP32 Stufentest";
                    p["load_point"]=QString("CPU · 1 SHA-256-Thread ohne Pausen · CUDA · %1 Stufen à %2 s")
                        .arg(steps::count).arg(steps::seconds);
                }
            }
        } else {
            p["workload"]="KTC SHA-256";
            p["load_point"]="CPU · 1 Thread · 256 KiB je Block";
        }
        p["power_source"]="AC0";
    }
    if (plan.simulate()) {
        p["workload"]="Simulation";
        p["machine"]="Virtuelles Testgerät";
        p["load_point"]="Synthetische CPU- und GPU-Werte";
        p["power_source"]="Simulation";
        p["fan_mode"]="mainboard";
        if (!p.contains("intake_c")) p["intake_c"]=22;
        p["intake_source"]="Simulation";
    }
    if (plan.simulate() && !p.contains("setup")) p["setup"]="Simulation";
    if (plan.activeTest() || plan.simulate()) {
        p.remove("measured_throughput");
        p["workload_version"]=workVersion;
        p["throughput_unit"]=plan.needsCuda()?gpuUnit:throughputUnit;
    }
    return {};
}

qint64 bootUs() {
    timespec clock{};
    if (::clock_gettime(CLOCK_BOOTTIME,&clock)) return -1;
    constexpr int nsPerUs=1000;
    return clock.tv_sec*usPerSecond+clock.tv_nsec/nsPerUs;
}

// Only the lifetime of our own SHA thread is affected. Select an allowed
// logical CPU in the same 96 MiB L3 group that supplies the CPPC median.
int selectWorkerCpu() {
    cpu_set_t allowed;
    if (sched_getaffinity(0,sizeof allowed,&allowed)) return -1;
    constexpr int cacheKiB=96*1024;
    for (int id=0;id<CPU_SETSIZE;++id) {
        if (!CPU_ISSET(id,&allowed)) continue;
        QFile size(QString("/sys/devices/system/cpu/cpu%1/cache/index3/size").arg(id));
        if (size.open(QIODevice::ReadOnly) && size.readLine().trimmed()==QByteArray::number(cacheKiB)+"K")
            return id;
    }
    return -1;
}

// One owned thread. The time limits include suspend, and cannot be prolonged
// by a stalled GUI, blocked sysfs access or delayed acquisition.
class CpuWork {
    const int pinnedCpu;
    std::atomic<qint64> heartbeat{0};
    std::atomic<quint64> blocks{0};
    std::atomic_bool fault{false};
    std::jthread worker;
public:
    explicit CpuWork(int target=-1):pinnedCpu(target) {}
    bool prepare() const {return true;}
    QString error() const {return failed() ? "CPU-Last oder Überwachung ausgefallen." : QString();}
    bool start(const std::atomic_bool &stop,qint64 cutoff,const std::atomic_bool *release=nullptr) {
        const auto now=bootUs();
        if (worker.joinable() || stop || now<0 || cutoff<=now ||
            (pinnedCpu>=0 && (!release || pinnedCpu>=CPU_SETSIZE)) ||
            cutoff-now>(pinnedCpu>=0?steps::totalSeconds:release?runner::maxCombinedSeconds:maxCpuLoadSeconds)*usPerSecond) return false;
        heartbeat.store(now);
        try {
            worker=std::jthread([this,&stop,cutoff,release](std::stop_token token) {
                try {
                    if (pinnedCpu>=0) {
                        cpu_set_t one;
                        CPU_ZERO(&one);
                        CPU_SET(pinnedCpu,&one);
                        if (sched_setaffinity(0,sizeof one,&one)) { fault=true; return; }
                    }
                    const QByteArray block(blockBytes,'K');
                    QCryptographicHash hash(QCryptographicHash::Sha256);
                    // SHA-256 of blockBytes copies of 'K', independently calculated.
                    const auto expected=QByteArray::fromHex(
                        "969f3bcc02f99eada21923ac429c8ce3c8c762efb630024bca61f8e937e6fa90");
                    static_assert(blockBytes==262144);
                    qint64 next=0;
                    constexpr qint64 pollUs=usPerMs;
                    while (!stop && !token.stop_requested()) {
                        const auto beat=heartbeat.load();
                        const auto at=bootUs();
                        if (at<0 || beat>at || at-beat>=safetyWindowUs) { fault=true; break; }
                        if (at>=cutoff) break;
                        if (release && (!release->load() || at<next)) {
                            const auto delay=at<next?std::min(pollUs,next-at):pollUs;
                            std::this_thread::sleep_for(std::chrono::microseconds(delay));
                            continue;
                        }
                        if (stop || token.stop_requested()) break;
                        hash.reset();
                        hash.addData(block);
                        if (hash.resultView()!=QByteArrayView(expected)) { fault=true; break; }
                        if (release) {
                            const auto finish=bootUs();
                            if (finish<=at || finish-at>maxHashUs) { fault=true; break; }
                            if (pinnedCpu<0) next=finish+cpuRestMultiplier*(finish-at);
                        }
                        ++blocks;
                    }
                } catch (...) { fault=true; }
            });
        } catch (...) { return false; }
        return true;
    }
    bool active() const {return worker.joinable();}
    void requestStop() { if (active()) worker.request_stop(); }
    void end() {
        requestStop();
        if (active()) worker.join();
    }
    void beat(qint64 stamp) {heartbeat=stamp;}
    bool failed() const {return fault.load();}
    quint64 count() const {return blocks.load();}
};

} // namespace
bool runner::mainsOnline() {
    QFile ac("/sys/class/power_supply/AC0/online");
    return ac.open(QIODevice::ReadOnly) && ac.readLine().trimmed()=="1";
}
namespace {
using runner::mainsOnline;
QString allowedMachine(const QJsonObject &host,const QJsonObject &row) {
    if (host["cpu"]!=cpuName || host["gpu"]!=gpuName || host["sku"]!=KTC_PRODUCT_SKU ||
        host["board"]!=KTC_BOARD_NAME || host["bios"]!=KTC_BIOS || host["ec"]!=KTC_EC)
        return "Die interne Last ist auf das geprüfte XNE16A25 mit 9955HX3D und RTX 5090 beschränkt.";
    const auto driver=detail::driverStatus("/sys",row["fans"].toObject());
    if (driver["active"]!=true || driver["status"]!="reading" || driver["read_only"]!=false ||
        !driver["other_modules"].toArray().empty())
        return "Der XMG-Treiber ist nicht eindeutig verfügbar.";
    return {};
}
bool fresh(const QJsonObject &sample,const QString &name) {
    const auto entry=sample["quality"].toObject().value(name).toObject();
    const auto age=entry["age_ms"].toInteger(-1);
    const auto cache=entry.contains("cache_ms")?entry["cache_ms"].toInteger(-1):0;
    return entry["state"]=="valid" && age>=0 && age<=maxAgeMs && cache>=0 && cache<=maxAgeMs-age;
}

QJsonObject quality(const QString &source,const QString &unit,qint64 stamp) {
    return {{"source",source},{"unit",unit},{"mono_us",stamp},{"age_ms",0},{"state","valid"}};
}

QJsonObject simulateRow(const QString &session,const QDateTime &start,int index,const Plan &plan) {
    const auto offset=samplePeriodUs*index;
    const auto stamp=offset+usPerSecond;
    const bool loaded=offset>=plan.loadAt && offset<plan.cooldownAt;
    const auto base=loaded ? 65 : 44;
    const double ripple=index%2 ? 0.25 : 0;
    const QJsonObject fans{{"ktc_xmg fan1",loaded?3500:2200},{"ktc_xmg fan2",loaded?3600:2300}};
    QJsonObject values{{"cpu_c",base+ripple},{"gpu_c",base-3+ripple},{"cpu_mhz",loaded?4200:2300},
                       {"cpu_w",loaded?35:15},{"gpu_w",loaded?60:20},{"fan_mode","mainboard"},
                       {"fan_errno",0},{"profile","balanced"},{"throughput",loaded?640:0}};
    QJsonObject data;
    for (auto it=values.cbegin();it!=values.cend();++it) {
        const auto unit=it.key()=="throughput"?QString(throughputUnit):expectedUnit(it.key());
        data[it.key()]=quality("simulation",unit,stamp);
    }
    for (const auto &fan:fans.keys()) data["fans."+fan]=quality("simulation","rpm",stamp);
    values["quality"]=data;
    values["fans"]=fans;
    values["extra"]=QJsonObject{};
    values["schema"]=telemetrySchema;
    values["time"]=start.addMSecs(offset/usPerMs).toString(Qt::ISODateWithMs);
    values["mono_us"]=stamp;
    values["begin_us"]=stamp;
    values["seq"]=index+1;
    values["elapsed_ms"]=offset/usPerMs;
    values["segment"]=0;
    values["session_id"]=session;
    values["boot_id"]="simulation-"+session;
    values["simulation"]=true;
    values["events"]=QJsonArray{};
    values["diagnoses"]=QJsonArray{};
    return values;
}

void addEvent(QJsonObject &row,const QString &kind,const QString &message) {
    auto events=row.value("events").toArray();
    events.append(eventAt(row,kind,"runner",message));
    row["events"]=events;
}
bool writeJson(const QString &path,const QJsonObject &obj) {
    QFile f(path);
    const auto bytes=QJsonDocument(obj).toJson(QJsonDocument::Indented);
    return f.open(QIODevice::WriteOnly|QIODevice::NewOnly) &&
           f.write(bytes)==bytes.size() && f.flush();
}
QString publish(const Plan &plan,const QTemporaryDir &temp,const Samples &rows,
                const QJsonObject &host,const QJsonObject &report) {
    const auto path=temp.filePath("capture");
    if (const auto reason=saveBundle(rows,host,path); !reason.isEmpty()) return reason;
    if (!writeJson(path+"/protocol.json",plan.protocol) || !writeJson(path+"/result.json",report))
        return "Protokoll oder Auswertung konnten nicht geschrieben werden.";
    const auto src=QFile::encodeName(path),dest=QFile::encodeName(plan.output);
    if (::renameat2(AT_FDCWD,src.constData(),AT_FDCWD,dest.constData(),RENAME_NOREPLACE))
        return "Ordner konnte nicht angelegt werden. Ziel inzwischen belegt oder Dateisystem ungeeignet.";
    return {};
}
} // namespace

bool runner::feedbackReady(const QJsonObject &sample,qint64 nowUs) {
    const auto rowUs=sample.value("mono_us").toInteger(-1);
    if (rowUs<=0 || rowUs>nowUs) return false;
    const auto fields=sample.value("quality").toObject();
    const auto fans=sample.value("fans").toObject();
    for (const auto *channel:{KTC_DRIVER " fan1",KTC_DRIVER " fan2"}) {
        const auto rpm=fans.value(channel).toInt(-1);
        const auto meta=fields.value("fans."+QString(channel)).toObject();
        const auto stamp=meta.value("mono_us").toInteger(-1);
        if (rpm<curve::minFeedbackRpm || rpm>KTC_MAX_RPM || meta.value("state")!="valid" ||
            meta.value("cache_ms").toInteger(-1)!=KTC_CACHE_MS ||
            !fan_limits::rpmCurrent(stamp,nowUs) || stamp>rowUs ||
            meta.value("age_ms").toInteger(-1)!=(rowUs-stamp)/usPerMs) return false;
    }
    return true;
}

namespace {
QString checkBase(const QJsonObject &s,const QJsonObject &board,bool onMains,bool starting,bool stepped) {
    if (!onMains || s["ac_online"]!=true || !fresh(s,"ac_online"))
        return "Der Netzbetrieb ist nicht bestätigt.";
    const auto quality=s["quality"].toObject();
    if (quality["fan_mode"].toObject()["state"]!="valid" ||
        quality["fan_errno"].toObject()["state"]!="valid" ||
        board["available"]!=true || board["owner"]!=false || board["mode"]!="mainboard" ||
        board["error"]!=0 || s["fan_mode"]!="mainboard" || s["fan_errno"]!=0 ||
        (starting && board["probed"]!=true))
        return "Die Mainboardautomatik ist nicht bestätigt.";
    if (s["profile"].toString().isEmpty() ||
        s["quality"].toObject().value("profile").toObject().value("state")!="valid")
        return "Aktives Leistungsprofil unbekannt.";
    if (!runner::feedbackReady(s,monotonicUs()))
        return "Beide Lüfter müssen eine aktuelle Drehzahl melden.";
    for (const auto *key:{"cpu_c","gpu_c"}) {
        const double temp=s.value(key).toDouble(-1);
        const auto limit=QString(key)=="cpu_c" ? (stepped?steps::stopCpuC:cpuStopC)-(starting?startupHeadroomC:0)
                                                   : (stepped?steps::stopGpuC:gpuStopC)-(starting?startupHeadroomC:0);
        if (!fresh(s,key) || !(temp>0 && temp<limit))
            return "Temperatur fehlt, ist veraltet oder erreicht die Testgrenze für "+QString(key);
        if (starting) {
            const double ec=board.value(key).toDouble(-1);
            if (!(ec>0 && ec<limit)) return "EC-Temperatur fehlt oder erreicht die Startgrenze.";
        }
    }
    if (!fresh(s,"gpu_thermal") || s["gpu_thermal"]!=false ||
        !fresh(s,"gpu_power_brake") || s["gpu_power_brake"]!=false)
        return "GPU-Schutzstatus fehlt oder eine Begrenzung ist aktiv.";
    if (fresh(s,"amd_status")) {
        for (const auto &flag:amdFlags(static_cast<quint32>(s["amd_status"].toInteger())))
            if (flag.startsWith("THM_") || flag.startsWith("PROCHOT"))
                return "AMD meldet "+flag+".";
    }
    if (fresh(s,"cpu_mhz") && s["cpu_mhz"].toDouble()<lowClockMHz)
        return "Aktive CPU-Kerne sind unter 1 GHz gefallen.";
    return {};
}

QString checkCuda(const QJsonObject &s,const QJsonObject &board,bool onMains,bool starting,bool stepped) {
    const auto issue=checkBase(s,board,onMains,starting,stepped);
    if (!issue.isEmpty()) return issue;
    if (!fresh(s,"gpu_w") || !(s["gpu_w"].toDouble()>0.) ||
        !fresh(s,"gpu_pct") || s["gpu_pct"].toInt(-1)<0 || s["gpu_pct"].toInt()>100 ||
        !fresh(s,"gpu_mhz") || s["gpu_mhz"].toInt()<=0)
        return "Aktuelle GPU-Leistung, Auslastung oder Takt fehlen.";
    if (starting && s["gpu_pct"].toInt()>=gpuBusyAtStartPct)
        return "Die GPU ist bereits stark ausgelastet. Andere Last zuerst beenden.";
    if (!fresh(s,"amd_status") || s["amd_status"].toInteger(-1)<0) return "Der Schutzstatus des AMD-Prozessors ist nicht aktuell.";
    return {};
}

QString checkPair(const QJsonObject &s,const QJsonObject &board,bool onMains,bool starting,bool stepped) {
    const auto issue=checkCuda(s,board,onMains,starting,stepped);
    if (!issue.isEmpty()) return issue;
    const auto energy=s["quality"].toObject()["cpu_w"].toObject();
    if (!fresh(s,"cpu_w") || energy["source"]!="powercap" || energy["unit"]!="W" ||
        energy["interval_us"].toInteger()<=0 || energy["interval_us"].toInteger()>safetyWindowUs ||
        !(s["cpu_w"].toDouble()>0.))
        return "Die CPU-Paketleistung fehlt oder ist veraltet.";
    const auto cpuLoad=s["cpu_pct"].toDouble(-1);
    if (!fresh(s,"cpu_pct") || cpuLoad<0 || cpuLoad>100)
        return "Die CPU-Auslastung ist nicht aktuell.";
    if (starting && (cpuLoad>=pairBusyCpuPct || s["gpu_pct"].toInt()>=pairBusyGpuPct))
        return "Zu viel Hintergrundlast für den Kombitest.";
    if (stepped) {
        for (const auto *key:{"ccd1_c","ccd2_c"}) {
            const auto c=s.value(key).toDouble();
            if (!fresh(s,key) || c<=0 || c>=steps::stopCcdC)
                return "CCD-Temperatur fehlt oder erreicht die Stoppgrenze.";
        }
        if (!fresh(s,"gpu_power_cap") || !s["gpu_power_cap"].isBool())
            return "Der NVIDIA-Status zur Leistungsgrenze fehlt.";
    } else if (s["cpu_c"].toDouble()>=pairStopCpuC || s["gpu_c"].toDouble()>=pairStopGpuC)
        return "Temperaturgrenze des Kombitests erreicht.";
    if (starting && (std::max(s["cpu_c"].toDouble(),board["cpu_c"].toDouble())>=pairStartCpuC ||
                     std::max(s["gpu_c"].toDouble(),board["gpu_c"].toDouble())>=pairStartGpuC))
        return "Für den Kombitest zuerst abkühlen lassen.";
    return {};
}

} // namespace

QString runner::checkCpu(const QJsonObject &s,const QJsonObject &board,bool ac,bool start) {
    return checkBase(s,board,ac,start,false);
}
QString runner::checkGpu(const QJsonObject &s,const QJsonObject &board,bool ac,bool start) {
    return checkCuda(s,board,ac,start,false);
}
QString runner::checkCombined(const QJsonObject &s,const QJsonObject &board,bool ac,bool start) {
    return checkPair(s,board,ac,start,false);
}
QString runner::checkSteps(const QJsonObject &s,const QJsonObject &board,bool ac,bool start) {
    return checkPair(s,board,ac,start,true);
}

namespace {
template<class Worker>
QJsonObject execute(Plan &plan,const std::atomic_bool &stop,const Progress &progress,Worker &work,
                    const std::function<void()> &seal,Samples *published) {
    auto notify=[&](const QString &phase,const QString &message,const QJsonObject &sample={}) {
        if (!progress) return;
        progress({{"phase",phase},{"message",message},{"sample",sample},
                  {"elapsed_ms",sample.value("elapsed_ms").toInteger()},
                  {"total_ms",plan.endAt/usPerMs},{"cpu_c",sample.value("cpu_c")},
                  {"gpu_c",sample.value("gpu_c")},{"throughput",sample.value("throughput")},
                  {"throughput_unit",plan.protocol.value("throughput_unit")},
                  {"cpu_throughput",sample.value("cpu_throughput")},
                  {"cpu_throughput_unit",plan.protocol.value("cpu_throughput_unit")}});
    };
    auto refuse=[&](const QString &why) {
        seal();
        notify("Aborted",why);
        return fail(why);
    };
    if (stop) return refuse("Messung vor dem Start abgebrochen.");
    notify("Prepare","Messung wird vorbereitet.");
    QTemporaryDir temp(QFileInfo(plan.output).dir().absoluteFilePath(".ktc-run-XXXXXX"));
    if (!temp.isValid()) return refuse("Der Zielordner kann nicht angelegt werden.");
    std::optional<QLockFile> gate;
    if (plan.trial) {
        if (!plan.trial->gate || !plan.trial->gate->isLocked() || !plan.trial->validate)
            return refuse("Die Vergleichssperre fehlt.");
    } else if (plan.activeTest()) {
        const auto runtime=QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
        if (runtime.isEmpty()) return refuse("Kein Laufzeitverzeichnis für die Sperre.");
        gate.emplace(runtime+"/ktc-cooling.lock");
        gate->setStaleLockTime(0);
        if (!gate->tryLock(0)) return refuse("Kühlung, Profil oder Messlauf sind bereits belegt.");
    }
    QJsonObject host;
    std::optional<Telemetry> telemetry;
    std::optional<Sensors> sensors;
    std::optional<Present> game;
    if (plan.simulate()) {
        host={{"simulation",true},{"cpu","simuliert"},{"gpu","simuliert"},
              {"bios","simuliert"},{"ec","simuliert"},{"nvidia","simuliert"},
              {"fan_driver","simuliert"},{"kernel","simuliert"}};
    } else {
        host=hostInfo();
        if (plan.activeTest() && !mainsOnline()) return refuse("Netzbetrieb für den Test erforderlich.");
        telemetry.emplace();
        telemetry->primeBoard();
        sensors.emplace();
        if (plan.poe) game.emplace();
    }
    const auto session=QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto wallStart=QDateTime::currentDateTimeUtc();
    QString profile,reason,lastPhase;
    qint64 start=0,startBoot=0,last=0,next=0,refresh=0,elapsed=0,throughputAt=0;
    quint64 previousCount=0;
    [[maybe_unused]] quint64 previousCpuCount=0;
    int currentStep=0;
    qint64 lastClockAt=0;
    const auto guard=plan.stepped()?runner::checkSteps:plan.combined()?runner::checkCombined:plan.gpu()?runner::checkGpu:runner::checkCpu;
    Samples rows;
    constexpr int extraSamples=4;
    const auto maxCount=plan.endAt/samplePeriodUs+extraSamples;
    rows.reserve(static_cast<size_t>(maxCount));
    if (plan.needsCuda()) {
        // Initialization may compile PTX. Keep it out of every timed phase.
        if (plan.combined()) {
            telemetry->primeResources();
            // Collect real counter differences even for the preflight.
            std::this_thread::sleep_for(std::chrono::microseconds(samplePeriodUs));
            if (stop) return refuse("Kombitest vor der Prüfung abgebrochen.");
        }
        const auto begin=monotonicUs();
        profile=telemetry->readProfile(ProfileRead::DuringFanControl);
        auto probe=makeSample(sensors->readForBenchmark(stop),profile,0);
        const auto rpm=fan_limits::RpmTimes::fromSample(probe);
        telemetry->complete(probe,begin);
        auto issue=allowedMachine(host,probe);
        if (issue.isEmpty() && plan.trial) issue=plan.trial->validate(probe);
        if (issue.isEmpty()) issue=guard(probe,fanControlStatus(true),mainsOnline(),true);
        if (!issue.isEmpty()) return refuse(issue);
        if (stop || monotonicUs()-begin>safetyWindowUs || !rpm.current(monotonicUs()))
            return refuse("GPU-Vorprüfung unterbrochen oder Drehzahl abgelaufen.");
        if (!work.prepare()) return refuse(work.error().isEmpty()?"CUDA konnte nicht starten.":work.error());
        // A slow driver startup must not leave an expired board reading
        // on the first measured row. Workload admission still probes directly.
        if (stop) return refuse("GPU-Vorbereitung abgebrochen.");
        telemetry->primeBoard();
        telemetry->primeResources(); // Exclude CUDA setup from all power intervals.
        if (plan.combined())
            std::this_thread::sleep_for(std::chrono::microseconds(samplePeriodUs));
    }
    bool launched=false;
    for (int index=0; index<maxCount && reason.isEmpty(); ++index) {
        if (!plan.simulate()) {
            while (!stop) {
                const auto waitUs=next-monotonicUs();
                if (waitUs<=0) break;
                std::this_thread::sleep_for(std::chrono::microseconds(std::min(cancelPeriodUs,waitUs)));
            }
        }
        if (stop) {reason="Messung auf Wunsch abgebrochen."; break;}
        QJsonObject row;
        fan_limits::RpmTimes rpm{};
        if (plan.simulate()) row=simulateRow(session,wallStart,index,plan);
        else {
            const auto begin=monotonicUs();
            // Full configuration at measurement boundaries. Refresh the
            // existing sampler, never add a second policy traversal.
            const bool boundary=!index || plan.phase(begin-start)!=lastPhase;
            if (boundary) sensors->refreshPolicies();
            if (boundary || begin>=refresh) {
                profile=telemetry->readProfile(ProfileRead::DuringFanControl);
                refresh=begin+profilePeriodUs;
            }
            row=makeSample(sensors->readForBenchmark(stop),profile,0);
            if (plan.stepped())
                row["cpu_limit_mhz"]=cpuLimitMHz(row.value("_policies").toObject(),
                                                 plan.protocol.value("worker_cpu").toInt(-1));
            if (game) game->append(row);
            if (plan.activeTest()) rpm=fan_limits::RpmTimes::fromSample(row);
            telemetry->complete(row,begin);
        }
        const auto stamp=row.value("mono_us").toInteger();
        if (!index) {
            start=stamp;
            startBoot=bootUs();
            next=start;
            row["host"]=host;
        }
        elapsed=stamp-start;
        row["elapsed_ms"]=elapsed/usPerMs;
        const auto phase=plan.phase(elapsed);
        if (index && (stamp<=last || stamp-last>safetyWindowUs ||
            row.value("segment")!=rows.front().value("segment")))
            reason="Messung unterbrochen oder Sensorantwort zu spät.";
        if (index && (row.value("profile")!=rows.front().value("profile") ||
            (row.value("profile")=="unknown" &&
                (!row.value("energy")["tuned"].isString() ||
                 row.value("energy")["tuned"]!=rows.front().value("energy")["tuned"]))))
            reason="Leistungsprofil oder Lüfterzuständigkeit haben sich geändert.";
        else if (index && row.value("fan_mode")!=rows.front().value("fan_mode"))
            reason=row.value("fan_mode")=="unavailable"
                ? "Die Mainboardautomatik ist nicht bestätigt."
                : "Leistungsprofil oder Lüfterzuständigkeit haben sich geändert.";
        if (index && row.value("ac_online")!=rows.front().value("ac_online"))
            reason="Netzstatus hat sich geändert.";
        for (const auto *key:{"cpu_c","gpu_c"}) {
            const auto limit=plan.protocol.value("abort_"+QString(key));
            if (limit.isDouble() && (!fresh(row,key) || row.value(key).toDouble()>=limit.toDouble()))
                reason="Temperaturgrenze erreicht oder Sensor fehlt für "+QString(key);
        }
        if (!fresh(row,"cpu_c")) reason="CPU-Temperatur ist nicht aktuell.";
        if (plan.activeTest()) {
            const bool begin=!launched && phase=="Load";
            if ((!index || begin) && reason.isEmpty()) reason=allowedMachine(host,row);
            if (reason.isEmpty() && plan.trial) reason=plan.trial->validate(row);
            if (reason.isEmpty()) {
                const auto board=runner::boardForCheck(begin,[](bool probe){return fanControlStatus(probe);});
                if (board.contains("previous_error"))
                    row["previous_fan_error"]=board.value("previous_error");
                reason=guard(row,board,mainsOnline(),begin);
            }
            const auto now=bootUs();
            if (!rpm.current(monotonicUs(),now) || startBoot<0 || now<startBoot ||
                now-startBoot-elapsed>safetyWindowUs ||
                monotonicUs()-row.value("begin_us").toInteger()>safetyWindowUs)
                reason="Die Sicherheitsprüfung hat zu lange gedauert.";
            if (work.failed()) reason=work.error().isEmpty()?"Last oder Überwachung ausgefallen.":work.error();
            if (stop) reason="Messung abgebrochen.";
            if (begin && reason.isEmpty()) {
                if (rows.size()<countStartSamples || !work.start(stop,startBoot+plan.cooldownAt))
                    reason=work.error().isEmpty()?"Die Last konnte nicht sicher gestartet werden.":work.error();
                else {
                    launched=true;
                    throughputAt=now;
                    if (plan.stepped()) {
                        currentStep=1;
                        lastClockAt=now;
                    }
                }
            } else if (work.active()) {
                if (plan.stepped()) {
                    // Attribute each completed interval to its previous grant.
                    row["step"]=currentStep;
                    row["duty_pct"]=steps::duty(currentStep);
                    if (rows.back().value("step").toInt()!=currentStep)
                        addEvent(row,"benchmark_step",QString("Stufe %1 · CUDA-Tastgrad %2 %")
                            .arg(currentStep).arg(steps::duty(currentStep)));
                    const auto core=plan.protocol.value("worker_cpu").toInt(-1);
                    const auto clocks=row.value("core_mhz").toArray();
                    if (core>=0 && core<clocks.size() && fresh(row,"core_mhz") && clocks[core].toDouble()>0) {
                        lastClockAt=now;
                        if (clocks[core].toDouble()<lowClockMHz && reason.isEmpty())
                            reason="Takt des belasteten Kerns unter 1 GHz.";
                    }
                    if (now-lastClockAt>=steps::missingClockUs && reason.isEmpty())
                        reason="Kein gültiger CPU-Takt unter Stufenlast.";
                    if (elapsed<plan.cooldownAt && now<startBoot+plan.cooldownAt) {
                        const auto grant=steps::number(now,startBoot+plan.cooldownAt);
                        if ((grant<currentStep || grant>currentStep+1) && reason.isEmpty())
                            reason="Ungültiger Stufenwechsel.";
                        currentStep=grant;
                    }
                }
                if (!reason.isEmpty() || elapsed>=plan.cooldownAt) work.end();
                else work.beat(now);
                const auto interval=now-throughputAt;
                const auto record=[&](const QString &key,quint64 current,quint64 &previous,
                                      double scale,const char *source,const char *unit) {
                    if (current<=previous || interval<=0) return false;
                    row[key]=double(current-previous)*scale*usPerSecond/double(interval);
                    auto q=row.value("quality").toObject();
                    auto meta=quality(source,unit,stamp);
                    meta["interval_us"]=interval;
                    q[key]=meta;
                    row["quality"]=q;
                    previous=current;
                    return true;
                };
                constexpr double cpuScale=double(blockBytes)/bytesPerMiB;
                const bool cuda=plan.needsCuda();
                const bool progressOk=record("throughput",work.count(),previousCount,
                    cuda?1./operationsPerGiga:cpuScale,cuda?gpuSource:"SHA-256",cuda?gpuUnit:throughputUnit);
                if constexpr (requires { work.cpuCount(); }) {
                    const bool cpuOk=record("cpu_throughput",work.cpuCount(),previousCpuCount,
                                            cpuScale,"SHA-256",throughputUnit);
                    if ((!cpuOk || !progressOk) && reason.isEmpty())
                        reason="Der Kombitest meldet keinen gemeinsamen Rechenfortschritt.";
                } else if (!progressOk && phase=="Measure" && reason.isEmpty()) {
                    reason="Kein Fortschritt der Testlast.";
                }
                throughputAt=now;
            }
            if (!launched && elapsed>=plan.measureAt && reason.isEmpty())
                reason="Die Lastphase konnte nicht rechtzeitig beginnen.";
        }
        if (stop && reason.isEmpty()) reason="Messung abgebrochen.";
        if (phase!=lastPhase && reason.isEmpty()) addEvent(row,"benchmark_phase",phase);
        // Only our own worker is stopped. External workloads are observational.
        if (!reason.isEmpty()) work.end();
        rows.push_back(std::move(row));
        if (!reason.isEmpty() || elapsed>=plan.endAt) break;
        // Do not race this tick's serialized GET/CHECK or delay the work
        // counters behind our own periodic EC probe. The worker remains
        // asynchronous and has at most one outstanding request.
        if (telemetry && !stop) telemetry->prefetchStatus();
        if (!plan.simulate() || phase!=lastPhase)
            notify(phase,plan.simulate()?"Simulierte Messung":"Messung läuft.",rows.back());
        lastPhase=phase;
        last=stamp;
        next+=samplePeriodUs;
        if (next<=stamp) next=stamp+samplePeriodUs;
    }
    work.end();
    seal();
    if (work.failed() && reason.isEmpty()) reason=work.error();
    if (rows.empty()) return refuse(reason.isEmpty()?"Keine Messwerte.":reason);
    if (reason.isEmpty() && (elapsed<plan.endAt || work.failed() || stop))
        reason="Messung wurde vorzeitig beendet.";
    if (!reason.isEmpty()) {
        rows.back()["aborted"]=true;
        addEvent(rows.back(),"benchmark_abort",reason);
    }
    auto protocol=plan.protocol;
    protocol["host"]=host;
    auto assessment=benchmark(protocol,rows);
    if (!reason.isEmpty()) assessment["message"]=reason;
    assessment["simulation"]=plan.simulate();
    if (const auto issue=publish(plan,temp,rows,host,assessment); !issue.isEmpty()) return refuse(issue);
    const auto finalPhase=assessment.value("phase").toString("Aborted");
    const auto text=assessment.value("message").toString();
    notify(finalPhase,text,rows.back());
    QJsonObject result{{"ok",assessment.value("ok")},{"message",text},{"phase",finalPhase},{"bundle",plan.output},
            {"protocol",plan.protocol},{"assessment",assessment},{"samples",qint64(rows.size())},
            {"simulation",plan.simulate()},{"workload",plan.workload},{"load_started",launched}};
    if (published) *published=std::move(rows);
    return result;
}
} // namespace

QJsonObject runBenchmark(const QStringList &args,const std::atomic_bool &stop,const Progress &progress) {
    return runner::runControlled(args,stop,progress,[]{});
}

QJsonObject runner::runControlled(const QStringList &args,const std::atomic_bool &stop,
                                  const Progress &progress,const std::function<void()> &seal,Samples *published,const Trial *trial) {
    bool sealed=false;
    const auto finalize=[&] {
        if (!std::exchange(sealed,true) && seal) seal();
    };
    const auto onExit=qScopeGuard(finalize);
    if (published) published->clear();
    Plan plan;
    if (const auto reason=parse(args,plan); !reason.isEmpty()) {
        auto failure=fail(reason);
        failure["reason"]="usage";
        return failure;
    }
    if (trial) {
        if (!plan.activeTest() || plan.stepped()) return fail("Ungeeignete Vergleichslast.");
        plan.trial=trial;
        plan.protocol["setup"]=trial->setup;
        plan.protocol["comparison_id"]=trial->series;
    }
    if (plan.needsCuda()) {
        if (!GpuWork::built()) return fail("Dieser Build enthält keine CUDA-Unterstützung.");
        GpuWork worker(plan.stepped()?GpuWork::Mode::Steps:GpuWork::Mode::Fixed);
        if (plan.combined()) {
            int target=-1;
            if (plan.stepped() && !stop) {
                target=selectWorkerCpu();
                if (target<0) return fail("Kein freigegebener V-Cache-Kern für die konstante CPU-Arbeit.");
                plan.protocol["worker_cpu"]=target;
            }
            CpuWork cpu(target);
            runner::CombinedWork both(cpu,worker);
            return execute(plan,stop,progress,both,finalize,published);
        }
        return execute(plan,stop,progress,worker,finalize,published);
    }
    CpuWork worker;
    return execute(plan,stop,progress,worker,finalize,published);
}
} // namespace ktc
