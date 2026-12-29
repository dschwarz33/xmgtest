#include "logincheck.hpp"
#include "language.hpp"
#include "telemetry.hpp"
#include "../driver/xne16a25.h"

namespace ktc {
namespace {
constexpr qint64 warmupMs=5*millisecondsPerSecond;
constexpr qint64 timeoutMs=15*millisecondsPerSecond;
constexpr qint64 requiredSamples=4;
constexpr qint64 maxAgeUs=curve::maxAgeMs*usPerMs;
constexpr qint64 resumeGapUs=250*usPerMs; // Same threshold as Telemetry::complete.
constexpr auto boardSource=KTC_DRIVER "/ABI1";

bool fresh(const QJsonObject &quality,const QString &key,const QString &source,
           qint64 sampleUs,qint64 nowUs) {
    const auto q=quality.value(key).toObject();
    const auto at=q.value("mono_us").toInteger(-1);
    const auto cacheMs=q.contains("cache_ms") ? q.value("cache_ms").toInteger(-1) : 0;
    return q.value("state")=="valid" && q.value("source")==source &&
           q.value("unit")==expectedUnit(key) && at>0 && at<=sampleUs &&
           q.value("age_ms").toInteger(-1)==(sampleUs-at)/usPerMs &&
           cacheMs>=0 && cacheMs<=curve::maxAgeMs && nowUs-at<=maxAgeUs-cacheMs*usPerMs;
}
}

void LoginCheck::arm(qint64 bootMs) {
    if (state_!=State::Disabled) return;
    if (bootMs<0) {
        refuse(ui::tr("Systemzeit nicht verfügbar.","System clock unavailable."));
        return;
    }
    state_=State::Waiting;
    armedMs_=bootMs;
    message_=ui::tr("Prüfe Temperaturen und Lüfter nach der Anmeldung.","Checking temperatures and fans at login.");
}

bool LoginCheck::refuse(const QString &reason) {
    state_=State::Finished;
    message_=ui::tr("Keine automatische Übernahme. ","No automatic takeover. ")+reason;
    return false;
}

void LoginCheck::cancel() {
    if (pending()) refuse(ui::tr("Startprüfung abgebrochen.","Startup check cancelled."));
}

bool LoginCheck::push(const QJsonObject &sample,qint64 bootMs,qint64 monoUs) {
    if (!pending()) return false;
    if (bootMs<armedMs_ || bootMs-armedMs_>=timeoutMs)
        return refuse(ui::tr("Zeitfenster nach der Anmeldung abgelaufen. ","Login check timed out. ")+message_);

    const auto at=sample.value("mono_us").toInteger(-1);
    const auto begin=sample.value("begin_us").toInteger(-1);
    const auto boot=sample.value("boot_id").toString();
    const auto session=sample.value("session_id").toString();
    if (sample.value("schema")!=telemetrySchema || boot.isEmpty() || session.isEmpty() ||
        (received_ && (boot!=bootId_ || session!=sessionId_)))
        return refuse(ui::tr("Messsitzung fehlt oder hat gewechselt.","Missing or changed measurement session."));
    if (sample.value("segment")!=0 || sample.value("seq").toInteger(-1)!=received_+1 ||
        (sample.contains("skipped_gui") && sample.value("skipped_gui")!=0))
        return refuse(ui::tr("Ruhezustand oder ausgelassene Messung erkannt.","Sleep or missing sample detected."));
    if (begin<0 || begin>at || at>monoUs || monoUs-begin>maxAgeUs)
        return refuse(ui::tr("Messung veraltet oder Zeitstempel ungültig.","Stale reading or invalid timestamp."));
    if (received_) {
        if (at<=lastSampleUs_ || at-lastSampleUs_>maxAgeUs || begin<lastSampleUs_ ||
            monoUs<=lastMonoUs_ || monoUs-lastMonoUs_>maxAgeUs ||
            bootMs<=lastBootMs_ || bootMs-lastBootMs_>curve::maxAgeMs)
            return refuse(ui::tr("Messfolge unterbrochen.","Interrupted sequence of readings."));
        // BOOTTIME includes sleep. MONOTONIC stops even if a queued pre-sleep
        // sample has not yet been delivered and thus still reports segment 0.
        const auto delta=(bootMs-lastBootMs_)*usPerMs-(monoUs-lastMonoUs_);
        if (delta>resumeGapUs || delta < -resumeGapUs)
            return refuse(ui::tr("Zeitsprung oder Ruhezustand erkannt.","Clock jump or sleep detected."));
    }

    bootId_=boot;
    sessionId_=session;
    lastBootMs_=bootMs;
    lastMonoUs_=monoUs;
    lastSampleUs_=at;
    ++received_;
    const auto quality=sample.value("quality").toObject();
    // Initial asynchronous workers may not have replied yet. Consume the
    // sequence number but never count such a row towards admission. Once
    // sampling is established every failure remains terminal.
    if (!confirmed_) {
        const auto mode=sample.value("fan_mode");
        const auto error=sample.value("fan_errno");
        const auto missing=[&](const QString &key) {
            return quality.value(key).toObject().value("state")=="unavailable";
        };
        const auto rpm=sample.value("fans").toObject();
        if (mode=="unavailable" && error.isNull() && missing("fan_mode")) {
            message_=ui::tr("Warte auf den Lüftertreiber.","Waiting for the fan driver.");
            return false;
        }
        if (mode=="mainboard" && error==0) {
            if ((sample.value("gpu_c").isNull() && missing("gpu_c")) ||
                (sample.value("cpu_c").isNull() && missing("cpu_c"))) {
                message_=ui::tr("Warte auf CPU- und GPU-Temperatur.","Waiting for CPU and GPU temperatures.");
                return false;
            }
            for (const auto *name:{KTC_DRIVER " fan1",KTC_DRIVER " fan2"}) {
                const auto key=QStringLiteral("fans.")+name;
                // BoardProbe removes an aged first RPM while the initial
                // CHECK is still pending. It cannot validate a takeover.
                const auto stale=quality.value(key).toObject().value("state")=="stale";
                if (!rpm.contains(name) && (!quality.contains(key) || missing(key) || stale)) {
                    message_=ui::tr("Warte auf beide Drehzahlen.","Waiting for both fan speeds.");
                    return false;
                }
            }
        }
    }
    if (sample.value("fan_mode")!="mainboard" || sample.value("fan_errno")!=0 ||
        !fresh(quality,"fan_mode",boardSource,at,monoUs) ||
        !fresh(quality,"fan_errno",boardSource,at,monoUs))
        return refuse(ui::tr("Fehlerfreier Mainboardbetrieb nicht bestätigt.","Healthy firmware control not confirmed."));
    if (!fresh(quality,"cpu_c","hwmon/CPU",at,monoUs) ||
        !fresh(quality,"gpu_c","NVML",at,monoUs) ||
        !curve::preview(curve::gaming(),sample.value("cpu_c").toDouble(),sample.value("gpu_c").toDouble()))
        return refuse(ui::tr("CPU- oder GPU-Temperatur fehlt, ist veraltet oder ungültig.","CPU or GPU temperature missing, stale or invalid."));
    const auto fans=sample.value("fans").toObject();
    for (const QString &key:{QStringLiteral(KTC_DRIVER " fan1"),QStringLiteral(KTC_DRIVER " fan2")}) {
        const auto rpm=fans.value(key).toInt(-1);
        if (rpm<curve::minFeedbackRpm || rpm>KTC_MAX_RPM ||
            !fresh(quality,"fans."+key,"hwmon/"+key,at,monoUs))
            return refuse(ui::tr("Drehzahl fehlt, ist veraltet oder ungültig.","Fan speed missing, stale or invalid."));
    }

    ++confirmed_;
    message_=ui::tr("Prüfe die Messfolge vor der Übernahme.","Checking consecutive readings before taking control.");
    if (confirmed_<requiredSamples || bootMs-armedMs_<warmupMs) return false;
    state_=State::Finished;
    message_.clear();
    return true;
}
}
