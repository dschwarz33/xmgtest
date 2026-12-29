#include "frames.hpp"
#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <algorithm>
#include <cmath>
#include <vector>

namespace ktc {
namespace {
constexpr qint64 nsPerUs=1000,nsPerMs=nsPerUs*usPerMs;
constexpr qint64 fileLimit=192LL*1024*1024;
constexpr qint64 lineLimit=8192;
constexpr qint64 headerLimit=3;
constexpr qint64 rowLimit=2'000'000;
constexpr qint64 maxElapsedNs=2LL*maxFrameOffsetMs*nsPerMs;
constexpr qint64 maxGapUs=2LL*maxIntervalMs*usPerMs;
constexpr double maxFrameMs=60.*millisecondsPerSecond;
constexpr double longFrameMs=33.3;
constexpr size_t percentScale=100;
double nearestRank(std::vector<double> &durations,size_t percent) {
    // One-based ceil(percent*N/100). Each call may permute the vector.
    const size_t rank=(percent*durations.size()+percentScale-1)/percentScale;
    auto selected=durations.begin()+static_cast<std::ptrdiff_t>(rank-1);
    std::nth_element(durations.begin(),selected,durations.end());
    return *selected;
}
QJsonObject failure(const QString &why) {return {{"ok",false},{"message",why}};}
qint64 stamp(const QJsonObject &s) {return s["mono_us"].toInteger(-1);}
void store(QJsonObject &row,const FrameInterval &stats) {
    auto quality=row["quality"].toObject();
    auto set=[&](const QString &key,const QJsonValue &value,qint64 at,const QString &unit) {
        const bool measured=stats.count>0;
        row[key]=measured?value:QJsonValue(QJsonValue::Null);
        quality[key]=QJsonObject{{"source","MangoHud CSV"},{"state",measured?"valid":"unavailable"},
            {"unit",unit},{"mono_us",measured?QJsonValue(at):QJsonValue()},
            {"age_ms",measured?QJsonValue((stamp(row)-at)/usPerMs):QJsonValue()}};
    };
    set("mango_count",stats.count,stats.lastUs,"count");
    set("mango_peak_ms",stats.peak,stats.peakUs,"ms");
    set("mango_mean_ms",stats.count ? stats.sum/stats.count : 0.,stats.lastUs,"ms");
    row["quality"]=quality;
}

// Both CLI and UI align against the same time axis. Keep a compact record of
// the interval boundaries, and reject mixed or already augmented captures.
struct Timeline {
    struct Boundary {qint64 us; qint64 seq;};
    std::vector<Boundary> rows;
    QJsonValue segment,session,boot;
    QString error;
    void append(const QJsonObject &row) {
        if (!error.isEmpty()) return;
        const auto at=stamp(row);
        const auto seq=row["seq"].toInteger(-1);
        if (seq<1) {
            error="Ungültige Sequenznummer.";
            return;
        }
        if (rows.empty()) {
            segment=row.value("segment");
            session=row.value("session_id");
            boot=row.value("boot_id");
        } else if (row["segment"]!=segment || row["session_id"]!=session ||
                   row["boot_id"]!=boot || rows.back().us>=at) {
            error="Ein einzelner durchgehender Aufnahmeabschnitt ist erforderlich.";
            return;
        }
        if (row.contains("mango_count") || row.contains("mango_peak_ms") || row.contains("mango_mean_ms")) {
            error="MangoHud ist schon zugeordnet. Für eine neue Zuordnung die Originalaufnahme öffnen.";
            return;
        }
        rows.push_back({at,seq});
    }
};
QJsonObject mapTimeline(const Timeline &timeline,const QString &csvPath,qint64 offsetMs,
                        std::vector<FrameInterval> &output) {
    const auto &rows=timeline.rows;
    if (!timeline.error.isEmpty()) return failure(timeline.error);
    if (rows.size()<2 || rows.size()>maxSamples || rows.front().us<0)
        return failure("Mindestens zwei aufeinanderfolgende Messpunkte erforderlich.");
    if (offsetMs < -maxFrameOffsetMs || offsetMs > maxFrameOffsetMs)
        return failure("Zeitversatz außerhalb des Bereichs von ±24 Stunden.");
    QFile file(csvPath);
    if (!QFileInfo(file).isFile() || !file.open(QIODevice::ReadOnly) || file.size()>fileLimit)
        return failure("MangoHud-Datei fehlt, ist nicht lesbar oder zu groß.");
    std::vector<FrameInterval> bins(rows.size());
    QCryptographicHash digest(QCryptographicHash::Sha256);
    qint64 line=0,bytes=0,previous=-1,total=0,matched=0,gaps=0;
    qsizetype columns=0,indexTime=-1,indexDuration=-1;
    size_t i=1;
    const auto start=rows.front().us;
    const auto end=rows.back().us-start;
    double maximum=0;
    qint64 longFrames=0;
    std::vector<double> durations;
    // Reserve once, at most 16 MB of doubles per import. The row limit
    // precedes insertion, even if the input grows while being read.
    durations.reserve(rowLimit);
    while (!file.atEnd()) {
        auto raw=file.readLine(lineLimit+1);
        ++line;
        bytes+=raw.size();
        if (file.error()!=QFileDevice::NoError || raw.isEmpty() || raw.size()>=lineLimit ||
            bytes>fileLimit || raw.contains('\0'))
            return failure(QString("Ungültige oder zu lange CSV-Zeile %1.").arg(line));
        digest.addData(raw);
        if (line==1 && raw.startsWith("\xef\xbb\xbf")) raw.remove(0,3);
        auto fields=raw.trimmed().split(',');
        if (!columns) {
            for (auto &token:fields) token=token.trimmed();
            if (fields.count("frametime")==1 && fields.count("elapsed")==1 && fields.count("fps")==1) {
                columns=fields.size();
                indexTime=fields.indexOf("elapsed");
                indexDuration=fields.indexOf("frametime");
            } else if (line>=headerLimit || (line==1 && !fields.contains("os"))) {
                return failure("MangoHud-Rohdatei mit fps, frametime und elapsed auswählen.");
            }
            continue;
        }
        if (++total>rowLimit) return failure("Zu viele MangoHud-Messwerte.");
        if (fields.size()!=columns)
            return failure(QString("Abweichende Spaltenzahl in Zeile %1.").arg(line));
        const auto elapsed=fields.at(indexTime).trimmed();
        bool timeOk=false,msOk=false;
        const auto ns=elapsed.toLongLong(&timeOk);
        const auto ms=fields.at(indexDuration).toDouble(&msOk);
        if (!timeOk || ns<=previous || ns>maxElapsedNs ||
            !std::all_of(elapsed.cbegin(),elapsed.cend(),[](char c){return c>='0' && c<='9';}) ||
            !msOk || !std::isfinite(ms) || ms<=0 || ms>maxFrameMs)
            return failure(QString("Zeitfolge oder Bilddauer ungültig in Zeile %1.").arg(line));
        previous=ns;
        // Right-closed sample intervals. Use relative times to avoid absolute
        // nanosecond overflow and never assign a point before its completion.
        const auto relativeNs=ns+offsetMs*nsPerMs;
        if (relativeNs<=0) continue;
        const auto at=(relativeNs+nsPerUs-1)/nsPerUs;
        if (at>end) continue;
        while (i<rows.size() && rows[i].us-start<at) ++i;
        if (i==rows.size()) continue;
        if (rows[i].us-rows[i-1].us>maxGapUs ||
            rows[i].seq-rows[i-1].seq!=1) {
            ++gaps;
            continue;
        }
        auto &bin=bins[i];
        ++bin.count;
        bin.sum+=ms;
        bin.lastUs=start+at;
        if (ms>bin.peak) {bin.peak=ms;bin.peakUs=bin.lastUs;}
        ++matched;
        durations.push_back(ms);
        if (ms>longFrameMs) ++longFrames;
        maximum=std::max(maximum,ms);
    }
    if (file.error()!=QFileDevice::NoError || !total || bytes!=file.size())
        return failure("CSV-Datei leer, unvollständig oder während des Imports geändert.");
    if (!matched) return failure("Keine Überschneidung mit gültigen Messintervallen. Zeitversatz prüfen.");
    const auto intervals=std::count_if(bins.begin(),bins.end(),[](const auto &bin){return bin.count>0;});
    const QJsonObject metadata{{"source","MangoHud Classic"},{"alignment","manual"},
        {"offset_ms",offsetMs},{"origin_us",start},{"uncertainty_ms",QJsonValue::Null},
        {"sha256",QString::fromLatin1(digest.result().toHex())},{"total",total},{"matched",matched},
        {"percentile_method","nearest_rank"},{"p50_ms",nearestRank(durations,50)},
        {"p95_ms",nearestRank(durations,95)},{"p99_ms",nearestRank(durations,99)},
        {"over_33_3_ms",longFrames},{"outside",total-matched-gaps},{"gaps",gaps},{"peak_ms",maximum},{"intervals",qint64(intervals)}};
    output=std::move(bins);
    return {{"ok",true},{"mangohud",metadata},
        {"message",QString("%1 von %2 Bildzeiten zugeordnet. Zeitversatz manuell gewählt, Genauigkeit unbekannt.")
            .arg(matched).arg(total)}};
}

void applyMapping(Capture &capture,const FrameMapping &mapping) {
    for (size_t k=0;k<capture.rows.size();++k) store(capture.rows[k],mapping.intervals[k]);
    capture.host["mangohud"]=mapping.result.value("mangohud");
    capture.rows.front()["host"]=capture.host;
}
}

FrameMapping mapFrames(const QString &path,const QByteArray &fingerprint,const QString &csvPath,qint64 offsetMs) {
    if (fingerprint.isEmpty()) return {failure("Quellprüfung fehlt."),{},{}};
    Timeline timeline;
    const auto info=scanCapture(path,[&](const QJsonObject &row){timeline.append(row);},fingerprint);
    if (!info.error.isEmpty()) return {failure(info.error),{},{}};
    FrameMapping mapping;
    mapping.fingerprint=info.fingerprint;
    mapping.result=mapTimeline(timeline,csvPath,offsetMs,mapping.intervals);
    return mapping;
}

QString saveFrameCopy(const QString &source,const QByteArray &fingerprint,
                      const FrameMapping *mapping,const QString &destination) {
    if (fingerprint.isEmpty() || (mapping && (mapping->fingerprint!=fingerprint ||
        !mapping->result.value("ok").toBool()))) return "Ungültige Zuordnung zur Aufnahme.";
    auto capture=replay(source,fingerprint);
    if (!capture.error.isEmpty()) return capture.error;
    if (mapping) {
        if (mapping->intervals.size()!=capture.rows.size()) return "Abweichende Anzahl an Messpunkten.";
        applyMapping(capture,*mapping);
    } else if (!capture.rows.front().contains("mango_count")) {
        return "Keine Bildzeiten zugeordnet.";
    }
    return saveBundle(capture.rows,capture.host,destination);
}

QJsonObject attachFrames(Capture &capture,const QString &csvPath,qint64 offsetMs) {
    if (!capture.error.isEmpty()) return failure(capture.error);
    if (capture.rows.size()>maxSamples) return failure("Zu viele Messpunkte.");
    Timeline timeline;
    timeline.rows.reserve(capture.rows.size());
    for (const auto &row:capture.rows) timeline.append(row);
    FrameMapping mapping;
    mapping.result=mapTimeline(timeline,csvPath,offsetMs,mapping.intervals);
    if (mapping.result.value("ok").toBool()) applyMapping(capture,mapping);
    return mapping.result;
}

QJsonObject importFrames(const QString &path,const QString &csvPath,qint64 offsetMs,const QString &outputDir) {
    auto capture=replay(path);
    auto result=attachFrames(capture,csvPath,offsetMs);
    if (!result.value("ok").toBool() || outputDir.isEmpty()) return result;
    const auto error=saveBundle(capture.rows,capture.host,outputDir);
    if (!error.isEmpty()) return failure(error);
    result["file"]=QFileInfo(outputDir).absoluteFilePath();
    return result;
}
}
