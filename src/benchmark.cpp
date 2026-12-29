#include "benchmark.hpp"
#include "thermalcurve.hpp"
#include "reference.hpp"
#include "benchmarklimits.hpp"
#include "stepanalysis.hpp"

#include <QSet>
#include <QMap>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <numeric>
#include <optional>
#include <utility>

namespace ktc {
namespace {
using namespace benchmark_limits;
constexpr int defaultMaxGapMs = 2000;
constexpr int defaultMaxAgeMs = 2000;
constexpr qint64 usPerMs = microsecondsPerSecond / millisecondsPerSecond;
constexpr double minSpreadK = 1e-6;
constexpr double centralProbability = 0.95;
constexpr int quantileIterations = 52;
const QStringList phases{"Baseline","Load","Measure","Cooldown"};
const QStringList timings{"baseline_s","load_s","measure_s","cooldown_s"};
const QStringList metadata{"machine","workload","workload_version","load_point","setup",
                           "power_source","firmware","driver","kernel","fan_mode",
                           "intake_source","throughput_unit"};
const QStringList tolerances{"baseline_span_k","temp_span_k","power_span_w","rpm_span",
                             "intake_span_k","baseline_match_k","power_match_w","rpm_match",
                             "intake_match_k"};
enum class Phase { Baseline, Load, Measure, Cooldown, Complete };

struct Window {
    double low = std::numeric_limits<double>::infinity();
    double high = -std::numeric_limits<double>::infinity();
    double integral = 0;
    qint64 duration = 0;
    int count = 0;
    double earlyIntegral=0,lateIntegral=0;
    qint64 earlyDuration=0,lateDuration=0;
    void addHalves(double value,qint64 from,qint64 to,qint64 middle) {
        const auto early=std::clamp(middle,from,to)-from;
        const auto late=to-from-early;
        earlyDuration+=early;
        lateDuration+=late;
        earlyIntegral+=value*early;
        lateIntegral+=value*late;
    }
    double drift() const {
        return lateIntegral/lateDuration-earlyIntegral/earlyDuration;
    }
    void add(double value, qint64 us) {
        integral += value * static_cast<double>(us);
        duration += us;
        ++count;
        low = std::min(low, value);
        high = std::max(high, value);
    }
    double range() const { return high - low; }
    double mean() const { return integral / static_cast<double>(duration); }
};

struct Channel {
    QString name;
    QString unit;
    QString fan;
    QString source;
    Window baseline;
    Window measure;
    bool invalid = false;
    bool observed = false;
    Channel(QString id, QString symbol, QString label = {})
        : name(std::move(id)), unit(std::move(symbol)), fan(std::move(label)) {}

    std::optional<double> read(const QJsonObject &row, int maxAgeMs) {
        const auto key = fan.isEmpty() ? name : "fans." + fan;
        const auto raw = fan.isEmpty() ? row.value(name) : row.value("fans").toObject().value(fan);
        if (!raw.isUndefined() && !raw.isNull()) observed=true;
        const auto quality = row.value("quality").toObject().value(key).toObject();
        const auto age = quality["age_ms"].toDouble(-1);
        if (raw.isUndefined() || raw.isNull() || quality["state"]!="valid" ||
            age<0 || age>maxAgeMs) return {};
        const auto origin = quality["source"].toString();
        if (!raw.isDouble() || !std::isfinite(raw.toDouble()) || quality["unit"]!=unit ||
            origin.isEmpty() || (!source.isEmpty() && source!=origin)) {
            invalid = true;
            return {};
        }
        source = origin;
        const double value = raw.toDouble();
        const auto maximum = unit=="°C" ? maxTemperatureC : unit=="rpm" ? maxFanRpm :
                             unit=="W" ? maxPowerW : maxWorkUnitsPerSecond;
        const auto minimum = unit=="°C" ? minTemperatureC : 0.;
        if (value<minimum || value>maximum) {
            invalid = true;
            return {};
        }
        return value;
    }
};

// Powercap is a difference of energy counters. Each interval has its own
// monotonic timestamp, independent of later fan queries and row completion.
// Reject overlaps so that a duplicate cannot mask missing coverage elsewhere.
struct PowercapWindow {
    qint64 startUs;
    qint64 baselineEndUs;
    qint64 measureFromUs;
    qint64 measureToUs;
    qint64 maxIntervalUs;
    thermal::Curve &curve;
    qint64 previousEndUs = 0;

