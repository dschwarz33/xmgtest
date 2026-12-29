#include "profilecompare.hpp"
#include "benchmark.hpp"
#include "benchmarklimits.hpp"
#include "capture.hpp"
#include "energypolicy.hpp"
#include "energy_limits.h"
#include "limits.hpp"
#include "quality.hpp"
#include "tunedconfig.hpp"
#include <QCryptographicHash>
#include <QDateTime>
#include <QDirIterator>
#include <QJsonDocument>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <numeric>

namespace ktc::comparison {
bool usablePolicies(const QJsonObject &snapshot) {
    if (snapshot["coverage"]!="complete") return false;
    bool active=false;
    for (const auto &v:expandedPolicies(snapshot)) {
        const auto p=v.toObject();
        if (!p["cpus"].isString()) return false;
        if (p["cpus"].toString().isEmpty()) continue;
        active=true;
        if (p["id"].toString().isEmpty() || p["driver"].toString().isEmpty() ||
            p["governor"].toString().isEmpty() || p["epp"].toString().isEmpty() ||
            p["min_khz"].toInteger()<=0 || p["max_khz"].toInteger()<p["min_khz"].toInteger() ||
            (!p["boost"].isBool() && !snapshot["boost"].isBool())) return false;
    }
    return active;
}
namespace {
using Values=QList<double>;
QJsonObject fail(const QString &why) {return {{"ok",false},{"message",why}};}
double median(Values data) {
    std::sort(data.begin(),data.end());
    const auto n=data.size();
    return std::midpoint(data[(n-1)/2],data[n/2]);
}

double spread(const Values &data) {
    if (data.size()<2) return 0;
    const auto mean=std::accumulate(data.begin(),data.end(),0.)/data.size();
    double sum=0.;
    for (const auto v:data) sum+=(v-mean)*(v-mean);
    return std::sqrt(sum/(data.size()-1));
}

QStringList channels(const QString &kind) {
    if (kind=="cpu") return {"cpu_mib_s"};
    if (kind=="gpu") return {"gpu_gflops"};
    if (kind=="combined") return {"cpu_mib_s","gpu_gflops"};
    if (kind=="game") return {"p99_ms"};
    return {};
}

QString digest(const QJsonObject &values) {
    return QString::fromLatin1(QCryptographicHash::hash(QJsonDocument(values).toJson(QJsonDocument::Compact),
                                                        QCryptographicHash::Sha256).toHex());
}

bool positive(const QJsonValue &x) {
    return x.toDouble()>0 && x.toDouble()<=benchmark_limits::maxWorkUnitsPerSecond;
}

// An observed game clip starts after warm-up. Only the real frame distribution
// from the mapped capture can supply a P99, never per-interval maxima.
QString frames(const Samples &rows,const QJsonObject &host,int seconds,QJsonObject &out) {
    const auto source=host["mangohud"].toObject();
    const auto n=source["matched"].toInteger();
    if (source["source"]!="MangoHud Classic" || source["percentile_method"]!="nearest_rank" ||
        source["alignment"]!="manual" || source["gaps"]!=0 || !positive(source["p99_ms"]) ||
        source["p99_ms"].toDouble()>source["peak_ms"].toDouble() ||
        n<minFrames || n>maxFrames || source["sha256"].toString().isEmpty())
        return "Vollständige MangoHud-Bildzeiten mit P99 erforderlich.";
    auto last=rows.front()["mono_us"].toInteger();
    const auto start=last;
    auto seq=rows.front()["seq"].toInteger();
    double totalMs=0;
    qint64 matched=0;
    for (const auto &row:rows) {
        if (&row!=&rows.front()) {
            const auto now=row["mono_us"].toInteger();
            if (now<=last || now-last>maxGameGapMs*usPerMs || row["seq"].toInteger()!=++seq)
                return "Lücke im Spielmitschnitt.";
            last=now;
        }
        if (!row["mango_count"].isDouble() && &row==&rows.front()) continue;
        const auto count=row["mango_count"].toInteger();
        if (!quality::usable(row,"mango_count") || !quality::usable(row,"mango_mean_ms") ||
            count<=0 || count>n-matched || !positive(row["mango_mean_ms"]))
            return "Unvollständige Bildabdeckung im Spielmitschnitt.";
        totalMs+=row["mango_mean_ms"].toDouble()*count;
        matched+=count;
    }
    const auto duration=qint64(seconds)*millisecondsPerSecond;
    if (matched!=n || std::abs((last-start)/usPerMs-duration)>defaultIntervalMs ||
        !(totalMs>0) || std::abs(totalMs-duration)>maxGameGapMs)
        return "Spielmessdauer und zugeordnete Einzelbilder passen nicht zusammen.";
    out["p99_ms"]=source["p99_ms"];
    out["frames"]=n;
    out["fps"]=millisecondsPerSecond*n/totalMs;
    out["frame_source"]=source["sha256"];
    return {};
}

// Keep the clock and the effective power ceiling separate. Missing observations
// never become zeroes and an incomplete limit channel stays unknown.
void secondary(const Samples &rows,qint64 beginUs,qint64 endUs,QJsonObject &out) {
    double mhz=0,watts=0;
    int clocks=0,limits=0,samples=0;
    QMap<QString,int> flags;
    for (const auto &row:rows) {
        const auto elapsed=row["mono_us"].toInteger()-rows.front()["mono_us"].toInteger();
        if (elapsed<beginUs || elapsed>=endUs) continue;
        ++samples;
        if (quality::usable(row,"cpu_mhz")) {mhz+=row["cpu_mhz"].toDouble();++clocks;}
        if (quality::usable(row,"gpu_enforced_limit_w") && positive(row["gpu_enforced_limit_w"])) {
            watts+=row["gpu_enforced_limit_w"].toDouble();
            ++limits;
        }
        for (const auto *key:{"gpu_power_brake","gpu_power_cap","gpu_thermal"})
            if (quality::usable(row,key) && row[key]==true) ++flags[key];
        if (quality::usable(row,"amd_status"))
            for (const auto &flag:amdFlags(quint32(row["amd_status"].toInteger()))) ++flags[flag];
    }
    out["cpu_mhz"]=clocks?QJsonValue(mhz/clocks):QJsonValue();
    out["clock_samples"]=clocks;
    out["gpu_enforced_limit_w"]=limits && limits==samples?QJsonValue(watts/limits):QJsonValue();
    QJsonObject reasons;
    for (auto it=flags.begin();it!=flags.end();++it) reasons[it.key()]=it.value();
    out["reported_limits"]=reasons;
}

QString invalidSample(const QJsonObject &row,const QJsonObject &first) {
    const auto e=row["energy"].toObject();
    const auto initial=first["energy"].toObject();
    const auto age=e["age_ms"].toInteger(-1);
    if (row["simulation"]==true || row["aborted"]==true || row["workload_failed"]==true ||
        row["ac_online"]!=true || !quality::usable(row,"ac_online") ||
        row["fan_mode"]!=first["fan_mode"] || row["fan_errno"]!=0 ||
        !quality::usable(row,"fan_mode") || row["segment"]!=first["segment"] ||
        row["session_id"]!=first["session_id"] || row["boot_id"]!=first["boot_id"])
        return "Netzversorgung, Steuerzustand oder Sitzung ungültig.";
    const auto stamp=e["mono_us"].toInteger(-1);
    const auto rowUs=row["mono_us"].toInteger(-1);
    if (stamp<=0 || rowUs<stamp || (rowUs-stamp)/usPerMs!=age ||
        e["tuned_owner"]!=initial["tuned_owner"] || e["owner"]!=initial["owner"] || e["active"]!=first["profile"] || e["active"]!=row["profile"] ||
        !quality::usable(row,"profile") || e["tuned"]!=initial["tuned"] ||
        age<0 || age>std::chrono::duration_cast<std::chrono::milliseconds>(energy::maxProviderAge).count() ||
        e["holds"]!=initial["holds"] || !e["holds"].isArray() || e["holds"].toArray().size()>1 ||
        e["degraded"]!=initial["degraded"] || e["inhibited"]!=initial["inhibited"])
        return "Dienst, aktive Profile, Anforderungen oder Einschränkungen unklar oder verändert.";
    for (const auto &event:row["events"].toArray())
        if (event.toObject()["kind"]=="energy_changed" || (event.toObject()["kind"]=="overflow" && event.toObject()["source"]=="PowerProfiles")) return "Profilwechsel während der Messung.";
    return {};
}

QString settings(const QJsonObject &snapshot,QJsonObject &common,QJsonObject &side) {
    QJsonArray topology,choices;
    const auto policies=expandedPolicies(snapshot);
    if (snapshot["state"]!="valid" || !usablePolicies(snapshot)) return "CPU-Policies fehlen oder sind veraltet.";
    for (const auto &v:policies) {
        const auto p=v.toObject();
        if (p["cpus"].toString().isEmpty()) continue;
        topology.append(QJsonArray{p["id"],p["cpus"],p["driver"]});
        choices.append(QJsonArray{p["governor"],p["epp"],p["boost"],p["min_khz"]});
    }
    common["topology"]=topology;
    common["amd_pstate"]=snapshot["amd_pstate"];
    side["policy"]=choices;
    side["boost"]=snapshot["boost"];
    side["platform"]=snapshot["platform_profile"];
    return {};
}
}

QJsonObject extract(const Samples &rows,const QJsonObject &host,const QJsonObject &p,const QJsonObject &assessment) {
    const auto kind=p["runner_workload"].toString();
    const bool game=kind=="game";
    if (channels(kind).isEmpty() || rows.empty() || host["post_complete"]==false || p["simulation"]==true)
        return fail("Keine vollständige unterstützte Arbeitslast.");
    QJsonObject common;
    for (const auto *k:{"board","sku","cpu","gpu","bios","ec","software","kernel","nvidia","fan_driver"}) {
        if (host[k].toString().trimmed().isEmpty()) return fail("Plattformangabe fehlt für "+QString(k));
        common[k]=host[k];
    }
    const auto platform=digest(common);
    for (const auto *k:{"load_point","setup","workload","workload_version"}) {
        if (p[k].toString().trimmed().isEmpty()) return fail("Protokollangabe fehlt für "+QString(k));
        common[k]=p[k];
    }
    for (const auto *k:{"load_s","measure_s","baseline_s","cooldown_s"}) {
        if (game && (QString(k)=="baseline_s" || QString(k)=="cooldown_s")) continue;
        if (p[k].toInt()<=0 || p[k].toInt()>maxSeconds) return fail("Ungültiger Zeitplan.");
        common[k]=p[k];
    }
    const auto &first=rows.front();
    const auto e=first["energy"].toObject();
    if (!tuned::identifier(e["tuned"].toString()) || !e["owner"].toString().startsWith(':') ||
        !e["tuned_owner"].toString().startsWith(':') ||
        first["profile"].toString().isEmpty() || first["fan_mode"]!="mainboard" ||
        first["session_id"].toString().isEmpty() || first["boot_id"].toString().isEmpty())
        return fail("Eindeutige Profil- oder Sitzungskennung fehlt.");
    const auto holds=e["holds"].toArray();
    if (!holds.isEmpty() && (holds.first()["ApplicationId"]!="xmg-thermik" ||
        holds.first()["Profile"]!=first["profile"]))
        return fail("Fremde Anforderung in der Aufnahme.");
    QJsonObject out{{"workload",kind},{"tuned",e["tuned"]},{"active",e["active"]},
                    {"session",first["session_id"]},{"start",first["time"]},{"end",rows.back()["time"]},
                    {"verification",e["verification"]},{"degraded",e["degraded"]},{"inhibited",e["inhibited"]}};
    QJsonObject base,side;
    if (const auto error=settings(first["cpu_policy"].toObject(),base,side);!error.isEmpty()) return fail(error);
    for (const auto &row:rows) {
        if (const auto why=invalidSample(row,first);!why.isEmpty()) return fail(why);
        QJsonObject next,choices;
        if (const auto error=settings(row["cpu_policy"].toObject(),next,choices);!error.isEmpty()) return fail(error);
        if (next!=base || choices!=side) return fail("CPU-Topologie, Plattformprofil oder CPU-Einstellungen wechselten innerhalb eines Laufs.");
    }
    common["platform"]=base;
    common["fan_mode"]=first["fan_mode"];
    side["active"]=e["active"];
    side["degraded"]=e["degraded"];
    side["inhibited"]=e["inhibited"];
    out["host_sha256"]=platform;
    out["conditions"]=digest(common);
    out["selection"]=digest(side);
    out["platform"]=side["platform"];
    out["setup"]=p["setup"];
    if (game) {
        if (const auto why=frames(rows,host,p["measure_s"].toInt(),out);!why.isEmpty()) return fail(why);
    } else {
        if (assessment["ok"]!=true || assessment["phase"]!="Complete" || assessment["session_id"]!=first["session_id"] ||
            p["simulation"]!=false || p["power_source"]!="AC0" || p.contains("measured_throughput"))
            return fail("Unvollständiger Lauf oder fremde Durchsatzquelle.");
        const auto metrics=assessment["metrics"].toObject(),sources=assessment["sources"].toObject();
        for (const auto *key:{"baseline_cpu_c","baseline_gpu_c","cpu_w","gpu_w","cpu_c","gpu_c"})
            out[key]=metrics[key];
        if (kind!="gpu") {
            const auto key=kind=="combined"?"cpu_throughput":"throughput";
            if (!positive(metrics[key]) || sources[key]!="SHA-256" || p[QString(key)+"_unit"]!="MiB/s" ||
                !positive(metrics["cpu_w"]) || sources["cpu_w"]!="powercap")
                return fail("Geprüfter SHA-256-Durchsatz oder CPU-Paketleistung unvollständig.");
            out["cpu_mib_s"]=metrics[key];
            out["joule_mib"]=metrics["cpu_w"].toDouble()/metrics[key].toDouble();
        }
        if (kind!="cpu") {
            if (!positive(metrics["throughput"]) || sources["throughput"]!="CUDA FP32 FMA" ||
                p["throughput_unit"]!="GFLOP/s" || !positive(metrics["gpu_w"]) || sources["gpu_w"]!="NVML")
                return fail("Geprüfter CUDA-Durchsatz oder GPU-Leistung unvollständig.");
            out["gpu_gflops"]=metrics["throughput"];
        }
        const auto begin=qint64(p["baseline_s"].toInt()+p["load_s"].toInt())*usPerSecond;
        secondary(rows,begin,begin+p["measure_s"].toInt()*usPerSecond,out);
    }
    out["ok"]=true;
    return out;
}

QJsonObject statistics(QList<QJsonObject> runs,const QString &a,const QString &b) {
    if (a.isEmpty() || b.isEmpty() || a==b) return fail("Zwei unterschiedliche TuneD-Profile sind erforderlich.");
    if (runs.isEmpty() || runs.size()>importRuns) return fail("Keine Läufe oder zu viele Läufe.");
    QSet<QString> sessions,rawFrames;
    QMap<QString,QList<QJsonObject>> groups;
    for (const auto &row:std::as_const(runs)) {
        const auto kind=row["workload"].toString(),id=row["session"].toString();
        if (row["ok"]!=true || channels(kind).isEmpty() || id.isEmpty() || sessions.contains(id) ||
            row["conditions"].toString().isEmpty() || row["selection"].toString().isEmpty())
            return fail("Doppelte, unvollständige oder ungültige Aufnahme.");
        if (row["host_sha256"]!=runs.constFirst()["host_sha256"])
            return fail("Unterschiedliche Hardware, Firmware, Treiber oder Anwendungsversionen.");
        sessions.insert(id);
        if (kind=="game") {
            const auto raw=row["frame_source"].toString();
            if (raw.isEmpty() || rawFrames.contains(raw)) return fail("Bildzeiten fehlen oder wurden mehrfach verwendet.");
            rawFrames.insert(raw);
        }
        groups[kind].append(row);
    }
    int direction=0;
    bool conflict=false;
    int pairs=0;
    QJsonArray summaries,results;
    for (const auto &run:std::as_const(runs)) results.append(run);
    for (auto it=groups.begin();it!=groups.end();++it) {
        auto &group=it.value();
        if (group.size()%sides || group.size()>standardPairs*sides)
            return fail("Unvollständige Paarung oder mehr als vier Paare je Lastart.");
        std::sort(group.begin(),group.end(),[](const auto &l,const auto &r){
            return l["start"].toString()<r["start"].toString();
        });
        QDateTime previous;
        QMap<QString,QString> perSide;
        for (qsizetype i=0;i<group.size();++i) {
            const auto &r=group.at(i);
            const auto profile=r["tuned"].toString();
            const bool expectedA=(i/sides)%sides==i%sides;
            if (profile!=(expectedA?a:b)) return fail("Erwartet werden eindeutige Profile in zeitlicher Folge AB, BA, AB, BA.");
            const auto start=QDateTime::fromString(r["start"].toString(),Qt::ISODateWithMs);
            const auto end=QDateTime::fromString(r["end"].toString(),Qt::ISODateWithMs);
            if (!start.isValid() || !end.isValid() || start>=end || (previous.isValid() && start<=previous))
                return fail("Fehlende oder überlappende Messzeiten.");
            previous=end;
            if (r["conditions"]!=group.first()["conditions"] ||
                (perSide.contains(profile) && perSide[profile]!=r["selection"].toString()))
                return fail("Aufbau, Plattform, Lastversion, Zeitplan oder wiederholte Einstellungen weichen ab.");
            perSide[profile]=r["selection"].toString();
        }
        pairs+=int(group.size())/sides;
        for (const auto &metric:channels(it.key())) {
            Values delta,left,right;
            QJsonArray detail;
            for (qsizetype i=0;i<group.size();i+=sides) {
                const auto &x=group.at(i),&y=group.at(i+1);
                const bool ab=x["tuned"]==a;
                const auto &ra=ab?x:y,&rb=ab?y:x;
                if (!positive(ra[metric]) || !positive(rb[metric])) return fail("Primäre Messgröße fehlt.");
                const auto av=ra[metric].toDouble(),bv=rb[metric].toDouble();
                const auto gain=metric=="p99_ms"?bv-av:av-bv;
                left<<av;
                right<<bv;
                delta<<gain;
                detail.append(QJsonObject{{"order",ab?"AB":"BA"},{"a",av},{"b",bv},{"gain",gain},
                               {"gain_pct",percent*gain/bv}});
            }
            const auto med=median(delta);
            const auto repeat=std::max({spread(left),spread(right),spread(delta)});
            const int sign=med>0?1:-1;
            const bool consistent=std::all_of(delta.begin(),delta.end(),[sign](double d){return sign*d>0;});
            int winner=0;
            if (delta.size()>=standardPairs && consistent && std::abs(med)>repeat) winner=sign;
            if (winner && direction && direction!=winner) conflict=true;
            if (winner) direction=winner;
            summaries.append(QJsonObject{{"workload",it.key()},{"metric",metric},{"pairs",detail},
                {"median",med},{"spread",delta.size()>1?QJsonValue(spread(delta)):QJsonValue()},
                {"repeat",delta.size()>1?QJsonValue(repeat):QJsonValue()},
                {"winner",winner>0?"A":winner<0?"B":"open"}});
        }
    }
    return {{"ok",true},{"profile_a",a},{"profile_b",b},{"pairs",pairs},{"conflict",conflict},
            {"channels",summaries},{"runs",results},{"message",conflict?"Zielkonflikt zwischen den Arbeitslasten.":
                direction?"Vorteil je Messgröße ausgewertet.":"Vorteil offen."}};
}

static QJsonObject loadFolder(const QString &folder,const QString &a,const QString &b,bool requireSeries) {
    if (folder.isEmpty() || !QFileInfo(folder).isDir()) return fail("Messordner fehlt.");
    QList<QJsonObject> runs;
    // A managed run is only reusable within its complete series. Also
    // accept a directory of finished series to expose cross-workload tradeoffs.
    const auto manifest=folder+"/comparison.json";
    const bool managed=QFileInfo::exists(manifest);
    const auto report=managed?readObject(manifest):QJsonObject{};
    const auto id=report.value("comparison_id").toString();
    if (requireSeries && !managed) return fail("Vergleichsdatei fehlt.");
    if (managed && (id.isEmpty() || report.value("phase")!="Complete" || report.value("ok")!=true ||
        report.value("profile_a")!=a || report.value("profile_b")!=b))
        return fail("Unvollständige oder unpassende Vergleichsserie.");
    QDirIterator children(folder,QDir::Dirs|QDir::NoDotAndDotDot|QDir::NoSymLinks);
    while (children.hasNext()) {
        const auto path=children.next();
        if (runs.size()>=importRuns) return fail("Zu viele Unterordner.");
        if (!managed && QFileInfo::exists(path+"/comparison.json")) {
            const auto batch=loadFolder(path,a,b,true);
            if (batch["ok"]!=true) return batch;
            for (const auto &item:batch["runs"].toArray()) runs.append(item.toObject());
            continue;
        }
        const auto p=QJsonDocument::fromJson(tuned::readFile(path+"/protocol.json")).object();
        if ((managed && p["comparison_id"]!=id) || (!managed && p.contains("comparison_id")))
            return fail("Lauf gehört zu einer anderen oder abgebrochenen Serie.");
        const auto raw=QFileInfo(path+"/samples.jsonl");
        if (p.isEmpty() || !raw.isFile() || raw.isSymLink() || raw.size()>importBytes)
            return fail(children.fileName()+" · Protokoll oder passende Aufnahme fehlt bzw. ist zu groß.");
        const auto capture=replay(path);
        if (!capture.error.isEmpty()) return fail(children.fileName()+" · "+capture.error);
        auto protocol=p;
        protocol["host"]=capture.host;
        const auto assessment=p["runner_workload"]=="game"?QJsonObject{}:benchmark(protocol,capture.rows);
        const auto run=extract(capture.rows,capture.host,p,assessment);
        if (run["ok"]!=true) return fail(children.fileName()+" · "+run["message"].toString());
        if (!(a=="xmg-leistung" && b=="throughput-performance") &&
            run["active"]!=(run["tuned"]==a?"performance":"balanced"))
            return fail("Fedora-Anforderung und tatsächlich aktives Profil weichen ab.");
        if (managed) {
            bool recorded=false;
            for (const QJsonValue &entry:report.value("attempts").toArray())
                if (entry["leg"]==children.fileName() && entry["returned"]==true &&
                    entry["run"]["session"]==run["session"]) recorded=true;
            if (!recorded) return fail("Aufnahme oder bestätigte Rückgabe passt nicht zum Bericht.");
        }
        runs.append(run);
    }
    if (managed && (report["complete_runs"]!=runs.size() || report["attempts"].toArray().size()!=runs.size()))
        return fail("Es fehlen Messläufe der Serie.");
    return statistics(runs,a,b);
}
QJsonObject importFolder(const QString &folder,const QString &a,const QString &b) {
    return loadFolder(folder,a,b,false);
}
}
