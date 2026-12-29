#include "quality.hpp"
#include "net_data.hpp"
#include "records.hpp"
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSet>
#include <QMap>
#include <QTemporaryFile>
#include <algorithm>
#include <cmath>
#include <numeric>
#include <unistd.h>

namespace ktc {
namespace {
double median(const std::vector<double> &v) {
    const auto middle = v.size()/2;
    return v.size()%2 ? v[middle] : std::midpoint(v[middle-1], v[middle]);
}
constexpr double upperPercentile = 0.95;
double nearestRank(const std::vector<double> &v, double fraction) {
    return v.at(static_cast<size_t>(std::ceil(fraction * static_cast<double>(v.size()))) - 1);
}

QString escaped(QString s) {
    // Guard text fields (including device-provided labels) against spreadsheet formulas.
    if (!s.isEmpty() && QStringLiteral("=+-@\t\r\n").contains(s.front())) s.prepend('\'');
    s.replace("\"", "\"\"");
    return "\"" + s + "\"";
}
QString cell(const QJsonValue &v) {
    if (v.isDouble()) return QString::number(v.toDouble(), 'g', 12).replace('.', ',');
    if (v.isBool()) return v.toBool() ? "1" : "0";
    if (v.isString()) return escaped(v.toString());
    if (v.isArray()) return escaped(QString::fromUtf8(QJsonDocument(v.toArray()).toJson(QJsonDocument::Compact)));
    if (v.isObject()) return escaped(QString::fromUtf8(QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact)));
    return {};
}
}
QJsonObject makeSample(QJsonObject raw, const QString &profile, qint64 elapsedMs) {
    raw["time"] = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    raw["elapsed_ms"] = elapsedMs;
    raw["profile"] = profile.isEmpty() ? QJsonValue() : QJsonValue(profile);
    return raw;
}

void SampleStatistics::push(const QJsonObject &sample) {
    static const QStringList numeric{"cpu_w","amd_soc_c","cpu_c","ccd1_c","ccd2_c","cpu_mhz","gpu_c","gpu_pct","gpu_w",
                              "gpu_limit_w","gpu_default_limit_w","gpu_requested_limit_w","gpu_configured_limit_w",
                              "gpu_enforced_limit_w","gpu_instant_w","gpu_mhz","gpu_fan_pct","throughput","cpu_throughput","cpu_pct","gpu_used_mib","gpu_allocated_mib","gpu_reserved_mib","ram_used_mib","swap_used_mib",
                              "psi_cpu_pct","psi_memory_pct","psi_io_pct","mango_mean_ms","mango_peak_ms","fps","worst_ms","no_event_intervals","no_event_ms"};
    for (const auto &key:numeric) {
        const auto value=sample.value(key);
        if (value.isDouble() && quality::usable(sample,key)) numbers_[key].push_back(value.toDouble());
    }
    const auto readings=sample.value("fans").toObject();
    for (auto it=readings.constBegin();it!=readings.constEnd();++it)
        if (it.value().toInt(-1)>=0 && quality::usable(sample,"fans."+it.key()))
            fans_[it.key()].push_back(it.value().toInt());
    const auto cpu=sample.value("cpu_mhz").toDouble();
    if (cpu>0 && cpu<lowClockMHz && quality::usable(sample,"cpu_mhz")) ++dips_;
    const auto thermal=sample.value("gpu_thermal");
    if (thermal.isBool() && quality::usable(sample,"gpu_thermal")) {
        ++thermalKnown_;
        if (thermal.toBool()) ++thermal_;
    }
}

QJsonObject SampleStatistics::finish() && {
    QJsonObject stats;
    auto describe=[](std::vector<double> &values) {
        std::sort(values.begin(), values.end());
        const auto total = std::accumulate(values.begin(), values.end(), 0.);
        return QJsonObject{{"count", static_cast<qint64>(values.size())}, {"min",values.front()},
                           {"max",values.back()}, {"mean", total/static_cast<double>(values.size())},
                           {"median",median(values)}, {"p95",nearestRank(values,upperPercentile)}};
    };
    for (auto it=numbers_.begin();it!=numbers_.end();++it) stats[it.key()]=describe(it.value());
    QJsonObject fans;
    for (auto it=fans_.begin();it!=fans_.end();++it) fans[it.key()]=describe(it.value());
    stats["fans"]=fans;
    stats["cpu_below_1ghz_samples"]=stats.contains("cpu_mhz") ? QJsonValue(dips_) : QJsonValue();
    stats["gpu_thermal_samples"]=thermalKnown_ ? QJsonValue(thermal_) : QJsonValue();
    return stats;
}
QJsonObject summary(const Samples &data) {
    SampleStatistics statistics;
    for (const auto &row:data) statistics.push(row);
    return std::move(statistics).finish();
}