    bool add(Channel &channel, double watts, const QJsonObject &quality, qint64 rowEndUs) {
        const auto endUs=quality["mono_us"].toInteger(-1);
        const auto intervalUs=quality["interval_us"].toInteger(-1);
        if (intervalUs<=0 || intervalUs>maxIntervalUs || endUs<intervalUs || endUs>rowEndUs ||
            quality["age_ms"].toInteger(-1)!=(rowEndUs-endUs)/usPerMs ||
            endUs-intervalUs<previousEndUs)
            return false;
        previousEndUs=endUs;

        // Clip in offsets, avoiding start + duration near the qint64 limit.
        const auto from=endUs-intervalUs-startUs;
        const auto to=endUs-startUs;
        curve.add(thermal::Signal::CpuW,watts,from,to);
        const auto baselineFrom=std::max<qint64>(0,from);
        const auto baselineTo=std::min(baselineEndUs,to);
        if (baselineFrom<baselineTo) channel.baseline.add(watts,baselineTo-baselineFrom);
        const auto left=std::max(measureFromUs,from);
        const auto right=std::min(measureToUs,to);
        if (left<right) {
            channel.measure.add(watts,right-left);
            channel.measure.addHalves(watts,left,right,std::midpoint(measureFromUs,measureToUs));
        }
        return true;
    }
};

bool positive(const QJsonValue &value) {
    return value.isDouble() && std::isfinite(value.toDouble()) && value.toDouble()>0;
}

bool validCombinedUnits(const QJsonObject &p) {
    return p["throughput_unit"]=="GFLOP/s" && p["cpu_throughput_unit"]=="MiB/s" &&
           !p.contains("measured_throughput") && !p.contains("measured_cpu_throughput");
}

QJsonObject comparableProtocol(QJsonObject protocol) {
    // Per-run readings and independence blocks are never comparison settings.
    for (const auto *key : {"block_id","intake_c","measured_throughput","label","pair_id","reference_note"})
        protocol.remove(key);
    return protocol;
}

struct Group {
    double average = 0;
    double sumSquares = 0;
    int n = 0;
    void add(double x) {
        const auto change = x-average;
        average += change / ++n;
        sumSquares += change * (x-average);
    }
};

// t = sqrt(df)*tan(theta). The density in theta is proportional to
// cos(theta)^(df-1). Integrate by reduction for whole degrees of freedom.
double cosineIntegral(int power, double theta) {
    const auto sine = std::sin(theta);
    const auto cosine = std::cos(theta);
    const bool odd = power%2;
    double integral = odd ? sine : theta;
    double term = sine * (odd ? cosine*cosine : cosine);
    for (int i=odd ? 3 : 2; i<=power; i+=2) {
        integral = (term + (i-1)*integral)/i;
        term *= cosine*cosine;
    }
    return integral;
}
double criticalT(int df) {
    double a = 0, b = std::numbers::pi/2;
    const double target = centralProbability*cosineIntegral(df-1,b);
    for (int i=0; i<quantileIterations; ++i) {
        const auto mid = std::midpoint(a,b);
        if (cosineIntegral(df-1,mid)<target) a=mid;
        else b=mid;
    }
    return std::sqrt(df)*std::tan(std::midpoint(a,b));
}
} // namespace

QJsonObject benchmark(const QJsonObject &protocol, const Samples &samples) {
    // Original capture metadata takes precedence over entries in a replay recipe.
    auto p = protocol;
    const auto host = p["host"].toObject();
    auto useHost = [&](const QString &key,const QStringList &fields) {
        QStringList entries;
        for (const auto &field : fields) {
            const auto value=host[field].toString().trimmed();
            if (value.isEmpty()) return;
            entries<<value;
        }
        p[key]=entries.join(" / ");
    };
    useHost("firmware",{"bios","ec"});
    useHost("driver",{"nvidia","fan_driver"});
    useHost("kernel",{"kernel"});
    QJsonArray history;
    auto enter = [&history](const QString &name, qint64 us) {
        history.append(QJsonObject{{"phase",name},{"offset_us",us}});
    };
    enter("Prepare",0);
    qint64 elapsed = 0;
    QJsonObject result{{"benchmark_schema",benchmarkSchema},{"protocol",p},{"read_only",true},
                       {"mode",p["mode"]},{"comparable",false},{"ok",false}};
    auto abort = [&](const QString &message) {
        enter("Aborted",elapsed);
        result["phase"]="Aborted";
        result["message"]=message;
        result["phases"]=history;
        return result;
    };
    if (samples.empty() || samples.size()>maxSamples)
        return abort("Keine Daten oder zu viele Messpunkte.");
    if (p["mode"]!="system" && p["mode"]!="cooling")
        return abort("Als Modus system oder cooling angeben.");
    const bool cooling = p["mode"]=="cooling";
    const bool stepped=p.value("runner_workload")=="steps";
    if (stepped) result["steps"]=steps::analyze(samples,p.value("worker_cpu").toInt(-1));
    const bool combined = stepped || p.value("runner_workload")=="combined";
    if (combined && !validCombinedUnits(p))
        return abort("Kombinierte Last erfordert gemessene GFLOP/s und MiB/s ohne Ersatzwerte.");
    if (std::any_of(samples.begin(),samples.end(),[](const QJsonObject &row) {
        return row["aborted"].toBool() || row["workload_failed"].toBool();
    })) {
        const auto &last=samples.back();
        const auto first=samples.front()["mono_us"].toInteger();
        if (first>=0 && last["mono_us"].toInteger()>first) elapsed=last["mono_us"].toInteger()-first;
        return abort("Abbruch oder Workload-Fehler in der Aufnahme.");
    }
    const auto fanMode = samples.front()["fan_mode"].toString();
    if (p.contains("fan_mode") && !fanMode.isEmpty() && p["fan_mode"]!=fanMode)
        return abort("Lüftermodus und Protokoll widersprechen sich.");
    if (!fanMode.isEmpty()) p["fan_mode"]=fanMode;
    result["protocol"]=p;
    std::array<qint64,static_cast<size_t>(Phase::Complete)> end{};
    qint64 total = 0;
    for (size_t i=0; i<end.size(); ++i) {
        const int seconds = p[timings.at(i)].toInt(-1);
        if (seconds<1 || seconds>maxSeconds)
            return abort("Die Phasen brauchen positive ganze Sekunden.");
        total += qint64(seconds)*microsecondsPerSecond;
        end[i] = total;
    }
    if (total>qint64(maxSeconds)*microsecondsPerSecond)
        return abort("Das Protokoll ist länger als eine Stunde.");
    const auto gapMs = p.value("max_gap_ms").isUndefined() ? defaultMaxGapMs : p["max_gap_ms"].toInt();
    const auto ageMs = p.value("max_age_ms").isUndefined() ? defaultMaxAgeMs : p["max_age_ms"].toInt();
    if (gapMs<=0 || gapMs>maxIntervalMs || ageMs<=0 || ageMs>maxIntervalMs)
        return abort("Ungültige Zeitgrenzen für Messlücken oder Alter.");
    for (const auto &key : tolerances)
        if (p.contains(key) && !positive(p[key])) return abort("Ungültige Toleranz für "+key);
    for (const auto *key : {"max_half_drift_k","technical_tolerance_k"})
        if (p.contains(key) && (!positive(p[key]) || p[key].toDouble()>maxTemperatureC))
            return abort("Ungültige Vorgabe für "+QString(key));
    for (const auto *key : {"abort_cpu_c","abort_gpu_c"})
        if (p.contains(key) && (!positive(p[key]) || p[key].toDouble()>maxTemperatureC))
            return abort("Ungültige Abbruchtemperatur.");
    if (p.contains("intake_c") && (!p["intake_c"].isDouble() ||
        p["intake_c"].toDouble()<minTemperatureC || p["intake_c"].toDouble()>maxTemperatureC))
        return abort("Ungültige Ansauglufttemperatur.");
    if (p.contains("measured_throughput") && (!positive(p["measured_throughput"]) ||
        p["measured_throughput"].toDouble()>maxWorkUnitsPerSecond))
        return abort("Ungültiger Workload-Durchsatz.");
    const auto &first = samples.front();
    const auto start = first["mono_us"].toInteger(-1);
    const auto session = first["session_id"].toString();
    const auto boot = first["boot_id"].toString();
    const auto segment = first["segment"].toInteger(-1);
    const auto profile = first["profile"].toString();
    if (start<0 || session.isEmpty() || boot.isEmpty() || segment<0)
        return abort("Zeitbasis oder Sitzungskennung fehlt.");
    result["boot_id"]=boot;
    result["session_id"]=session;
    result["segment"]=segment;
    result["profile"]=profile;
    result["start_mono_us"]=start;
    std::vector<Channel> channels{
        {"cpu_c","°C"},{"gpu_c","°C"},{"cpu_w","W"},{"gpu_w","W"},
        {"fan1_rpm","rpm","ktc_xmg fan1"},{"fan2_rpm","rpm","ktc_xmg fan2"},
        {"ambient_c","°C"},{"throughput",p["throughput_unit"].toString()}};
    if (combined) channels.emplace_back("cpu_throughput",p["cpu_throughput_unit"].toString());
    std::vector<std::optional<double>> previous(channels.size());
    QStringList issues;
    if (fanMode!="mainboard" && fanMode!="program")
        issues<<"Die Lüfterzuständigkeit wurde nicht bestätigt.";
    if (profile.isEmpty()) issues<<"Das Leistungsprofil fehlt.";
    for (const auto &key : metadata)
        if (p[key].toString().trimmed().isEmpty()) issues<<"Angabe fehlt für "+key;
    if (p["block_id"].toString().trimmed().isEmpty())
        issues<<"Die Kennung des unabhängigen Messblocks fehlt.";
    for (const auto &key : tolerances)
        if (!p.contains(key)) issues<<"Toleranz fehlt für "+key;

    bool unverified = false;
    const auto measureFrom=end[static_cast<size_t>(Phase::Load)];
    const auto measureTo=end[static_cast<size_t>(Phase::Measure)];
    const auto measureMiddle=std::midpoint(measureFrom,measureTo);
    thermal::Curve curve(end.front(),measureFrom,measureTo,total);
    PowercapWindow energy{start,end.front(),measureFrom,measureTo,gapMs*usPerMs,curve};
    const bool intervalThroughput=combined || std::any_of(samples.begin(),samples.end(),[](const auto &row) {
        return row["quality"].toObject()["throughput"].toObject().contains("interval_us");
    });
    size_t phase = 0;
    qint64 lastSeq = 0, lastOffset = 0;
    enter(phases.front(),0);
    for (const auto &row : samples) {
        const auto stamp = row["mono_us"].toInteger(-1);
        const auto seq = row["seq"].toInteger(-1);
        if (row["session_id"]!=session || row["boot_id"]!=boot ||
            row["segment"].toInteger(-1)!=segment || stamp<start || seq<1)
            return abort("Zeitbasis, Sitzung oder Bootabschnitt ungültig.");
        elapsed = stamp-start;
        if (lastSeq && (seq<=lastSeq || seq-lastSeq!=1 || elapsed<=lastOffset ||
                        elapsed-lastOffset>gapMs*usPerMs))
            return abort("Messlücke, Sequenzfehler oder Zeitrücksprung.");
        if (row["profile"].toString()!=profile) return abort("Profilwechsel während des Laufs.");
        if (row["fan_mode"].toString()!=fanMode)
            return abort("Wechsel der Lüfterzuständigkeit während des Laufs.");
        curve.observe(row);
        const auto quality = row["quality"].toObject();
        if (quality["fan_mode"].toObject()["state"]!="valid" ||
            quality["profile"].toObject()["state"]!="valid" ||
            row["fan_errno"].toInt(-1)!=0) unverified = true;
        // Counter differences describe the preceding interval. Instantaneous
        // sensor samples are held only until the next observation.
        const auto cpuPower=quality["cpu_w"].toObject();
        const auto isInterval=[&](const Channel &channel) {
            return (channel.name=="throughput" && intervalThroughput) || channel.name=="cpu_throughput" ||
                   (channel.name=="cpu_w" && cpuPower["source"]=="powercap");
        };
        for (size_t i=0;i<channels.size();++i) {
            auto &channel=channels[i];
            if (!isInterval(channel)) continue;
            const auto value=channel.read(row,ageMs);
            if (channel.invalid) return abort("Ungültige Intervallwerte für "+channel.name);
            if (channel.name=="cpu_w") {
                // A missing interval is a real gap. Never hold the last watts.
                previous[i].reset();
                if (value && !energy.add(channel,*value,cpuPower,stamp))
                    return abort("Ungültiges oder überlappendes Energieintervall für cpu_w.");
                continue;
            }
            previous[i]=value;
            if (!previous[i]) continue;
            const auto length=quality[channel.name].toObject()["interval_us"].toInteger(-1);
            if (!lastSeq || length<=0 || length>gapMs*usPerMs)
                return abort("Durchsatzintervall ungültig für "+channel.name);
            if (combined) {
                const auto expected=channel.name=="throughput" ? "CUDA FP32 FMA" : "SHA-256";
                // Both counters are sampled together on CLOCK_BOOTTIME. The
                // sensor timestamp on MONOTONIC may differ by acquisition time.
                if (channel.source!=expected ||
                    length!=quality["throughput"].toObject()["interval_us"].toInteger(-1))
                    return abort("Quellen oder Intervalle der kombinierten Last stimmen nicht überein.");
            }
        }
        // Never count a late/absent sensor as zero or bridge a recording gap.
        while (lastOffset<elapsed && phase<end.size()) {
            const auto limit = std::min(end[phase],elapsed);
            const auto step = static_cast<Phase>(phase);
            if (step!=Phase::Baseline) {
                // The curve uses the same hold intervals and phase boundaries
                // as the benchmark. Powercap is integrated above, never held.
                for (size_t i=0; i<thermal::signalCount; ++i)
                    if (previous[i]) curve.add(static_cast<thermal::Signal>(i),*previous[i],lastOffset,limit);
            }
            if (step==Phase::Baseline || step==Phase::Measure) {
                for (size_t i=0; i<channels.size(); ++i) {
                    if (combined && step==Phase::Measure &&
                        (channels[i].name=="throughput" || channels[i].name=="cpu_throughput") &&
                        (!previous[i] || *previous[i]<=0))
                        return abort("Gültiger Durchsatz fehlt im Messfenster für "+channels[i].name);
                    if (!previous[i]) continue;
                    auto &window = step==Phase::Baseline ? channels[i].baseline : channels[i].measure;
                    window.add(*previous[i],limit-lastOffset);
                    if (step==Phase::Measure)
                        window.addHalves(*previous[i],lastOffset,limit,measureMiddle);
                }
            }
            lastOffset = limit;
            if (limit==end[phase] && ++phase<end.size()) enter(phases.at(phase),limit);
        }
        if (phase==end.size()) break;
        for (size_t i=0; i<channels.size(); ++i) {
            auto &channel = channels[i];
            if (isInterval(channel)) continue;
            auto reading = channel.read(row,ageMs);
            if (channel.invalid) return abort("Einheit, Quelle oder Messwert ungültig für "+channel.name);
            if (channel.name=="cpu_c" && !reading)
                return abort("CPU-Temperatur fehlt oder ist nicht aktuell.");
            if (channel.name=="cpu_c" || channel.name=="gpu_c") {
                const auto limit = p["abort_"+channel.name];
                if (limit.isDouble() && (!reading || *reading>=limit.toDouble()))
                    return abort("Abbruchgrenze erreicht oder Sensor fehlt für "+channel.name);
            }
            previous[i] = reading;
        }
        lastSeq = seq;
    }
    if (phase!=end.size()) return abort("Die Aufnahme endet vor dem Abschluss der Abkühlphase.");

    if (unverified) issues<<"Profil oder Lüfterstatus nicht durchgehend bestätigt.";
    QJsonObject metrics, sources, spans, drifts;
    const auto baselineUs = end.front();
    const auto measureUs = measureTo-measureFrom;
    for (const auto &channel : channels) {
        const auto key = channel.name;
        const auto &window = channel.measure;
        const auto &base = channel.baseline;
        const bool temperature = key=="cpu_c" || key=="gpu_c";
        if (temperature) {
            if (base.duration==baselineUs && base.count>=2) {
                metrics["baseline_"+key]=base.mean();
                if (p.contains("baseline_span_k") && base.range()>p["baseline_span_k"].toDouble())
                    issues<<"Ausgangstemperatur schwankt bei "+key;
            } else issues<<"Ausgangszustand unvollständig für "+key;
        }
        const auto manual = key=="ambient_c" ? p["intake_c"] :
                            key=="throughput" && !combined ? p["measured_throughput"] : QJsonValue();
        if (window.count==0 && manual.isDouble() && !channel.observed) {
            metrics[key]=manual;
            sources[key]="protocol";
            continue;
        }
        if (window.duration!=measureUs || window.count<2) {
            metrics[key]=QJsonValue::Null;
            issues<<"Unvollständiges Messfenster für "+key;
            continue;
        }
        metrics[key]=window.mean();
        sources[key]=channel.source;
        spans[key]=window.range();
        if (temperature && window.earlyDuration && window.lateDuration) {
            drifts[key]=window.drift();
            if (p.contains("max_half_drift_k") && std::abs(window.drift())>p["max_half_drift_k"].toDouble())
                issues<<"Temperaturtrend außerhalb der Vorgabe für "+key;
        }
        if (key=="throughput" || key=="cpu_throughput") {
            if (window.mean()<=0) issues<<"Kein messbarer Durchsatz.";
            continue;
        }
        if ((channel.unit=="W" || channel.unit=="rpm") && window.low<=0)
            issues<<"Kein aktiver Betrieb für "+key;
        const auto tolerance = temperature ? "temp_span_k" : key=="ambient_c" ? "intake_span_k" :
                               channel.unit=="W" ? "power_span_w" : "rpm_span";
        if (p.contains(tolerance) && window.range()>p[tolerance].toDouble())
            issues<<"Kein stabiles Messfenster für "+key;
    }
    for (const auto &key : {QString("cpu"),QString("gpu")}) {
        const auto t = metrics.value(key+"_c"), ambient = metrics.value("ambient_c");
        metrics["delta_"+key+"_k"] = t.isDouble() && ambient.isDouble() ?
            QJsonValue(t.toDouble()-ambient.toDouble()) : QJsonValue(QJsonValue::Null);
    }
    // This is a device-specific operating point, never a material property.
    // The two heat sources are kept separate, and both must pass stability checks.
    result["thermal_curve"]=curve.result();
    result["half_drift_k"]=drifts;
    const bool plateau=cooling && issues.empty() && drifts.size()==2 && p.contains("max_half_drift_k") &&
        !p.value("stationary_basis").toString().trimmed().isEmpty();
    result["stationary_protocol_met"]=plateau;
    if (plateau) {
        for (const auto &id:QStringList{"cpu","gpu"}) {
            const auto delta=metrics.value("delta_"+id+"_k").toDouble();
            const auto watts=metrics.value(id+"_w").toDouble();
            if (delta>0 && watts>0) metrics["apparent_"+id+"_k_per_w"]=delta/watts;
        }
    }
    enter("Complete",total);
    result["ok"]=true;
    result["phase"]="Complete";
    result["phases"]=history;
    result["metrics"]=metrics;
    result["spans"]=spans;
    result["sources"]=sources;
    if (stepped) issues<<"Wechselnde Laststufen sind keine stationäre Kühlreferenz.";
    result["issues"]=QJsonArray::fromStringList(issues);
    result["comparable"]=issues.empty();
    if (cooling && !issues.empty()) result["mode"]="system";
    result["message"]=issues.empty() ? "Lauf vollständig. Vergleichsbedingungen prüfen." :
                                      "Systemtest vollständig. Vergleichbarkeit eingeschränkt.";
    return result;
}

static QJsonObject compareStatistics(const QJsonObject &request) {
    const auto baseline = request["reference"].toArray(), current = request["current"].toArray();
    QJsonObject output{{"ok",false},{"reference_n",baseline.size()},{"current_n",current.size()},
                       {"metric","delta_cpu_k"},{"unit","K"}};
    auto reject = [&](const QString &message) {
        output["message"]=message;
        return output;
    };
    if (baseline.size()<minReferenceRuns || current.isEmpty() ||
        baseline.size()>maxGroupSize || current.size()>maxGroupSize)
        return reject("Zwei bis 256 Referenzläufe und ein bis 256 neue Läufe erforderlich.");
    if (request.contains("paired") && !request["paired"].isBool())
        return reject("Paarung muss ausdrücklich angegeben werden.");
    const bool paired=request["paired"].toBool();
    if (paired && baseline.size()!=current.size()) return reject("Unvollständige Laufpaare.");
    QMap<QString,QString> partnerBlocks;
    QMap<QString,double> partners;
    Group pairedChanges;
    const auto reference = baseline.first().toObject();
    const auto schema=reference["benchmark_schema"].toInt();
    if (!supportedBenchmarkSchema(schema)) return reject("Unbekannte Benchmarkversion.");
    const auto protocol = comparableProtocol(reference["protocol"].toObject());
    const auto mode = protocol["mode"].toString();
    if (mode!="system" && mode!="cooling") return reject("Unbekannter Messmodus.");
    for (const auto &key : metadata)
        if (protocol[key].toString().trimmed().isEmpty()) return reject("Fehlende Angabe für "+key);
    for (const auto &key : tolerances)
        if (!positive(protocol[key])) return reject("Fehlende Toleranz für "+key);
    const auto profile = reference["profile"].toString();
    const auto sources = reference["sources"].toObject();
    if (profile.isEmpty() || sources.isEmpty()) return reject("Profil oder Messquellen fehlen.");
    QSet<QString> sessions, blocks;
    Group a,b;
    QMap<QString,Group> before,after;
    QStringList secondary{"cpu_c","gpu_c","cpu_w","gpu_w","fan1_rpm","fan2_rpm","throughput"};
    const bool combined=protocol["runner_workload"]=="combined";
    if (combined) {
        if (sources["throughput"]!="CUDA FP32 FMA" || sources["cpu_throughput"]!="SHA-256")
            return reject("Messquellen für kombinierte Last fehlen oder sind ungültig.");
        secondary.append("cpu_throughput");
    }
    QMap<QString,Window> conditions;
    const QMap<QString,QString> matches{
        {"baseline_cpu_c","baseline_match_k"},{"baseline_gpu_c","baseline_match_k"},
        {"ambient_c","intake_match_k"},{"cpu_w","power_match_w"},{"gpu_w","power_match_w"},
        {"fan1_rpm","rpm_match"},{"fan2_rpm","rpm_match"}};
    for (const auto *set : {&baseline,&current}) {
        auto &group = set==&baseline ? a : b;
        for (const auto value : *set) {
            const auto run = value.toObject();
            const auto p = run["protocol"].toObject();
            if (combined && !validCombinedUnits(p))
                return reject("Ungültige Durchsatzangaben für kombinierte Last.");
            const auto session = run["session_id"].toString();
            const auto block = p["block_id"].toString();
            if (run["benchmark_schema"]!=schema)
                return reject("Unterschiedliche Benchmarkversionen. Alle Aufnahmen mit derselben Version neu auswerten.");
            if (run["ok"]!=true ||
                run["comparable"]!=true || run["phase"]!="Complete" ||
                !run["issues"].isArray() || !run["issues"].toArray().isEmpty())
                return reject("Ein Lauf ist unvollständig oder nicht vergleichbar.");
            const auto pair=p["pair_id"].toString().trimmed();
            const auto blockKey=block.trimmed();
            if (session.trimmed().isEmpty() || sessions.contains(session.trimmed()) || blockKey.isEmpty())
                return reject("Sitzungen oder Messblöcke fehlen oder werden mehrfach gezählt.");
            sessions.insert(session.trimmed());
            if (paired && (pair.isEmpty() || p["pair_plan"].toString().trimmed().isEmpty()))
                return reject("Vorab festgelegter Paarplan und Paarkennung erforderlich.");
            if (!paired && (!pair.isEmpty() || p.contains("pair_plan")))
                return reject("Geplante Paare dürfen nicht als unabhängige Läufe zählen.");
            if (paired && set==&current) {
                if (!partnerBlocks.contains(pair) || partnerBlocks.take(pair)!=blockKey)
                    return reject("Paar fehlt oder besitzt einen anderen Messblock.");
            } else {
                if (blocks.contains(blockKey)) return reject("Ein Messblock würde mehrfach gezählt.");
                blocks.insert(blockKey);
                if (paired) {
                    if (partnerBlocks.contains(pair)) return reject("Doppelte Paarkennung.");
                    partnerBlocks.insert(pair,blockKey);
                }
            }
            if (profile!=run["profile"].toString() || mode!=run["mode"].toString() ||
                comparableProtocol(p)!=protocol || run["sources"]!=sources)
                return reject("Protokolle, Quellen, Profile oder Modi weichen voneinander ab.");
            const auto fields = run["metrics"].toObject();
            for (auto i=matches.cbegin(); i!=matches.cend(); ++i) {
                const auto number = fields.value(i.key());
                if (!number.isDouble() || !std::isfinite(number.toDouble()))
                    return reject("Messwert fehlt für "+i.key());
                auto &range = conditions[i.key()];
                range.add(number.toDouble(),1);
                const bool alwaysMatch = i.value()=="baseline_match_k" || i.value()=="intake_match_k";
                if ((mode=="cooling" || alwaysMatch) && range.range()>protocol[i.value()].toDouble())
                    return reject("Betriebsbedingungen weichen ab bei "+i.key());
            }
            const auto temperature = fields["cpu_c"], delta = fields["delta_cpu_k"];
            if (!temperature.isDouble() || !delta.isDouble() || !positive(fields["throughput"]) ||
                (combined && !positive(fields["cpu_throughput"])) ||
                temperature.toDouble()<minTemperatureC || temperature.toDouble()>maxTemperatureC ||
                fields["ambient_c"].toDouble()<minTemperatureC ||
                fields["ambient_c"].toDouble()>maxTemperatureC ||
                !qFuzzyCompare(temperature.toDouble()-fields["ambient_c"].toDouble(),delta.toDouble()))
                return reject("Kennwert oder Durchsatz fehlt oder ist widersprüchlich.");
            auto &auxiliary = set==&baseline ? before : after;
            for (const auto &key:secondary) {
                const auto field=fields[key];
                if (!field.isDouble() || std::abs(field.toDouble())>maxWorkUnitsPerSecond)
                    return reject("Fehlender oder ungültiger Kennwert für "+key);
                auxiliary[key].add(field.toDouble());
            }
            group.add(delta.toDouble());
            if (paired) {
                if (set==&baseline) partners.insert(pair,delta.toDouble());
                else pairedChanges.add(delta.toDouble()-partners.take(pair));
            }
        }
    }
    QJsonObject differences;
    for (const auto &key:secondary) differences[key]=after[key].average-before[key].average;
    output["secondary_changes"]=differences;
    output["throughput_unit"]=protocol["throughput_unit"];
    if (combined) output["cpu_throughput_unit"]=protocol["cpu_throughput_unit"];
    output["mode"]=mode;
    output["mean_reference_k"]=a.average;
    output["mean_current_k"]=b.average;
    const auto change = b.average-a.average;
    output["difference_k"]=change;
    output["confidence_level"]=centralProbability;
    output["cohen_d"]=QJsonValue::Null;
    output["hedges_g"]=QJsonValue::Null;
    output["ok"]=true;
    const bool single = b.n==1;
    const int df = paired || single ? a.n-1 : a.n+b.n-2;
    const double spread = std::sqrt((paired ? pairedChanges.sumSquares : a.sumSquares+b.sumSquares)/df);
    output["paired"]=paired;
    output["verdict"]="insufficient_data";
    output["df"]=df;
    output["method"]=paired ? "student_t_planned_pairs" : single ? "student_t_prediction_single" : "student_t_independent_pooled";
    if (spread<minSpreadK) {
        output["message"]="Streuung zu klein für ein belastbares Intervall oder eine Effektgröße.";
        return output;
    }
    const auto radius = criticalT(df)*spread*std::sqrt(1.0/a.n+(paired?0.:1.0/b.n));
    if (single) {
        output["prediction_95_k"]=QJsonArray{a.average-radius,a.average+radius};
        output["message"]="Einzellauf mit 95-Prozent-Vorhersagebereich der Referenz.";
    } else {
        output["difference_ci_95_k"]=QJsonArray{change-radius,change+radius};
        const auto tolerance=protocol["technical_tolerance_k"].toDouble();
        if (tolerance>0 && tolerance<=maxTemperatureC) {
            output["technical_tolerance_k"]=tolerance;
            if (change-radius>tolerance) output["verdict"]="higher";
            else if (change+radius< -tolerance) output["verdict"]="lower";
            else if (std::abs(change)+radius<=tolerance) output["verdict"]="within_tolerance";
        }
        if (paired) {
            output["cohen_dz"]=pairedChanges.average/spread;
            output["message"]="Geplante Paare mit 95-Prozent-Intervall der mittleren Differenz.";
            return output;
        }
        output["cohen_d"]=change/spread;
        // Exact small-sample correction J(df) for independent normal samples.
        const auto half = df/2.0;
        const double correction = std::exp(std::lgamma(half)-std::lgamma(half-0.5)-0.5*std::log(half));
        output["hedges_g"]=correction*change/spread;
        output["message"]="Unabhängige Laufmittelwerte mit 95-Prozent-Intervall der Differenz.";
    }
    return output;
}
QJsonObject compareRuns(const QJsonObject &request) {
    auto result=compareStatistics(request);
    if (result["ok"]!=true) return result;
    QJsonObject degraded;
    if (request.contains("degraded")) {
        if (request["paired"]==true || !request["degraded"].isArray() || request["degraded"].toArray().size()<benchmark_limits::minReferenceRuns)
            return {{"ok",false},{"message","Die zweite Referenz braucht mindestens zwei unabhängige Läufe ohne Paarung."}};
        degraded=compareStatistics({{"reference",request["reference"]},{"current",request["degraded"]}});
        if (degraded["ok"]!=true) return degraded;
    }
    result["cooling_check"]=thermal::assess(request,result,degraded);
    return result;
}
} // namespace ktc
