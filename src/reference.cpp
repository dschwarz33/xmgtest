#include "reference.hpp"
#include "benchmarklimits.hpp"
#include "benchmark.hpp"
#include "records.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QMap>
#include <algorithm>
#include <QSet>
#include <QTemporaryFile>
#include <cerrno>
#include <cmath>
#include <unistd.h>

namespace ktc {
namespace {
constexpr qint64 maxFileBytes=4LL*1024*1024;
using namespace benchmark_limits;
constexpr int referenceSchema=1;
constexpr int requiredArguments=2;

QJsonObject fail(const QString &message) {
    return {{"ok",false},{"message",message}};
}

QByteArray compact(const QJsonObject &object) {
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

QString versionId(const QJsonObject &body) {
    return QString::fromLatin1(QCryptographicHash::hash(compact(body),QCryptographicHash::Sha256).toHex());
}

QJsonObject readObject(const QString &path,qint64 &remaining) {
    QFile file(path);
    if (path.contains(QChar::Null) || !QFileInfo(path).isFile() ||
        !file.open(QIODevice::ReadOnly) || file.size()>remaining) return {};
    const auto data=file.read(remaining+1);
    if (data.isEmpty() || data.size()>remaining || file.error()!=QFileDevice::NoError || !file.atEnd()) return {};
    remaining-=data.size();
    return QJsonDocument::fromJson(data).object();
}

bool completePhases(const QJsonObject &run,const QJsonObject &protocol) {
    const auto history=run["phases"].toArray();
    const QStringList names{"Prepare","Baseline","Load","Measure","Cooldown","Complete"};
    if (history.size()!=names.size()) return false;
    qint64 expected=0;
    for (qsizetype i=0;i<names.size();++i) {
        const auto phase=history.at(i).toObject();
        if (phase["phase"]!=names[i] || phase["offset_us"].toInteger(-1)!=expected) return false;
        if (i==0 || i+1==names.size()) continue;
        const auto seconds=protocol[names[i].toLower()+"_s"].toInt();
        if (seconds<1 || seconds>maxSeconds) return false;
        expected+=qint64(seconds)*microsecondsPerSecond;
    }
    return expected<=qint64(maxSeconds)*microsecondsPerSecond;
}

QJsonObject sharedProtocol(QJsonObject protocol) {
    for (const auto *name:{"block_id","intake_c","measured_throughput","label","pair_id","reference_note"})
        protocol.remove(name);
    return protocol;
}

// A version is a snapshot, not a health label. Do not synthesize a comparison
// group just to validate two baseline runs or to manufacture pair partners.
QString validate(const QJsonArray &runs, bool combinedGroups=false) {
    if (runs.size()<minReferenceRuns || (!combinedGroups && runs.size()>maxGroupSize))
        return "Zwei bis 256 vollständige Läufe auswählen.";
    const auto first=runs.first().toObject();
    const auto schema=first["benchmark_schema"].toInt();
    if (!supportedBenchmarkSchema(schema)) return "Unbekannte Benchmarkversion.";
    const auto protocol=sharedProtocol(first["protocol"].toObject());
    const auto sources=first["sources"].toObject();
    const auto mode=protocol["mode"].toString();
    const bool paired=protocol.contains("pair_plan");
    const bool combined=protocol["runner_workload"]=="combined";
    QStringList positiveMetrics{"cpu_w","gpu_w","fan1_rpm","fan2_rpm","throughput"};
    if (combined) {
        if (protocol["throughput_unit"]!="GFLOP/s" || protocol["cpu_throughput_unit"]!="MiB/s" ||
            sources["throughput"]!="CUDA FP32 FMA" || sources["cpu_throughput"]!="SHA-256")
            return "Messquellen und Einheiten der kombinierten Last stimmen nicht.";
        positiveMetrics.append("cpu_throughput");
    }
    if ((mode!="system" && mode!="cooling") || first["profile"].toString().trimmed().isEmpty() ||
        (protocol["fan_mode"]!="mainboard" && protocol["fan_mode"]!="program") ||
        (paired && protocol["pair_plan"].toString().trimmed().isEmpty()))
        return "Messmodus, Profil, Lüfterzuständigkeit oder Paarplan ungültig.";
    for (const auto *name:{"machine","workload","workload_version","load_point","setup","power_source",
                           "firmware","driver","kernel","intake_source","throughput_unit"})
        if (protocol[name].toString().trimmed().isEmpty())
            return "Protokollangabe fehlt für "+QString(name);
    for (const auto *name:{"baseline_span_k","temp_span_k","power_span_w","rpm_span","intake_span_k",
                           "baseline_match_k","power_match_w","rpm_match","intake_match_k"})
        if (!(protocol[name].toDouble()>0)) return "Toleranz fehlt für "+QString(name);
    for (const auto *name:{"cpu_c","gpu_c","ambient_c","cpu_w","gpu_w","fan1_rpm","fan2_rpm","throughput"}) {
        const auto source=sources[name].toString().trimmed();
        if (source.isEmpty() || source=="simulation") return "Messquelle fehlt oder ist simuliert.";
    }
    const QMap<QString,QString> conditions{
        {"baseline_cpu_c","baseline_match_k"},{"baseline_gpu_c","baseline_match_k"},
        {"ambient_c","intake_match_k"},{"cpu_w","power_match_w"},{"gpu_w","power_match_w"},
        {"fan1_rpm","rpm_match"},{"fan2_rpm","rpm_match"}};
    QSet<QString> sessions,blocks,pairs;
    QMap<QString,double> lows,highs;
    for (const auto entry:runs) {
        const auto run=entry.toObject();
        const auto p=run["protocol"].toObject();
        if (run["benchmark_schema"]!=schema)
            return "Unterschiedliche Benchmarkversionen. Alle Aufnahmen mit derselben Version neu auswerten.";
        if (run["ok"]!=true || run["phase"]!="Complete" ||
            run["comparable"]!=true || run["issues"]!=QJsonArray{} || !completePhases(run,p))
            return "Ein Lauf ist unvollständig oder nicht vergleichbar.";
        if (run["simulation"].toBool() || p["simulation"].toBool() || p["runner_workload"]=="simulate" ||
            p["host"].toObject()["simulation"].toBool() || p["workload"]=="Simulation")
            return "Simulationen eignen sich nicht als Referenz für das Gerät.";
        if (combined && (p.contains("measured_throughput") || p.contains("measured_cpu_throughput")))
            return "Kombinierte Last erlaubt keine Ersatzwerte für den Durchsatz.";
        if (sharedProtocol(p)!=protocol || run["profile"]!=first["profile"] ||
            run["sources"]!=sources || run["mode"]!=mode)
            return "Protokoll, Profil, Messquellen oder Modus weichen voneinander ab.";
        const auto session=run["session_id"].toString().trimmed();
        const auto block=p["block_id"].toString().trimmed();
        const auto pair=p["pair_id"].toString().trimmed();
        if (session.isEmpty() || sessions.contains(session) || block.isEmpty() || blocks.contains(block))
            return "Sitzung oder Messblock fehlt oder wird mehrfach gezählt.";
        if (paired==pair.isEmpty() || (paired && pairs.contains(pair)))
            return "Die Paarkennungen passen nicht zum Paarplan.";
        sessions.insert(session);
        blocks.insert(block);
        pairs.insert(pair);
        const auto metrics=run["metrics"].toObject();
        for (const auto *key:{"cpu_c","gpu_c","ambient_c","baseline_cpu_c","baseline_gpu_c"}) {
            const auto value=metrics[key];
            if (!value.isDouble() || value.toDouble()<minTemperatureC || value.toDouble()>maxTemperatureC)
                return "Temperatur fehlt oder ist ungültig für "+QString(key);
        }
        for (const auto &id:QStringList{"cpu","gpu"}) {
            const auto delta=metrics["delta_"+id+"_k"];
            if (!delta.isDouble() || !qFuzzyCompare(delta.toDouble(),
                    metrics[id+"_c"].toDouble()-metrics["ambient_c"].toDouble()))
                return "Temperaturdifferenz widerspricht den Messwerten.";
        }
        for (const auto &key:positiveMetrics) {
            const auto value=metrics[key].toDouble();
            const double limit=key.endsWith("_w")?maxPowerW:key.endsWith("_rpm")?maxFanRpm:maxWorkUnitsPerSecond;
            if (!(value>0 && value<=limit)) return "Kennwert fehlt oder ist ungültig für "+key;
        }
        for (auto it=conditions.cbegin();it!=conditions.cend();++it) {
            if (mode!="cooling" && (it.value()=="power_match_w" || it.value()=="rpm_match")) continue;
            const auto &key=it.key();
            const double value=metrics[key].toDouble();
            lows[key]=std::min(value,lows.value(key,value));
            highs[key]=std::max(value,highs.value(key,value));
            if (highs[key]-lows[key]>protocol[it.value()].toDouble())
                return "Messbedingungen weichen zu stark ab für "+key;
        }
    }
    return {};
}

QJsonObject envelope(const QJsonArray &runs,const QString &reason,const QString &created) {
    const auto first=runs.first().toObject();
    const auto protocol=sharedProtocol(first["protocol"].toObject());
    QJsonObject body{{"reference_schema",referenceSchema},{"reason",reason},{"created_utc",created},
                     {"protocol",protocol},{"reference",runs},{"count",runs.size()},
                     {"profile",first["profile"]},{"paired",protocol.contains("pair_plan")}};
    body["version_id"]=versionId(body);
    return body;
}
} // namespace

QString validateCoolingGroups(const QJsonArray &clean, const QJsonArray &current,
                              const QJsonArray &degraded) {
    if (clean.size()<minReferenceRuns || current.isEmpty() || (!degraded.isEmpty() && degraded.size()<minReferenceRuns))
        return "Für jede Referenz sind mindestens zwei unabhängige Läufe erforderlich.";
    QJsonArray all;
    for (const auto *group : {&clean,&current,&degraded}) {
        if (group->size()>maxGroupSize) return "Zu viele Läufe in einer Gruppe.";
        for (const auto &entry : *group) all.append(entry);
    }
    // Validation of the union also rejects repeated sessions and matches
    // that would pass pairwise against the middle group but not end to end.
    return validate(all,true);
}

QJsonObject referenceCommand(const QStringList &args) {
    if (args.size()<requiredArguments+minReferenceRuns || args.size()>requiredArguments+maxGroupSize)
        return fail("Aufruf ktc reference NEUE_DATEI.json BEGRÜNDUNG LAUF1.json LAUF2.json ...");
    const auto path=args[0];
    const auto reason=args[1].trimmed();
    if (reason.isEmpty() || path.trimmed().isEmpty() || path.contains(QChar::Null))
        return fail("Neuen Dateinamen und Begründung angeben.");
    qint64 remaining=maxFileBytes;
    QJsonArray runs;
    for (qsizetype i=requiredArguments;i<args.size();++i) {
        const auto run=readObject(args[i],remaining);
        if (run.isEmpty()) return fail("Ergebnisdatei ungültig oder insgesamt über 4 MiB. "+QFileInfo(args[i]).fileName());
        runs.append(run);
    }
    const auto problem=validate(runs);
    if (!problem.isEmpty()) return fail(problem);
    auto result=envelope(runs,reason,QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    const auto bytes=compact(result)+'\n';
    if (bytes.size()>maxFileBytes) return fail("Die Referenz überschreitet 4 MiB.");
    QTemporaryFile temp(QFileInfo(path).dir().absoluteFilePath(".ktc-reference-XXXXXX"));
    if (!temp.open() || temp.write(bytes)!=bytes.size() || !temp.flush() ||
        !temp.setPermissions(QFileDevice::ReadOwner))
        return fail("Private Referenzdatei konnte nicht geschrieben werden.");
    // An atomic link also rejects existing symlinks and parallel writers.
    const auto from=QFile::encodeName(temp.fileName()),to=QFile::encodeName(path);
    if (from.isEmpty() || ::link(from.constData(),to.constData())!=0)
        return fail(errno==EEXIST ? "Datei vorhanden. Bitte neuen Namen wählen."
                                 : "Referenz konnte nicht veröffentlicht werden. Zielordner prüfen.");
    result.remove("reference");
    result["ok"]=true;
    result["file"]=path;
    result["message"]="Referenz gespeichert. Die Auswahl enthält keine automatische Zustandsbewertung.";
    return result;
}

QJsonObject readReference(const QString &file) {
    qint64 remaining=maxFileBytes;
    auto body=readObject(file,remaining);
    const auto runs=body.value("reference").toArray();
    const auto reason=body.value("reason").toString().trimmed();
    const auto created=body.value("created_utc").toString();
    if (body.value("reference_schema")!=referenceSchema || reason.isEmpty() ||
        !created.endsWith('Z') || !QDateTime::fromString(created,Qt::ISODateWithMs).isValid())
        return fail("Ungültige oder nicht lesbare Referenz. Maximal 4 MiB erlaubt.");
    const auto problem=validate(runs);
    if (!problem.isEmpty()) return fail(problem);
    if (body!=envelope(runs,reason,created))
        return fail("Prüfsumme oder Metadaten stimmen nicht mit der Referenz überein.");
    body["ok"]=true;
    body["message"]="Referenz und Prüfsumme geprüft.";
    return body;
}
} // namespace ktc
