#include "quality.hpp"
#include "net_data.hpp"
#include "energypolicy.hpp"
#include "sensorlimits.h"
#include "capture.hpp"
#include "sessionlimits.h"
#include <QUuid>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QSet>
#include <algorithm>
#include <cstdio>
#include <fcntl.h>
#include <utility>

namespace ktc {
namespace {
constexpr size_t maxIncident=IncidentRing::capacity+maxAfterS*millisecondsPerSecond/minIntervalMs+1;
constexpr qint64 maxJsonBytes=4*1024*1024;

qint64 stamp(const QJsonObject &s) {return s.value("mono_us").toInteger(-1);}
bool sameSegment(const QJsonObject &a,const QJsonObject &b) {
    return a.value("boot_id")==b.value("boot_id") && a.value("session_id")==b.value("session_id")
        && a.value("segment")==b.value("segment") && stamp(a)<stamp(b);
}
// Energy data is optional for schema 1. When present, timing must be
// independently verifiable before using the row for replay or comparison.
bool energyTiming(const QJsonObject &row) {
    const auto at=stamp(row);
    if (row.contains("energy")) {
        const auto state=row["energy"].toObject();
        const auto when=stamp(state);
        const auto age=state["age_ms"].toInteger(-1);
        if (when<=0 || when>at || age!=(at-when)/usPerMs ||
            age>std::chrono::duration_cast<std::chrono::milliseconds>(energy::maxProviderAge).count() ||
            !state["owner"].toString().startsWith(':') || state["active"].toString().isEmpty()) return false;
        if (state.contains("end_us") && (state["end_us"].toInteger()<when ||
            state["end_us"].toInteger()>at)) return false;
        if (state.contains("tuned_mono_us")) {
            const auto tunedAt=state["tuned_mono_us"].toInteger(-1);
            if (tunedAt<when || tunedAt>at) return false;
        }
    }
    if (row.contains("energy_transitions") && (!row["energy_transitions"].isArray() ||
        row["energy_transitions"].toArray().size()>energy::requestCapacity)) return false;
    if (!row.contains("cpu_policy")) return true;
    const auto p=row["cpu_policy"].toObject();
    if (p["state"]=="stale" || p["state"]=="unavailable" || p["state"]=="partial") return true;
    const auto start=stamp(p),full=p["full_mono_us"].toInteger(),end=p["end_us"].toInteger();
    if (p["state"]!="valid" || p["coverage"]!="complete" || full<=0 || start<full ||
        start-full>policy_limits::refreshPeriod.count() || end<start || end>at ||
        at-start>qint64(curve::maxAgeMs)*usPerMs || p["age_ms"].toInteger(-1)!=(at-start)/usPerMs) return false;
    const auto policies=expandedPolicies(p);
    if (policies.isEmpty()) return false;
    for (const QJsonValue &entry:policies) {
        const auto cap=entry["max_mono_us"].toInteger(-1);
        if (cap<start || cap>end) return false;
    }
    return true;
}
bool correct(QJsonObject &s,const QJsonObject &last) {
    if (!energyTiming(s) || !netdiag::normalizeReplay(s)) return false;
    if (s.value("schema")!=telemetrySchema || s.value("seq").toInteger(-1)<1 ||
        s.value("segment").toInt(-1)<0 || stamp(s)<0 || s.value("begin_us").toInteger(-1)<0 ||
        s.value("begin_us").toInteger()>stamp(s) || s.value("elapsed_ms").toInteger(-1)<0 ||
        s.value("boot_id").toString().isEmpty() || s.value("session_id").toString().isEmpty() ||
        !QDateTime::fromString(s.value("time").toString(),Qt::ISODateWithMs).isValid() ||
        !s.value("events").isArray() || !s.value("fans").isObject() || !s.value("extra").isObject())
        return false;
    if (!last.isEmpty()) {
        if (s.value("elapsed_ms").toInteger()<=last.value("elapsed_ms").toInteger() ||
            s.value("seq").toInteger()<=last.value("seq").toInteger() || stamp(s)<=stamp(last)
            || s.value("boot_id")!=last.value("boot_id") || s.value("session_id")!=last.value("session_id")
            || s.value("segment").toInt()<last.value("segment").toInt()) return false;
    }
    const auto quality=s.value("quality").toObject();
    if (!quality.contains("cpu_c") || !quality.contains("cpu_mhz") || !quality.contains("gpu_c")) return false;
    for (const auto &field:{"cpu_c","gpu_c","cpu_mhz","gpu_w","cpu_w","core_mhz","core_pct","cpu_limit_mhz","gpu_instant_w",
                           "ccd1_c","ccd2_c","cpu_boost","cpu_epp","cpu_pct","gpu_pct","gpu_mhz","gpu_fan_pct",
                           "gpu_used_mib","gpu_allocated_mib","gpu_reserved_mib","ram_used_mib","swap_used_mib","amd_soc_c",
                           "psi_cpu_pct","psi_io_pct","psi_memory_pct","battery_pct","battery_status","ac_online","charge_limit_pct",
                           "fan_errno","fan_request1_pct","fan_request2_pct","fan_readback1_pct","fan_readback2_pct",
                           "profile","present","worst_ms","frames","skipped","no_event_ms","no_event_intervals",
                           "gpu_limit_w","gpu_requested_limit_w","gpu_configured_limit_w","gpu_enforced_limit_w","gpu_default_limit_w","ambient_c","throughput","cpu_throughput","fps",
                           "mango_count","mango_peak_ms","mango_mean_ms","amd_status","gpu_thermal","gpu_power_cap","gpu_power_brake","fan_mode"})
        if (s.contains(field) && !quality.contains(field)) return false;
    for (const auto &group:{"fans","extra"}) {
        const auto nested=s.value(group).toObject();
        for (const auto &key:nested.keys())
            if (!quality.contains(QString(group)+"."+key)) return false;
    }
    static const QSet<QString> states{"valid","unavailable","unsupported","error","stale"};
    // Leave the original bytes and fingerprint intact. Only the in-memory
    // presentation of an internally consistent but expired field changes.
    auto normalized=quality;
    for (auto it=quality.constBegin();it!=quality.constEnd();++it) {
        const auto key=it.key();
        const auto q=it.value().toObject();
        const auto state=q.value("state").toString();
        const auto unit=q.value("unit").toString();
        if (!states.contains(state) || q.value("source").toString().isEmpty()
            || unit.isEmpty()) return false;
        if (key=="cpu_throughput") {
            if (unit!="MiB/s" || q["source"]!="SHA-256" ||
                (state=="valid" && q["interval_us"].toInteger(-1)<=0)) return false;
        } else if (key!="throughput" && unit!=expectedUnit(key)) return false;
        const auto v=key.contains('.') ? s.value(key.section('.',0,0)).toObject().value(key.section('.',1)) : s.value(key);
        if (state=="valid") {
            const auto when=stamp(q);
            if (v.isUndefined() || v.isNull() || when<0 || when>stamp(s) ||
                q.value("age_ms").toInteger(-1)!=(stamp(s)-when)/usPerMs) return false;
            if (ktc::quality::expired(key,q)) {
                auto field=q;
                field["state"]="stale";
                normalized[key]=field;
            }
        }
        if (v.isNull() || v.isUndefined()) continue;
        if (key=="core_mhz" || key=="core_pct") {
            if (!v.isArray() || v.toArray().size()>maxLogicalCpus) return false;
            bool measured=false;
            for (const auto &value:v.toArray()) {
                if (value.isNull()) continue;
                measured=true;
                const double x=value.toDouble(-1);
                if (key=="core_mhz" ? (x<=0 || x>maxCoreMHz) : (x<0 || x>100)) return false;
            }
            if (measured && state!="valid" && state!="stale") return false;
            if (!measured && state=="valid") {
                auto field=q;
                field["state"]="unavailable";
                normalized[key]=field;
            }
            continue;
        }
        if (state!="valid" && state!="stale" && key!="fan_mode") return false;
        if (unit=="text" ? !v.isString() : unit=="bool" ? !v.isBool() : !v.isDouble()) return false;
        if (unit=="bitmask" && (v.toInteger(-1)<0 || v.toInteger()>UINT32_MAX)) return false;
    }
    for (const auto &v:s.value("events").toArray()) {
        const auto e=v.toObject();
        const auto grace=e.value("kind")=="marker" ? maxIntervalMs*usPerMs : 0;
        if (e.value("boot_id")!=s.value("boot_id") || stamp(e)<0 ||
            (stamp(e)>stamp(s) && stamp(e)-stamp(s)>grace) ||
            e.value("source").toString().isEmpty() || e.value("kind").toString().isEmpty()) return false;
    }
    if (normalized!=quality) s["quality"]=normalized;
    return true;
}
}
void IncidentRing::release() {
    held_.clear();due_=0;interrupted_=false;latestStutter_={};
    incidentId_.clear();
}
qint64 IncidentRing::remainingUs(qint64 now) const {
    if (!pending() || history_.empty() || now<stamp(history_.back())) return 0;
    const auto age=now-stamp(history_.back());
    // Expire on a long gap anywhere in the tail, even before the final row.
    const auto gapBudget=maxIntervalMs*usPerMs-age;
    const auto endBudget=due_-now+session_limits::postGrace.count()*usPerSecond;
    return std::max<qint64>(0,std::min(gapBudget,endBudget));
}
void IncidentRing::interrupt() {
    if (!pending()) return;
    interrupted_=true;
    due_=0;
}
void IncidentRing::push(const QJsonObject &s) {
    if (pending() && !remainingUs(stamp(s))) interrupt();
    if (!history_.empty() && !sameSegment(history_.back(),s)) {
        interrupt();
        history_.clear();
        stutters_.clear();
        precedingUs_=precedingSeq_=precedingJournalGaps_=-1;
    }
    while (!history_.empty() && (history_.size()>=capacity ||
           stamp(s)-stamp(history_.front())>maxBeforeS*usPerSecond)) {
        precedingUs_=stamp(history_.front());
        precedingSeq_=history_.front().value("seq").toInteger(-1);
        precedingJournalGaps_=history_.front().value("journal_gaps").toInteger(-1);
        if (!stutters_.empty() && stutters_.front()==precedingUs_) stutters_.pop_front();
        history_.pop_front();
    }
    history_.push_back(s);
    latestStutter_=detector_.push(s);
    if (!latestStutter_.isEmpty()) stutters_.push_back(stamp(s));
    if (!pending()) return;
    if (held_.size()>=maxIncident) {interrupt();return;}
    held_.push_back(s);
    if (stamp(s)>=due_) due_=0;
}
bool IncidentRing::stutterAt(qint64 monoUs) const {
    return std::binary_search(stutters_.begin(),stutters_.end(),monoUs);
}
bool IncidentRing::sustainedLowClock(int belowMHz) const {
    constexpr size_t required=2;
    constexpr auto maxGapUs=2*usPerSecond;
    if (belowMHz<=0 || belowMHz>maxCoreMHz || history_.size()<required || !held_.empty()) return false;
    const auto &previous=history_[history_.size()-required];
    const auto &last=history_.back();
    const auto seq=last["seq"].toInteger(-1);
    if (seq<=1 || seq-1!=previous["seq"].toInteger(-1) ||
        stamp(previous)<0 || stamp(last)-stamp(previous)>maxGapUs) return false;
    // Repeated delivery of a cached frequency is only one observation.
    const auto measuredAt=[](const QJsonObject &row) {
        return row["quality"]["cpu_mhz"]["mono_us"].toInteger(stamp(row));
    };
    if (measuredAt(last)<=measuredAt(previous)) return false;
    for (const auto *s:{&previous,&last}) {
        const auto clock=s->value("cpu_mhz").toDouble();
        if (!quality::usable(*s,"cpu_mhz") ||
            clock<=0 || clock>=belowMHz) return false;
    }
    return true;
}
bool IncidentRing::canMark(qint64 now) const {
    if (history_.empty() || !held_.empty()) return false;
    const auto last=stamp(history_.back());
    return last>=0 && now>=last && now-last<=maxIntervalMs*usPerMs;
}
bool IncidentRing::mark(int before,int after,qint64 now,MarkSource source,int belowMHz) {
    if (!canMark(now) || before<0 || after<0 || before>maxBeforeS || after>maxAfterS) return false;
    if (source==MarkSource::LowClock && !sustainedLowClock(belowMHz)) return false;
    if (source==MarkSource::Stutter && latestStutter_.isEmpty()) return false;
    for (const auto &s:history_)
        if (stamp(s)>=now-before*usPerSecond) held_.push_back(s);
    if (held_.empty()) held_.push_back(history_.back());
    auto &sample=held_.back();
    QJsonObject marker;
    switch (source) {
    case MarkSource::Manual:
        marker=eventAt(sample,"marker","user","Vorfall markiert");
        break;
    case MarkSource::LowClock:
        marker=eventAt(sample,"marker","CPPC/L3",
                       QString("Zwei Messpunkte unter %1 MHz. Ursache offen.").arg(belowMHz));
        marker["threshold_mhz"]=belowMHz;
        break;
    case MarkSource::Stutter:
        // Keep the original observation even with a zero-length lead-in.
        marker=latestStutter_;
        marker["kind"]="marker";
        marker["detected_us"]=stamp(latestStutter_);
        break;
    }
    // Two successive captures can refer to exactly the same sample.
    incidentId_=QUuid::createUuid().toString(QUuid::WithoutBraces);
    marker["incident_id"]=incidentId_;
    marker["mono_us"]=now;
    marker["before_s"]=before;
    marker["after_s"]=after;
    auto events=sample.value("events").toArray();
    events.append(marker);
    sample["events"]=events;
    if (after) due_=now+after*usPerSecond;
    return true;
}
namespace {
QByteArray readJsonBytes(const QString &file) {
    QFile f(file);
    if (!QFileInfo(file).isFile() || !f.open(QIODevice::ReadOnly) || f.size()>maxJsonBytes) return {};
    const auto bytes=f.read(maxJsonBytes+1);
    if (bytes.size()>maxJsonBytes || f.error()!=QFileDevice::NoError || bytes.size()!=f.size()) return {};
    return bytes;
}

CaptureInfo readCapture(const QString &path,const SampleVisitor &visit,
                        const QByteArray &expectedFingerprint,bool fingerprint) {
    const bool bundle=QFileInfo(path).isDir();
    const auto metadata=bundle?readJsonBytes(QDir(path).filePath("metadata.json")):QByteArray{};
    const auto manifest=bundle?QJsonDocument::fromJson(metadata).object():QJsonObject{};
    if (bundle && manifest.value("schema")!=telemetrySchema) return {{},{},"Metadaten fehlen oder Schema unbekannt."};
    QFile f(bundle?QDir(path).filePath("samples.jsonl"):path);
    if (!QFileInfo(f).isFile() || !f.open(QIODevice::ReadOnly) || f.size()>maxReplayBytes)
        return {{},{},"Aufnahme fehlt, ist nicht lesbar oder zu groß."};

    // Hash the exact bytes we parse. A fixed-length manifest digest separates
    // metadata from JSONL. Plain files use the digest of empty metadata.
    QCryptographicHash digest(QCryptographicHash::Sha256);
    if (fingerprint) digest.addData(QCryptographicHash::hash(metadata,QCryptographicHash::Sha256));
    CaptureInfo info;
    QJsonObject previous;
    qint64 count=0,bytes=0;
    const auto originalSize=f.size();
    while (!f.atEnd()) {
        const auto line=f.readLine(maxRowBytes+1);
        bytes+=line.size();
        if (line.isEmpty() || bytes>originalSize || bytes>maxReplayBytes ||
            line.size()>=maxRowBytes || count>=maxSamples)
            return {{},{},"Aufnahme unvollständig, zu groß oder während des Lesens geändert."};
        auto row=QJsonDocument::fromJson(line).object();
        if (!correct(row,previous))
            return {{},{},QString("Ungültige Aufnahme in Zeile %1. Schema, Einheit oder Zeitfolge prüfen.").arg(count+1)};
        if (!count) info.host=row.value("host").toObject();
        if (fingerprint) digest.addData(line);
        // Recompute diagnoses even on the streaming path. Cached diagnoses
        // never reach a live analyzer or a control path.
        row["diagnoses"]=evidence(row);
        if (visit) visit(row);
        previous=std::move(row);
        ++count;
    }
    if (!count || f.error()!=QFileDevice::NoError || bytes!=originalSize || bytes!=f.size())
        return {{},{},"Leere oder unvollständige Aufnahme."};
    if (bundle) {
        // Validation keeps both IDs constant throughout the recording.
        if (manifest.value("samples").toInteger()!=count ||
            manifest.value("boot_id")!=previous.value("boot_id") ||
            manifest.value("session_id")!=previous.value("session_id"))
            return {{},{},"Metadaten passen nicht zur Aufnahme."};
        info.host=manifest.value("host").toObject();
    }
    if (fingerprint) info.fingerprint=digest.result();
    if (!expectedFingerprint.isEmpty() && expectedFingerprint!=info.fingerprint)
        return {{},{},"Aufnahme oder Metadaten wurden geändert. Bitte die Aufnahme erneut öffnen."};
    return info;
}
}
QJsonObject readObject(const QString &file) {
    return QJsonDocument::fromJson(readJsonBytes(file)).object();
}
CaptureInfo scanCapture(const QString &path,const SampleVisitor &visit,const QByteArray &expectedFingerprint) {
    return readCapture(path,visit,expectedFingerprint,true);
}
Capture replay(const QString &path,const QByteArray &expectedFingerprint) {
    Capture result;
    auto info=readCapture(path,[&](const QJsonObject &row){result.rows.push_back(row);},
                          expectedFingerprint,!expectedFingerprint.isEmpty());
    if (!info.error.isEmpty()) return {{},{},info.error};
    result.host=std::move(info.host);
    return result;
}
QString saveBundle(const Samples &rows,const QJsonObject &host,const QString &path) {
    const QFileInfo dest(path);
    if (rows.empty() || dest.exists() || dest.isSymLink() || dest.fileName().isEmpty())
        return "Neuer Ordner erforderlich. Keine Daten wurden überschrieben.";
    QTemporaryDir stage(dest.dir().absoluteFilePath(".ktc-XXXXXX"));
    if (!stage.isValid()) return "Kein Schreibzugriff auf den Zielordner.";
    QJsonObject meta{{"schema",telemetrySchema},{"host",host},{"boot_id",rows.front().value("boot_id")},
                     {"session_id",rows.front().value("session_id")},{"samples",qint64(rows.size())},
                     {"first_us",stamp(rows.front())},{"last_us",stamp(rows.back())}};
    Samples csv;
    csv.reserve(rows.size());
    QFile events(stage.filePath("events.jsonl"));
    if (!events.open(QIODevice::WriteOnly|QIODevice::NewOnly)) return events.errorString();
    for (const auto &sample:rows) {
        auto row=netdiag::exportRow(sample);
        for (const auto &event:row.take("events").toArray()) {
            const auto line=QJsonDocument(event.toObject()).toJson(QJsonDocument::Compact)+'\n';
            if (events.write(line)!=line.size()) return events.errorString();
        }
        row.remove("quality");row.remove("diagnoses");row.remove("host");
        csv.push_back(std::move(row));
    }
    if (!events.flush()) return events.errorString();
    events.close();
    QFile metadata(stage.filePath("metadata.json"));
    const auto bytes=QJsonDocument(meta).toJson();
    if (!metadata.open(QIODevice::WriteOnly|QIODevice::NewOnly) || metadata.write(bytes)!=bytes.size() ||
        !metadata.flush()) return metadata.errorString();
    metadata.close();
    QString error;
    if (!saveSamples(rows,stage.filePath("samples.jsonl"),error) ||
        !saveSamples(csv,stage.filePath("samples.csv"),error)) return error;
    const auto src=QFile::encodeName(stage.path()),dst=QFile::encodeName(dest.absoluteFilePath());
    if (::renameat2(AT_FDCWD,src.constData(),AT_FDCWD,dst.constData(),RENAME_NOREPLACE))
        return "Veröffentlichung fehlgeschlagen. Ziel bereits belegt oder Dateisystem ungeeignet.";
    stage.setAutoRemove(false);
    return {};
}
namespace {
// Accumulate exact quantiles and bounded gameplay evidence, retaining only
// the last complete row for the report. Validation can still fail at EOF.
class ReplayReport final {
public:
    void append(const QJsonObject &row) {
        ++count_;
        statistics_.push(row);
        (void)detector_.push(row);
        for (const auto &event:row.value("events").toArray()) {
            const auto kind=event.toObject().value("kind").toString();
            events_[kind]=events_.value(kind).toInteger()+1;
        }
        last_=row;
    }
    QJsonObject finish(const QJsonObject &host,const QString &error) && {
        if (!error.isEmpty() || !count_) return {{"ok",false},{"message",error}};
        return {{"ok",true},{"message","Aufnahme geprüft."},{"samples",count_},{"host",host},
                {"summary",std::move(statistics_).finish()},{"gameplay",detector_.summary()},
                {"events",events_},{"last",last_}};
    }
private:
    SampleStatistics statistics_;
    StutterDetector detector_;
    QJsonObject events_,last_;
    qint64 count_=0;
};
}
QJsonObject describeCapture(const Capture &c) {
    ReplayReport report;
    if (c.error.isEmpty()) for (const auto &row:c.rows) report.append(row);
    return std::move(report).finish(c.host,c.error);
}
QJsonObject describeCaptureFile(const QString &path) {
    ReplayReport report;
    // The CLI never reopens this file, so the shared scanner can omit the fingerprint.
    const auto info=readCapture(path,[&](const QJsonObject &row){report.append(row);},{},false);
    return std::move(report).finish(info.host,info.error);
}
}