PackedSamples::PackedSamples(qint64 budget):budget_(std::clamp<qint64>(budget,0,maxReplayBytes)) {}
bool PackedSamples::append(const QJsonObject &sample) {
    if (full()) return false;
    auto bytes=QJsonDocument(netdiag::exportRow(sample)).toJson(QJsonDocument::Compact);
    const qint64 lineSize=bytes.size()+1;
    if (lineSize>=maxRowBytes || lineSize>budget_-bytes_) return false;
    bytes.squeeze();
    lines_.append(std::move(bytes));
    bytes_+=lineSize;
    return true;
}

namespace {
QJsonObject objectOf(const QJsonObject &row) {
    auto result=netdiag::exportRow(row);
    netdiag::addColumns(result);
    return result;
}
QJsonObject objectOf(const QByteArray &line) {
    auto row=QJsonDocument::fromJson(line).object();
    netdiag::addColumns(row);
    return row;
}
const QByteArray &encoded(const QByteArray &line) {return line;}
QByteArray encoded(const QJsonObject &row) {return QJsonDocument(netdiag::exportRow(row)).toJson(QJsonDocument::Compact);}

template<typename Rows>
bool writeRows(const Rows &data, const QString &path, QString &error) {
    const QFileInfo info(path);
    const bool csv = info.suffix().toLower()=="csv";
    if (data.empty() || (!csv && info.suffix().toLower()!="jsonl")) {
        error = "Keine Daten oder Dateiendung fehlt (.csv oder .jsonl).";
        return false;
    }
    if (info.exists() || info.isSymLink()) {
        error = "Die Datei existiert bereits. Bitte einen neuen Namen wählen.";
        return false;
    }
    // Same filesystem. Publish via link(2) for an atomic no-replace commit, even between processes.
    QTemporaryFile tmp(info.dir().absoluteFilePath(".ktc-XXXXXX"));
    if (!tmp.open()) { error = tmp.errorString(); return false; }
    QStringList keys{"time","elapsed_ms","profile"};
    QByteArray batch;
    constexpr qsizetype batchSize = 128*1024;
    batch.reserve(batchSize);
    if (csv) {
        QSet<QString> other;
        for (const auto &entry:data) {
            const auto &s=objectOf(entry);
            for (auto i=s.constBegin(); i!=s.constEnd(); ++i)
                if (!keys.contains(i.key())) other.insert(i.key());
        }
        auto sorted = other.values();
        sorted.sort();
        keys += sorted;
        batch += keys.join(';').toUtf8()+'\n';
    }
    auto flush = [&]() {
        if (tmp.write(batch)!=batch.size()) {error = tmp.errorString(); return false;}
        batch.clear();
        return true;
    };
    for (const auto &entry:data) {
        if (csv) {
            const auto &s=objectOf(entry);
            QStringList row;
            for (const auto &k : keys) row << cell(s.value(k));
            batch += row.join(';').toUtf8();
        } else {
            const auto &row=encoded(entry);
            if (row.size()+1>=maxRowBytes || tmp.pos()+batch.size()+row.size()+1>maxReplayBytes) {
                error="Aufnahme zu groß für die Wiedergabe. Kürzeren Zeitraum wählen.";
                return false;
            }
            batch+=row;
        }
        batch += '\n';
        if (batch.size() >= batchSize && !flush()) return false;
    }
    if (!flush() || !tmp.flush()) {error=tmp.errorString();return false;}
    const auto source = QFile::encodeName(tmp.fileName());
    if (source.isEmpty() || ::link(source.constData(), QFile::encodeName(info.absoluteFilePath()).constData())!=0) {
        error = "Export fehlgeschlagen (Pfad, Schreibrechte oder Datei bereits vorhanden).";
        return false;
    }
    return true;
}
}

bool saveSamples(const Samples &data,const QString &path,QString &error) {
    return writeRows(data,path,error);
}
bool PackedSamples::save(const QString &path,QString &error) const {
    return writeRows(lines_,path,error);
}
}
