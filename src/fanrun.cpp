#include "fanrun.hpp"
#include "fanclient.hpp"
#include "fanlimits.h"
#include "sampleclock.hpp"
#include "fans.hpp"
#include "sensors.hpp"
#include "sensorlimits.h"
#include "readchannel.hpp"
#include "powertelemetry.hpp"
#include "records.hpp"
#include "telemetry.hpp"
#include <QElapsedTimer>
#include <QThread>
#include <QJsonArray>
#include <algorithm>
#include <utility>

namespace ktc {
namespace {
using namespace fan_limits;

// The CLI has no background telemetry collector. Read the CPU counter in one
// private worker and pair it only with the GPU sample that started that query.
// Never wait for a response on the path to a fan command.
class CliPower final {
    struct Pending {
        double gpuW;
        qint64 gpuUs,requestUs;
    };
    detail::ReadChannel package;
    std::optional<Pending> pending;
    std::optional<qint64> sleepUs;
public:
    [[nodiscard]] std::optional<curve::PowerSample> poll(const QJsonObject &sample) {
        const auto now=monotonicUs();
        const auto boot=sample_clock::readUs(CLOCK_BOOTTIME);
        if (now<=0 || boot<now || (sleepUs && boot-now-*sleepUs>sensor_limits::resumeGap.count())) {
            package.invalidate();
            pending.reset();
            sleepUs.reset();
            return {};
        }
        sleepUs=boot-now;
        const auto previous=std::exchange(pending,std::nullopt);
        const auto reply=package.receive();
        // A late reply loses its GPU partner here. A still-busy channel refuses
        // the next request, so that reply cannot acquire a new partner.
        const auto gpu=curve::rawGpuPower(sample);
        if (gpu && gpu->stampUs<=now && package.request({detail::ReadGroup::Package}))
            pending=Pending{gpu->watts,gpu->stampUs,now};

        const auto cpu=reply.value("cpu_w");
        const auto cpuUs=reply.value("mono_us").toInteger();
        const auto intervalUs=reply.value("interval_us").toInteger();
        if (!previous || !cpu.isDouble() || cpuUs<previous->requestUs || intervalUs<=0) return {};
        return curve::PowerSample{cpu.toDouble(),previous->gpuW,cpuUs,previous->gpuUs,intervalUs};
    }
};

curve::Duty probeDuty(qint64 tick,curve::Duty safety) {
    const bool high=tick>=highStart.count() && tick<highEnd.count();
    if (!high) return fullDuty;
    return {std::max(highDuty.fan1,safety.fan1),std::max(highDuty.fan2,safety.fan2)};
}
QJsonObject failed(const QString &msg) { return {{"ok",false},{"message",msg}}; }
QJsonValue pwm(std::optional<curve::Duty> value) {
    if (!value) return QJsonValue::Null;
    return QJsonObject{{"pwm1",value->fan1},{"pwm2",value->fan2}};
}
}
QJsonObject runFans(const QStringList &args,const std::atomic_bool &stop) {
    const bool test=args==QStringList{"test","--apply"};
    bool number=false;
    const int seconds=test ? static_cast<int>(testDuration.count()) : args.value(2).toInt(&number);
    if (!test && !(args.size()==4 && args.at(0)=="run" && args.at(1)=="--seconds" &&
                   number && seconds>=1 && seconds<=maxSeconds && args.at(3)=="--apply"))
        return {{"ok",false},{"reason","usage"},
                {"message","fans test --apply oder fans run --seconds 1..3600 --apply"}};
    const auto requestedAt=sample_clock::bootMs();
    const auto before=fans({"control"});
    const auto board=before["control"].toObject();
    if (!confirmedMainboard(board))
        return failed(before["message"].toString());
    QString error;
    const auto config=test ? std::optional(curve::gaming()) : curve::load(error);
    if (!config) return failed(error);

    Sensors sensors;
    CliPower power;
    curve::Controller controller;
    FanSession session;
    QJsonArray readings;
    QElapsedTimer elapsed;
    elapsed.start();
    const qint64 duration=millisecondsPerSecond*seconds;
    int cycles=0;
    qint64 lastSample=-1;
    qint64 previousPwmUs=board["mono_us"].toInteger();
    const auto cancelled=[&] { return stop.load() || elapsed.elapsed()>=duration; };
    std::optional<curve::Duty> requested,confirmed,minimum;
    while (!cancelled()) {
        const auto sampledAt=sample_clock::bootMs();
        if (session.active() && !timely(lastSample,sampledAt)) {
            error="Zu lange Pause zwischen den Lüftermessungen.";
            break;
        }
        const auto tick=elapsed.elapsed();
        auto sample=sensors.read();
        sample["elapsed_ms"]=tick;
        const auto watts=config->predictive ? power.poll(sample) : std::nullopt;
        const auto duty=controller.update(*config,sample,elapsed.elapsed(),watts,watts ? monotonicUs() : -1);
        if (!duty) {
            error=controller.error();
            break;
        }
        if (cancelled()) break;
        if (!timely(sampledAt,sample_clock::bootMs())) {
            error="Die Sensordaten sind zu alt.";
            break;
        }
        const auto rpm=RpmTimes::fromSample(sample);
        qint64 requestUs=0;
        // GET and CAPS may block after the initial curve check. Recheck
        // both original RPM timestamps at the actual dispatch decision.
        const auto commit=[&] {
            requestUs=monotonicUs();
            return !cancelled() && timely(sampledAt,sample_clock::bootMs()) && rpm.current(requestUs);
        };
        const bool running=session.active();
        const auto command=!running ? fullDuty : (test ? probeDuty(tick,*duty) : *duty);
        if (running && !commit()) {
            error=cancelled() ? "Lüftersteuerung abgebrochen." : "Die Lüfterrückmeldung ist zu alt.";
            break;
        }
        const bool ok=running ? session.update(command)
                              : session.start(config->layout,requestedAt,cancelled,commit);
        if (!ok) {
            error=session.message();
            break;
        }
        const auto confirmedUs=monotonicUs();
        if (stop.load()) break;
        if (!timely(sampledAt,sample_clock::bootMs())) {
            error="Die Rückmeldung der Lüftersteuerung ist zu alt.";
            break;
        }
        const auto ack=session.confirmed();
        // The short diagnostic uses its own high-speed pattern. Normal runs
        // always feed the owner's verified reply back to the curve.
        if (!ack || (!test && !controller.acknowledge(ack,elapsed.elapsed(),session.quietEcC()))) {
            error=ack ? controller.error() : "Die Bestätigung der Lüftervorgaben fehlt.";
            break;
        }
        if (test) {
            // The tachometers were queried before the command. Report the
            // last known PWM at that time and the subsequent exchange separately.
            readings.append(QJsonObject{{"ms",tick},{"fans",sample.value("fans")},
                {"fan1_us",rpm.fan1Us},{"fan2_us",rpm.fan2Us},{"cache_ms",KTC_CACHE_MS},
                {"mode",running?"program":"mainboard"},{"pwm_us",previousPwmUs},
                {"pwm1",confirmed?QJsonValue(confirmed->fan1):board["pwm1"]},
                {"pwm2",confirmed?QJsonValue(confirmed->fan2):board["pwm2"]},
                {"requested",pwm(command)},{"request_us",requestUs},
                {"confirmed",pwm(ack)},{"confirmed_us",confirmedUs}});
            previousPwmUs=confirmedUs;
        }
        requested=command;
        confirmed=ack;
        if (!minimum) minimum=ack;
        minimum->fan1=std::min(minimum->fan1,ack->fan1);
        minimum->fan2=std::min(minimum->fan2,ack->fan2);
        lastSample=sampledAt;
        ++cycles;
        const auto delay=std::min(duration,tick+defaultIntervalMs)-elapsed.elapsed();
        if (delay>0) QThread::msleep(static_cast<unsigned long>(delay));
    }
    // An overslept final tick can skip the loop's normal freshness check.
    // A successful CHECK after watchdog expiry does not validate the run.
    const bool freshEnd=timely(lastSample,sample_clock::bootMs());
    const bool returned=session.stop();
    const auto end=elapsed.elapsed();
    auto after=session.lastProbe();
    if (after.isEmpty()) after=fanControlStatus(true);
    const bool boardConfirmed=confirmedMainboard(after);
    const bool started=session.hadControl();
    const bool interrupted=stop.load();
    if (error.isEmpty()) {
        if (interrupted) error="Lüftersteuerung abgebrochen.";
        else if (!returned) error=session.message();
        else if (started && (!freshEnd || !session.stoppedByOwner()))
            error="Die Lüftersteuerung war bis zum Ende des Laufs nicht durchgehend bestätigt.";
    }
    const bool ok=started && returned && error.isEmpty() && boardConfirmed;
    if (!boardConfirmed && !error.contains("Rückgabe")) {
        if (!error.isEmpty()) error+=' ';
        error+="Rückgabe an das Mainboard unbestätigt. Status prüfen.";
    }
    if (error.isEmpty()) error=started ? "Steuerung beendet. Mainboard bestätigt." : "Keine Übernahme.";
    return {{"ok",ok},{"message",error},{"started",started},{"mainboard_confirmed",boardConfirmed},
            {"interrupted",interrupted},{"elapsed_ms",end},{"cycles",cycles},
            {"last_requested",pwm(requested)},{"last_confirmed",pwm(confirmed)},{"min_confirmed",pwm(minimum)},
            {"before",before["control"]},{"after",after},{"samples",readings}};
}
}
