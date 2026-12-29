#include "monitor.hpp"
#include "language.hpp"
#include "quality.hpp"
#include "powertelemetry.hpp"
#include "boardprobe.hpp"
#include "autostart.hpp"
#include "monitor_gate.hpp"
#include "telemetry.hpp"
#include "fanclient.hpp"
#include <utility>
#include "sensors.hpp"
#include "fans.hpp"
#include <QElapsedTimer>
#include <QPainter>
#include <QPainterPath>
#include <algorithm>
#include <cmath>
#include <optional>

namespace ktc {
namespace {
constexpr auto graphSeconds=120;
constexpr int twoMinuteBuffer = graphSeconds*millisecondsPerSecond/defaultIntervalMs;
constexpr int staleMs = 3*defaultIntervalMs;
constexpr double mhzPerGHz=1000.;
constexpr double maxClockGHz=6.;
const QColor cpu("#ffb573"),gpu("#58e0c0"),frequency("#89bdff");
qint64 probeBootMs(const QJsonObject &status) {
    const auto bootUs=status.value("boot_us").toInteger(-1);
    return bootUs>0 ? bootUs/usPerMs : -1;
}
QString withStatus(const QString &failure,const QJsonObject &status) {
    const auto message=status["mode"]=="mainboard" && !confirmedMainboard(status)
        ? ui::tr("Keine aktuelle Bestätigung des Mainboardbetriebs.","No current confirmation of firmware control.")
        : status["message"].toString();
    if (failure.isEmpty()) return message;
    if (failure.contains(message) || (status["mode"]=="recovery" && failure.contains("Rückgabe")))
        return failure;
    return failure+' '+message;
}
}
void Monitor::acknowledgeSample(qint64 sampledBootMs) {
    const auto now=detail::MonitorGate::bootMs();
    guiAckMs=fan_limits::timely(sampledBootMs,now) ? now : -1;
}
void Monitor::requestGuiAck(quint64 token) {
    // The QThread object lives on the GUI thread. During a blocking START
    // the worker cannot deliver another sample. A single queued round trip
    // proves responsiveness without refreshing any hardware or command time.
    QMetaObject::invokeMethod(this,[this,token] {
        std::scoped_lock guard(controlLock);
        if (phase==Phase::Sent && requested && requested->token==token && !requested->withdrawn)
            guiAckMs=detail::MonitorGate::bootMs();
    },Qt::QueuedConnection);
}
bool Monitor::stopPending() {
    std::scoped_lock guard(controlLock);
    return requested && (!requested->enable || requested->withdrawn);
}
std::shared_ptr<const QLockFile> Monitor::pinCooling(quint64 owner) {
    std::scoped_lock guard(controlLock);
    if (!owner || owner!=lastToken || phase!=Phase::Running || isInterruptionRequested()) return {};
    return runningGate.lock();
}
bool Monitor::overlay(quint64 owner,quint64 rule,const std::optional<curve::Curve> &settings) {
    if (!owner || !rule || (settings && !curve::valid(*settings))) return false;
    std::scoped_lock guard(controlLock);
    if (phase!=Phase::Running || lastToken!=owner || isInterruptionRequested()) return false;
    if (settings) {
        if (temporary || settings->layout!=baseline.layout) return false;
        temporary=Overlay{rule,*settings};
    } else {
        if (!temporary || rule!=temporary->rule) return false;
        restoreRule=rule;
        temporary.reset();
    }
    return true;
}
void Monitor::withdrawLogin() {
    std::scoped_lock guard(controlLock);
    loginBlocked=true;
    if (requested && requested->enable && requested->origin==Origin::Login)
        requested->withdrawn=true;
}
bool Monitor::selectControl(bool enable,const curve::Curve &settings,quint64 token,qint64 requestedBootMs,
                            Origin origin,LoginPermit permit) {
    if (enable && !curve::valid(settings)) return false;
    if (enable && origin==Origin::Login && !permit) {
        // Direct callers without a preflight must pin consent upon submission.
        const auto approval=loginFans(std::nullopt,{},&permit);
        if (!permit || approval["curve"]!=curve::toJson(settings)) return false;
    }
    std::unique_lock guard(controlLock);
    if (token<=lastToken) return false;
    if (enable) {
        if (phase!=Phase::Ready || (origin==Origin::Login && loginBlocked)) return false;
        phase=Phase::Starting;
    } else if (phase==Phase::Starting || phase==Phase::Sent) {
        if (requested->withdrawal) return false;
        requested->withdrawn=true;
        requested->withdrawal=lastToken=token;
        return true;
    } else {
        if (phase!=Phase::Running) return false;
        phase=Phase::Stopping;
    }
    loginBlocked=true;
    lastToken=token;
    requested=Request{enable,settings,token,requestedBootMs,origin,std::move(permit)};
    guard.unlock();
    commandReady.notify_one();
    return true;
}
bool Monitor::advanceStart(const Request &request,Phase expected,Phase next,
                           const QJsonObject &status,qint64 sampledBootMs,fan_limits::RpmTimes rpm) {
    // Order dispatch and final acceptance with both CLI revocation and local
    // withdrawal. Always drop both guards before the next device operation.
    std::optional<LoginGuard> approval;
    if (request.origin==Origin::Login) {
        approval.emplace(request.permit,curve::toJson(request.settings));
        if (!approval->valid()) return false;
    }
    std::scoped_lock guard(controlLock);
    const auto ack=guiAckMs.load();
    const auto now=detail::MonitorGate::bootMs();
    if (isInterruptionRequested() || !confirmedMainboard(status) ||
        !fan_limits::timely(ack,now) || !fan_limits::timely(sampledBootMs,now) ||
        !fan_limits::timely(request.requestedAtMs,now)) return false;
    // Check the cache-adjusted age after all preflight I/O and immediately
    // before dispatch. START itself verifies fresh RPM for the acknowledgement.
    if (next==Phase::Sent && !rpm.current(monotonicUs())) return false;
    if (phase!=expected || !requested || requested->token!=request.token || requested->withdrawn)
        return false;
    phase=next;
    if (next==Phase::Running) {
        baseline=request.settings;
        temporary.reset();
        restoreRule=0;
        requested.reset();
    }
    return true;
}
void Monitor::run() {
    // Destruction order keeps the gate held through the final device close.
    detail::MonitorGate gate;
    FanSession session;
    curve::Controller evaluator;
    std::optional<curve::PowerSample> power;
    curve::Curve selected{};
    QJsonObject capabilities;
    QString failure;
    Telemetry collector;
    collector.pollProfile();
    collector.prefetchBoard(0,true);
    qint64 dropped=0, lost=0, deferredJournalLoss=0;
    constexpr qsizetype maxDeferred=48;
    QJsonArray deferred;
    Sensors sensors(std::chrono::milliseconds(defaultIntervalMs),Sensors::Mode::Observe);
    QElapsedTimer elapsed;
    elapsed.start();
    qint64 due=0,lastStatus=0;
    bool expired=false;
    bool first=true, rescan=false;
    auto healthyDriver=[&] {
        const auto driver=capabilities.value("driver").toObject();
        return driver.value("active").toBool() && driver.value("other_modules").toArray().isEmpty();
    };
    while (!isInterruptionRequested()) {
        if (rescan) sensors.refreshHwmon();
        const auto profile=collector.pollProfile(rescan);
        const auto now=elapsed.elapsed();
        const auto sampledBootMs=detail::MonitorGate::bootMs();
        const auto begin=monotonicUs();
        qint64 requestedAt=0,confirmedAt=0;
        std::optional<curve::Duty> desired;
        const bool waitForGpu=session.active() || externalCooling.load(std::memory_order_relaxed);
        auto data=makeSample(sensors.read(waitForGpu),profile,now);
        auto caps=collector.readBoard(data,first?detail::BoardProbe::primeBudgetMs:session.active()?Telemetry::leadMs:0);
        first=false;
        if (!caps.isEmpty()) {
            capabilities=std::move(caps);
            emit cooling(capabilities);
            due=elapsed.elapsed()+profileRefreshMs;
        }
        const auto reading=collector.boardStatus();
        const auto stamp=reading.value("mono_us").toInteger();
        if (!session.active() && stamp>lastStatus) {
            lastStatus=stamp;
            expired=false;
            if (gate.releaseIfReturned(reading)) failure.clear();
            const bool board=!gate.held() && confirmedMainboard(reading);
            if (board) {
                std::scoped_lock guard(controlLock);
                if (phase==Phase::Verifying) phase=Phase::Ready;
            }
            emit backend(board && healthyDriver(),false,withStatus(failure,reading),board,
                         reading["quiet_supported"].toBool(),0,probeBootMs(reading));
        }
        if (isInterruptionRequested()) break;
        std::optional<Request> change;
        quint64 ownerToken=0,ruleToken=0,restored=0;
        {
            std::scoped_lock guard(controlLock);
            change=requested;
            if (phase==Phase::Running) {
                ownerToken=lastToken;
                ruleToken=temporary ? temporary->rule : 0;
                restored=std::exchange(restoreRule,0);
                // Keep the controller's slew limits and the driver's layout.
                selected=temporary ? temporary->settings : baseline;
            }
        }
        const auto reply=change ? change->token : quint64{0};
        bool handoff=change.has_value();
        const auto feedbackCurrent=[&] {
            // Read the acknowledgement first. Concurrent GUI delivery must
            // never look like a timestamp from the future.
            const auto ack=guiAckMs.load();
            const auto boot=detail::MonitorGate::bootMs();
            return fan_limits::timely(ack,boot) && fan_limits::timely(sampledBootMs,boot);
        };
        const bool starting=change && change->enable && !session.active();
        if (change) {
            failure.clear();
            power.reset();
            if (starting) {
                selected=change->settings;
                evaluator.reset();
                if (!stopPending()) capabilities=fans({"control"});
            } else if (!change->enable) {
                if (session.active() && !session.stop()) failure=session.message();
                evaluator.reset();
            }
        }
        qint64 commandBootMs=-1;
        if (starting || session.active()) {
            const auto rpm=fan_limits::RpmTimes::fromSample(data);
            const auto duty=evaluator.update(selected,data,elapsed.elapsed(),power,
                                             power ? monotonicUs() : -1);
            const bool healthy=healthyDriver();
            const bool stopping=stopPending();
            const bool current=feedbackCurrent() && rpm.current(monotonicUs());
            if (!duty || !current || !healthy || isInterruptionRequested() || stopping) {
                const bool released=!session.active() || session.stop();
                if (!duty) failure=evaluator.error();
                else if (!current) failure=ui::tr("Die Rückmeldung der Oberfläche oder Sensoren ist zu alt.","UI or sensor feedback is too old.");
                else if (!healthy) failure=ui::tr("Der Lüftertreiber ist nicht mehr exklusiv verfügbar.","Fan driver no longer exclusively available.");
                else if (isInterruptionRequested()) failure=ui::tr("Die Anwendung wird geschlossen.","Application closing.");
                else failure=ui::tr("Die Rückgabe an das Mainboard wurde angefordert.","Handback to firmware requested.");
                if (!released) failure+=' '+session.message();
            } else if (starting) {
                const auto info=capabilities["control"].toObject();
                if (!info["available"].toBool()) failure=info["message"].toString(ui::tr("Keine Freigabe vom Treiber.","Driver permission missing."));
                else if (!confirmedMainboard(info) || !capabilities.value("ok").toBool())
                    failure=ui::tr("Keine Übernahme. Der Treiber bestätigt den Mainboardbetrieb nicht.","No takeover. Driver did not confirm firmware control.");
                else if ((failure=gate.acquire(change->requestedAtMs)).isEmpty()) {
                    if (isInterruptionRequested()) failure=ui::tr("Die Anwendung wird geschlossen.","Application closing.");
                    else {
                        const auto cancelled=[&] {
                            return isInterruptionRequested() || stopPending() ||
                                   !feedbackCurrent() || !confirmedMainboard(info);
                        };
                        const auto commit=[&] {
                            if (!advanceStart(*change,Phase::Starting,Phase::Sent,info,sampledBootMs,rpm))
                                return false;
                            requestGuiAck(change->token);
                            // The next operation is the ioctl. A cancelled
                            // preflight has no transmitted target or timestamp.
                            desired=fan_limits::fullDuty;
                            requestedAt=monotonicUs();
                            commandBootMs=detail::MonitorGate::bootMs();
                            return true;
                        };
                        if (!session.start(selected.layout,change->requestedAtMs,cancelled,commit))
                            failure=session.message();
                        else confirmedAt=monotonicUs();
                    }
                }
            } else {
                desired=*duty;
                requestedAt=monotonicUs();
                commandBootMs=detail::MonitorGate::bootMs();
                if (!session.update(*duty)) failure=session.message();
                else confirmedAt=monotonicUs();
            }
            if (session.active() && (!feedbackCurrent() ||
                    !evaluator.acknowledge(session.confirmed(),elapsed.elapsed(),session.quietEcC()))) {
                failure=evaluator.error().isEmpty() ? ui::tr("Die Rückmeldung der Oberfläche oder Sensoren ist zu alt.","UI or sensor feedback is too old.")
                                                    : evaluator.error();
                if (!session.stop()) failure+=' '+session.message();
            }
            if (starting && session.active() && !advanceStart(*change,Phase::Sent,Phase::Running,
                                                              capabilities["control"].toObject(),sampledBootMs,rpm)) {
                failure=ui::tr("Die Freigabe ist nicht mehr aktuell. Rückgabe an das Mainboard angefordert.","Permission expired. Handback to firmware requested.");
                if (!session.stop()) failure+=' '+session.message();
            }
            if (!session.active()) handoff=true;
        }
        if (const auto confirmed=session.confirmed()) {
            auto message=QString(ui::tr("Programm aktiv   ·   Bestätigte Vorgaben %1 % und %2 %","Application active   ·   Confirmed targets %1 % and %2 %"))
                .arg(confirmed->fan1).arg(confirmed->fan2);
            if (ruleToken) message+=ui::tr("   ·   Anwendungsprofil","   ·   Application profile");
            if (selected.predictive) {
                const auto extra=evaluator.powerExtra();
                if (!extra) message+=ui::tr("   ·   Nur Temperatur, Wattwerte fehlen","   ·   Temperature only, no power readings");
                else if (*extra) message+=QString(ui::tr("   ·   Kurve +%1 Prozentpunkt%2 (max. %3 %)","   ·   Curve +%1 percentage point%2 (max. %3 %)"))
                    .arg(*extra).arg(*extra==1 ? "" : ui::tr("e","s")).arg(curve::maxDuty);
                else message+=ui::tr("   ·   Temperaturkurve ohne Zuschlag","   ·   Base temperature curve");
            }
            if (starting) {
                std::scoped_lock guard(controlLock);
                if (phase==Phase::Running) runningGate=gate.pin();
            }
            emit backend(false,true,message,false,capabilities["control"].toObject()["quiet_supported"].toBool(),
                         reply,commandBootMs);
            if (ownerToken && (ruleToken || restored)) emit curveConfirmed(ownerToken,ruleToken,restored);
        } else if (handoff) {
            auto status=session.lastProbe();
            if (status.value("mono_us").toInteger()<begin)
                status=fanControlStatus(true,Capabilities::Read);
            collector.handoff(status);
            lastStatus=status.value("mono_us").toInteger();
            expired=false;
            if (gate.held() && !gate.releaseIfReturned(status)) gate.requireFreshCheck();
            const auto message=withStatus(failure,status);
            const bool board=!gate.held() && confirmedMainboard(status);
            std::optional<Request> completed;
            {
                std::scoped_lock guard(controlLock);
                completed=std::exchange(requested,std::nullopt);
                phase=board ? Phase::Ready : Phase::Verifying;
            }
            const auto report=[&](quint64 token) {
                emit backend(board && healthyDriver(),false,message,board,
                             status["quiet_supported"].toBool(),token,probeBootMs(status));
            };
            report(completed ? completed->token : reply);
            if (completed && completed->withdrawal) report(completed->withdrawal);
        }
        if (handoff) refresh=true;
        collector.loginProbe(checkingLogin.load());
        const bool pairExpected=session.active() && selected.predictive && curve::rawGpuPower(data).has_value();
        collector.complete(data,begin,desired,session.confirmed(),requestedAt,confirmedAt);
        power=pairExpected ? curve::completedPower(data) : std::nullopt;
        if (!session.active() && !expired && lastStatus>0 && data.value("quality")["fan_mode"]["state"]=="stale") {
            emit backend(false,false,ui::tr("Keine aktuelle Bestätigung der Lüftersteuerung.","No recent fan control confirmation."),false,false,0,
                         detail::MonitorGate::bootMs());
            // Emit once. Restore only on a new CHECK, never by rereading GET.
            expired=true;
        }
        // Never accumulate unbounded queued samples while a modal UI is blocked.
        if (!deliveryPending.exchange(true)) {
            if (dropped) {
                for (const auto &entry:data.value("events").toArray()) deferred.append(entry);
                deferred.append(eventAt(data,"overflow","monitor",
                    QString(ui::tr("%1 ausgelassene Aktualisierungen, %2 verlorene Ereignisse.","%1 updates skipped, %2 events lost.")).arg(dropped).arg(lost+deferredJournalLoss)));
                data["events"]=deferred;
                deferred={};
                data["gui_events_lost"]=lost;
                data["deferred_journal_dropped"]=std::exchange(deferredJournalLoss,0);
                lost=0;
                data["skipped_gui"]=dropped;
                dropped=0;
            }
            // The GUI removes this private envelope before retaining or exporting the sample.
            auto readers=sensors.readerHealth();
            readers["board"]=collector.boardReaderHealth();
            data["_readers"]=readers;
            emit sample(data,sampledBootMs);
        } else {
            ++dropped;
            for (const auto &entry:data.value("events").toArray()) {
                if (deferred.size()>=maxDeferred) {deferred.removeFirst();++lost;}
                deferred.append(entry);
            }
            deferredJournalLoss+=data.value("journal_dropped").toInteger();
        }
        // Wake for a command instead of spending up to one complete polling
        // interval on queueing. Preserve the normal lead for the RPM reader.
        auto next=now+defaultIntervalMs;
        const auto untilLead=next-Telemetry::leadMs-elapsed.elapsed();
        if (untilLead>0) {
            std::unique_lock guard(controlLock);
            if (commandReady.wait_for(guard,std::chrono::milliseconds(untilLead),
                                      [this]{return requested.has_value();}))
                next=std::min(next,elapsed.elapsed()+Telemetry::leadMs);
        }
        if (isInterruptionRequested()) break;
        rescan=refresh.exchange(false);
        const auto lead=std::max<qint64>(0,next-elapsed.elapsed());
        collector.prefetchBoard(lead*usPerMs,rescan || elapsed.elapsed()+lead>=due,rescan);
        const auto remaining=next-elapsed.elapsed();
        if (remaining>0) msleep(static_cast<unsigned long>(remaining));
    }
    std::optional<Request> abandoned;
    {
        std::scoped_lock guard(controlLock);
        phase=Phase::Closed;
        abandoned=std::exchange(requested,std::nullopt);
    }
    // A successful earlier handoff may be older than the probe lifetime.
    // Only the outstanding gate requires a final confirmation.
    QString result;
    if (session.active()) {
        const bool released=session.stop();
        const auto status=session.lastProbe();
        const bool confirmed=gate.releaseIfReturned(status);
        if (!confirmed) result=withStatus({},status);
        else if (!released) result=session.message();
    } else if (gate.held()) {
        const auto status=fanControlStatus(true,Capabilities::Read,StatusAccess::Background);
        if (!gate.releaseIfReturned(status)) result=withStatus(failure,status);
    }
    if (gate.held()) result=ui::tr("Die Rückgabe an das Mainboard wurde nicht bestätigt. ","Handback to firmware not confirmed. ")+result;
    {
        std::scoped_lock guard(controlLock);
        finalError=std::move(result);
    }
    if (abandoned) {
        const auto status=session.lastProbe();
        const auto board=!gate.held() && confirmedMainboard(status);
        const auto notify=[&](quint64 token) {
            emit backend(false,false,withStatus(ui::tr("Die Anwendung wird geschlossen.","Application closing."),status),board,false,
                         token,detail::MonitorGate::bootMs());
        };
        notify(abandoned->token);
        if (abandoned->withdrawal) notify(abandoned->withdrawal);
    }
}
Graph::Graph(QWidget *parent):QWidget(parent) {
    setMinimumHeight(185);
    setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);
    setToolTip(ui::tr("Orange zeigt den aktuellen AMD-Regelwert Tctl ohne Glättung. Die Achse wächst auf zwei Minuten. Lücken zeigen fehlende Messwerte.","Orange shows AMD Tctl without smoothing. The chart expands to two minutes. Gaps indicate missing samples."));
}
void Graph::push(const QJsonObject &sample) {
    const auto number=[&sample](const QString &key)->std::optional<double>{
        const auto value=sample.value(key);
        return value.isDouble() && quality::usable(sample,key) ? std::optional(value.toDouble()) : std::nullopt;
    };
    const auto stamp=sample.value("elapsed_ms").toInteger(-1);
    if (stamp<0) return;
    if (!history.empty() && stamp<history.back().stamp) history.clear();
    if (!history.empty() && stamp==history.back().stamp) history.pop_back();
    history.push_back({stamp,number("cpu_c"),number("gpu_c"),number("cpu_mhz")});
    // Delayed samples can span more than two minutes even below the point cap.
    while (history.size()>twoMinuteBuffer+1 || stamp-history.front().stamp>graphSeconds*millisecondsPerSecond)
        history.pop_front();
    update();
}
void Graph::paintEvent(QPaintEvent *) {
    if (history.empty()) return;
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const auto last=history.back().stamp;
    const auto age=last-history.front().stamp;
    constexpr int scales[]={12,24,60,graphSeconds};
    double span=graphSeconds;
    for (const int scale:scales) if (age<scale*millisecondsPerSecond) {span=scale;break;}
    constexpr double left=70, pad=12, labelHeight=22;
    const auto right=width()-pad;
    const double axisBottom=height()-34;
    const auto split=axisBottom*.58;
    if (right<=left) return;
    const auto xAt=[&](double seconds){return right-seconds*(right-left)/span;};
    auto f=font();
    f.setPixelSize(12);
    p.setFont(f);
    const QColor muted("#9fb7c5"),grid("#2b434f");
    auto axes=[&](double top,double bottom,int low,int high,const QString &suffix) {
        constexpr int bands=2;
        for (int i=0;i<=bands;++i) {
            const auto y=top+(bottom-top)*i/bands;
            p.setPen(grid);
            p.drawLine(QPointF(left,y),QPointF(right,y));
            p.setPen(muted);
            p.drawText(QRectF(0,y-labelHeight/2,left-pad,labelHeight), Qt::AlignRight|Qt::AlignVCenter,
                       QString::number(high-(high-low)*i/bands)+suffix);
        }
    };
    auto curve=[&](std::optional<double> Point::*field, const QColor &color,double top,double bottom,
                   double low,double high) {
        QPainterPath path;
        qint64 previous=-staleMs;
        bool live=false;
        for (const auto &s:history) {
            const auto &v=s.*field;
            const auto t=s.stamp;
            if (!v) {live=false;continue;}
            const auto x=xAt(double(last-t)/millisecondsPerSecond);
            const auto y=bottom-(*v-low)*(bottom-top)/(high-low);
            if (live && t-previous<=staleMs) path.lineTo(x,y);
            else path.moveTo(x,y);
            live=true;
            previous=t;
        }
        p.setPen(QPen(color,2.4,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
        p.drawPath(path);
        if (live) {
            p.setPen(Qt::NoPen);
            p.setBrush(color);
            p.drawEllipse(path.currentPosition(),3,3);
            p.setBrush(Qt::NoBrush);
        }
    };
    int lowC=60,highC=100;
    constexpr int tick=10;
    for (const auto &s:history) {
        for (const auto &temperature:{s.cpuC,s.gpuC}) {
            if (!temperature) continue;
            const double v=*temperature;
            lowC=std::min(lowC,static_cast<int>(std::floor(v/tick))*tick);
            highC=std::max(highC,static_cast<int>(std::ceil(v/tick))*tick);
        }
    }
    axes(pad,split,lowC,highC," °C");
    curve(&Point::cpuC,cpu,pad,split,lowC,highC);
    curve(&Point::gpuC,gpu,pad,split,lowC,highC);
    const auto secondTop=split+30;
    axes(secondTop,axisBottom,0,maxClockGHz," GHz");
    curve(&Point::mhz,frequency,secondTop,axisBottom,0,maxClockGHz*mhzPerGHz);
    p.setPen(muted);
    constexpr int ticks=4;
    constexpr double tag=52;
    for (int i=0;i<=ticks;++i) {
        const int seconds=int(span*i/ticks);
        const double x=std::clamp(xAt(seconds),tag/2,width()-tag/2);
        p.drawText(QRectF(x-tag/2,height()-labelHeight,tag,labelHeight),Qt::AlignCenter,
                   seconds ? QString("−%1 s").arg(seconds) : QString(ui::tr("jetzt","now")));
    }
}
}
