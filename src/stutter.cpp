#include "stutter.hpp"
#include "telemetry.hpp"
#include "limits.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace ktc {
namespace {
constexpr qint64 historyUs=4*usPerSecond;
constexpr qint64 minSpanUs=usPerSecond;
constexpr qint64 maxGapUs=curve::maxAgeMs*usPerMs;
constexpr size_t minBaseline=4;
// Permit timer jitter while bounding memory even on much denser imported data.
constexpr size_t maxBaseline=2*(historyUs/(minIntervalMs*usPerMs)+1);
constexpr double longGapMs=50, longGapFactor=2.5;
constexpr double dropFraction=0.60, dropGapMs=25, dropGapFactor=2;
constexpr int recoveryIntervals=2, maxExamples=5;
constexpr auto presentSource="XPresent";

QJsonValue reading(const QJsonObject &row,const QString &key,bool game=false) {
    const auto q=row["quality"].toObject().value(key).toObject();
    const auto age=q["age_ms"].toInteger(-1);
    const auto source=q["source"].toString();
    const auto unit=expectedUnit(key);
    if (q["state"]!="valid" || age<0 || age>curve::maxAgeMs || q["unit"]!=unit ||
        source.isEmpty() || (game && source!=presentSource)) return {};
    const auto value=row.value(key);
    if (key=="present") return value;
    if (unit=="bool") return value.isBool() ? value : QJsonValue();
    if (key=="amd_status") {
        const auto bits=value.toInteger(-1);
        if (bits<0 || bits>std::numeric_limits<quint32>::max()) return {};
    }
    const double n=value.toDouble(-1);
    if (!std::isfinite(n) || n<0 || (unit=="MHz" && n==0)) return {};
    return value;
}

QJsonObject occurrence(const QJsonObject &row,double baseline,bool longGap) {
    const auto fps=row["fps"].toDouble(),gap=row["worst_ms"].toDouble();
    auto text=QString("PoE 2 mit %1 FPS, zuvor %2 FPS. Längster Bildabstand %3 ms.")
        .arg(fps,0,'f',0).arg(baseline,0,'f',0).arg(QString::number(gap,'f',1).replace('.',','));
    auto event=eventAt(row,"stutter",presentSource,text);
    event["reason"]=longGap?"frame_gap":"fps_drop";
    event["baseline_fps"]=baseline;
    for (const auto *key:{"time","seq","fps","worst_ms"}) event[key]=row.value(key);
    for (const auto *key:{"cpu_mhz","cpu_limit_mhz","cpu_c","cpu_w","gpu_c","gpu_w",
                          "gpu_thermal","gpu_power_cap","gpu_power_brake","amd_status"})
        event[key]=reading(row,key);
    if (const auto bits=event.value("amd_status");bits.isDouble())
        event["amd_flags"]=QJsonArray::fromStringList(amdFlags(static_cast<quint32>(bits.toInteger())));
    if (event.value("cpu_mhz").isDouble())
        event["message"]=text+QString(" CPU bei %1 MHz.").arg(event.value("cpu_mhz").toDouble(),0,'f',0);
    return event;
}
}

QJsonObject StutterDetector::push(const QJsonObject &row) {
    const auto now=row["mono_us"].toInteger(-1),seq=row["seq"].toInteger(-1);
    if (row["present"]!="measured" || now<0 || seq<1 || row["segment"].toInt(-1)<0 ||
        row["boot_id"].toString().isEmpty() || row["session_id"].toString().isEmpty() ||
        row["skipped_gui"].toInteger()>0 || reading(row,"present",true)!="measured" ||
        reading(row,"fps",true).toDouble()<=0 || reading(row,"worst_ms",true).toDouble()<=0) {
        // A blank interval breaks the FPS reference. Keep only evidence of
        // a subsequent measured long frame, never infer a cause or a drop.
        lastGap_={};
        if (now>=0 && seq>0 && row["skipped_gui"].toInteger()==0 &&
            reading(row,"present",true)=="no_events") lastGap_=row;
        history_.clear();
        previous_={};
        recoveryLeft_=0;
        return {};
    }
    ++valid_;
    const auto fps=row["fps"].toDouble(),gap=row["worst_ms"].toDouble();
    if (!lastGap_.isEmpty()) {
        const auto since=now-lastGap_["mono_us"].toInteger();
        if (gap>=longGapMs && since>0 && since<=maxGapUs &&
            lastGap_["seq"].toInteger()==seq-1 && lastGap_["session_id"]==row["session_id"] &&
            lastGap_["boot_id"]==row["boot_id"] && lastGap_["segment"]==row["segment"]) {
            ++resumedGaps_;
            longestResumedMs_=std::max(longestResumedMs_,gap);
        }
        lastGap_={};
    }
    if (!history_.empty()) {
        const auto last=history_.back().at;
        if (now<=last || now-last>maxGapUs || seq-1!=previous_.value("seq").toInteger() ||
            row["boot_id"]!=previous_.value("boot_id") || row["session_id"]!=previous_.value("session_id") ||
            row["segment"]!=previous_.value("segment")) {
            history_.clear();
            recoveryLeft_=0;
        }
    }
    QJsonObject event;
    // Anchor the window at the last completed interval. The current drop must
    // neither shift the median nor displace history due to one-second polling jitter.
    if (history_.size()>=minBaseline && history_.back().at-history_.front().at>=minSpanUs) {
        ++evaluated_;
        std::array<double,maxBaseline> rates;
        auto end=rates.begin();
        for (const auto &p:history_) *end++=p.fps;
        std::sort(rates.begin(),end);
        const auto count=history_.size();
        const double baseline=(rates[(count-1)/2]+rates[count/2])/2;
        const double typicalMs=millisecondsPerSecond/baseline;
        const bool longGap=gap>=longGapMs && gap>=longGapFactor*typicalMs;
        const bool drop=fps<=dropFraction*baseline && gap>=dropGapMs && gap>=dropGapFactor*typicalMs;
        if (longGap || drop) {
            if (!recoveryLeft_) event=occurrence(row,baseline,longGap);
            recoveryLeft_=recoveryIntervals;
        } else if (recoveryLeft_) --recoveryLeft_;
    }
    while (!history_.empty() && (history_.size()>=maxBaseline || now-history_.front().at>historyUs))
        history_.pop_front();
    history_.push_back({now,fps});
    previous_=row;
    if (!event.isEmpty()) {
        ++incidents_;
        if (event.value("cpu_mhz").isDouble()) {
            ++clocks_;
            if (event.value("cpu_mhz").toDouble()<lowClockMHz) ++low_;
        }
        if (examples_.size()<maxExamples) examples_.append(event);
    }
    return event;
}

QJsonObject StutterDetector::summary() const {
    QString message;
    if (!valid_) message="Keine gültigen Bildzeiten von PoE 2.";
    else if (!evaluated_) message="Zu wenige zusammenhängende Bildzeitmessungen für einen Vergleich.";
    else if (!incidents_) message="In den auswertbaren Intervallen wurde kein Ruckler erkannt.";
    else {
        message=QString("%1 Ruckler erkannt.").arg(incidents_);
        if (!clocks_) message+=" CPU-Takt dabei unbekannt.";
        else message+=QString(" Bei %1 von %2 mit Taktmessung lag die CPU unter 1 GHz.").arg(low_).arg(clocks_);
    }
    if (resumedGaps_) message+=QString(" Lange Bildabstände direkt nach Datenlücken %1. Maximum %2 ms.")
        .arg(resumedGaps_).arg(longestResumedMs_,0,'f',1);
    return {{"gaps_after_no_events",resumedGaps_},
            {"max_gap_after_no_events_ms",resumedGaps_?QJsonValue(longestResumedMs_):QJsonValue()},
            {"valid_intervals",valid_},{"evaluated_intervals",evaluated_},
            {"incidents",evaluated_?QJsonValue(incidents_):QJsonValue()},
            {"with_valid_clock",evaluated_?QJsonValue(clocks_):QJsonValue()},
            {"with_low_clock",evaluated_ && (!incidents_ || clocks_)?QJsonValue(low_):QJsonValue()},
            {"examples",examples_},{"message",message}};
}

QJsonObject gameplaySummary(const Samples &rows) {
    StutterDetector detector;
    for (const auto &row:rows) (void)detector.push(row);
    return detector.summary();
}
}
