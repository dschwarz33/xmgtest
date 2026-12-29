#include "view_choices.hpp"
#include "quality.hpp"
#include "language.hpp"
#include "logview.hpp"
#include "diagnosis.hpp"
#include "net_view.hpp"
#include <QSlider>
#include <QScrollArea>
#include <QDialog>
#include "benchview.hpp"
#include "runview.hpp"
#include "healthview.hpp"
#include "compareview.hpp"
#include "timeline.hpp"
#include "stutter.hpp"
#include <QApplication>
#include <QCloseEvent>
#include <QCheckBox>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QSignalBlocker>
#include <QProcess>
#include <QPushButton>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrentRun>
#include <algorithm>
#include <memory>
#include <limits>
#include <utility>

namespace ktc {
namespace {
// Shared initial size in logical pixels for the two standalone diagnostics windows.
const QSize diagnosisWindowSize{980,710};
struct RemoteReading {
    SessionView view;
    sample_clock::Stamp received{};
    qint64 ageMs=-1;
};
qint64 remoteAge(sample_clock::Stamp received,qint64 ageMs) {
    // The remote age can include transport overhead. It is an upper bound
    // on latency, not a local clock offset suitable for suspend detection.
    const auto elapsed=sample_clock::ageUs(received,sample_clock::currentStamp());
    return elapsed>=0 && sessionFresh(ageMs)?ageMs+sample_clock::millis(elapsed):-1;
}
RemoteReading readRemote() {
    // Stamp the reply before it waits in the GUI queue. The snapshot can
    // be newer than the capability response, so never reuse caps.age_ms.
    const auto started=sample_clock::currentStamp();
    auto view=inspectSession();
    const auto received=sample_clock::currentStamp();
    const auto sample=view.response.value("sample").toObject();
    const auto reported=sample.value("session_age_ms").toInteger(sample.contains("session_age_ms")?-1:0);
    const auto local=sessionAgeMs(sample,0);
    if (!sessionFresh(local) || !sessionFresh(reported) ||
        sample_clock::compare(started,received)!=sample_clock::Continuity::Continuous)
        return {std::move(view)};
    return {std::move(view),received,std::max(local,reported)};
}
struct Playback {
    CaptureInfo info;
    Timeline::Prepared series;
    QJsonObject last;
    LogBuffer events;
    EnergyReplay energy;
    netdiag::History network;
    int count=0,dips=0;
    QString gameplay;
};
QLabel *label(QString text,const QString &style="sub") {
    auto l=new QLabel(text);
    l->setObjectName(style);
    l->setTextFormat(Qt::PlainText);
    l->setWordWrap(true);
    return l;
}
QString stateName(QString key) {
    if (key=="valid") return ui::tr("bereit","ready");
    if (key=="error") return ui::tr("Fehler","error");
    if (key=="stale") return ui::tr("veraltet","stale");
    if (key=="unsupported") return ui::tr("nicht unterstützt","unsupported");
    return ui::tr("nicht erreichbar","unavailable");
}
QString reading(QJsonValue v,QString unit) {
    return v.isDouble()?QString::number(v.toInt())+unit:ui::tr("k. A.","n/a");
}
QString fanLine(const QJsonObject &s,int channel) {
    const auto n=QString::number(channel);
    const auto key="ktc_xmg fan"+n;
    const auto q=s["quality"].toObject();
    const auto rpm=quality::usable(s,"fans."+key) ? s["fans"].toObject().value(key) : QJsonValue();
    const auto validPercent=[&](const QString &field) {
        return quality::usable(s,field) ? s.value(field) : QJsonValue();
    };
    const auto req=validPercent("fan_request"+n+"_pct");
    const auto ack=validPercent("fan_readback"+n+"_pct");
    auto age=[&](const QString &field) {
        auto ms=q.value(field).toObject().value("age_ms").toInteger(-1);
        return ms<0?ui::tr("k. A.","n/a"):QString::number(ms)+" ms";
    };
    return ui::tr("Lüfter %1     Soll %2     Gelesen %3 (%4)     %5 (%6)","Fan %1     Target %2     Readback %3 (%4)     %5 (%6)")
        .arg(n,reading(req," %"),reading(ack," %"),age("fan_readback"+n+"_pct"),
             reading(rpm,ui::tr(" U/min"," rpm")),age("fans."+key));
}
}

Diagnosis::Diagnosis(bool offline,const std::function<void()> &openRun) {
    auto layout=new QVBoxLayout(this);
    layout->setContentsMargins(2,10,2,0);
    layout->setSpacing(8);
    auto top=new QHBoxLayout;
    top->addWidget(notes_=label(offline?ui::tr("Aufnahme wird geprüft …","Checking recording …"):ui::tr("Warte auf Messwerte …","Waiting for readings …"),"heading"),1);
    notes_->setMinimumWidth(215);
    if (!offline) {
        auto replayButton=new QPushButton(ui::tr("Wiedergabe …","Replay …"));
        connect(replayButton,&QPushButton::clicked,this,[this]{
            auto path=QFileDialog::getOpenFileName(this,ui::tr("Messreihe öffnen","Open recording"),QDir::homePath(),ui::tr("Messreihe (*.jsonl)","Recording (*.jsonl)"));
            if (path.isEmpty()) return;
            // A top-level replay in this process would keep the D-Bus
            // activation target alive after its monitor has shut down.
            if (!QProcess::startDetached(QCoreApplication::applicationFilePath(),{"--replay",path}))
                state_->setText(ui::tr("Die Wiedergabe konnte nicht gestartet werden.","Could not start replay."));
        });
        top->addWidget(replayButton);
    } else {
        setWindowTitle(ui::tr("XMG Thermik · Wiedergabe","XMG Thermik · Replay"));
        resize(diagnosisWindowSize);
        layout->setContentsMargins(20,16,20,16);
    }
    if (!offline) {
        auto run=new QPushButton(ui::tr("Messlauf …","Run …"));
        connect(run,&QPushButton::clicked,this,[this,openRun] {
            if (openRun) {openRun();return;}
            auto *dialog=new RunView(this);
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            dialog->show();
        });
        top->addWidget(run);
    }
    auto compare=new QPushButton(ui::tr("Sitzungen …","Sessions …"));
    connect(compare,&QPushButton::clicked,this,[this] {
        auto *dialog=new CompareView(this,path_);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->show();
    });
    top->addWidget(compare);
    if (offline) {
        auto *networkButton=new QPushButton(ui::tr("Netzwerk …","Network …"));
        auto *networkDialog=new QDialog(this);
        networkDialog->setWindowTitle(ui::tr("Netzwerkdiagnose","Network diagnostics"));
        auto *box=new QVBoxLayout(networkDialog);
        network_=new netdiag::NetworkView(networkDialog);
        network_->setReplay(true);
        networkDialog->resize(diagnosisWindowSize);
        auto *scroll=new QScrollArea;
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidget(network_);
        box->addWidget(scroll);
        networkCursor_=new QSlider(Qt::Horizontal,networkDialog);
        networkCursor_->setAccessibleName(ui::tr("Zeitpunkt","Point in time"));
        networkCursor_->setEnabled(false);
        box->addWidget(networkCursor_);
        connect(networkCursor_,&QSlider::valueChanged,this,[this](int i) {
            network_->replayRange(networkHistory_.range(i));
        });
        connect(networkButton,&QPushButton::clicked,networkDialog,[networkDialog] {
            networkDialog->show();networkDialog->raise();networkDialog->activateWindow();
        });
        top->addWidget(networkButton);
        auto bench=new QPushButton(ui::tr("Kühlvergleich …","Cooling comparison …"));
        connect(bench,&QPushButton::clicked,this,[this]{
            auto dialog=new BenchmarkDialog(this);
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            dialog->show();
        });
        auto *energyButton=new QPushButton(ui::tr("Energie …","Energy …"));
        connect(energyButton,&QPushButton::clicked,this,[this] {energyReplay_.show(this);});
        top->addWidget(energyButton);
        auto *details=new QPushButton(ui::tr("System …","System …"));
        connect(details,&QPushButton::clicked,this,[this] {
            if (!health_) setHealthView(new HealthView(this));
            health_->show();
            health_->raise();
        });
        top->addWidget(bench);
        top->addWidget(details);
    }
    layout->addLayout(top);
    layout->addWidget(source_=label(""));
    layout->addWidget(plot_=new Timeline,1);
    layout->addWidget(fans_=label(""));
    // One status line and one readback per channel stay visible on tab changes.
    fans_->setMinimumHeight(3*fans_->fontMetrics().lineSpacing());
    fans_->setToolTip(ui::tr("Alter bei Aufnahme seit dem letzten Lesezugriff. Der Treiber puffert Drehzahlen bis zu einer Sekunde. Die Programmvorgabe bleibt bei Mainboardautomatik leer.","Age since last read at capture time. The driver caches fan speeds for up to one second. No program target in motherboard mode."));
    layout->addWidget(events_=new LogView,1);
    state_=label("");
    if (!offline) {
        host_=hostInfo();
        auto controls=new QHBoxLayout;
        auto window=[&](QString title,int limit,int value) {
            auto box=new QSpinBox;
            box->setRange(0,limit);
            box->setValue(value);
            box->setSuffix(" s");
            controls->addWidget(label(title));
            controls->addWidget(box);
            return box;
        };
        before_=window(ui::tr("Vorlauf","Before"),maxBeforeS,defaultBeforeS);
        after_=window(ui::tr("Nachlauf","After"),maxAfterS,defaultAfterS);
        before_->setObjectName("traceBefore");
        after_->setObjectName("traceAfter");
        controls->addStretch();
        controls->addWidget(mark_=new QPushButton(ui::tr("Vorfall markieren","Mark incident")));
        mark_->setObjectName("record");
        controls->addWidget(export_=new QPushButton(ui::tr("Speichern …","Save …")));
        controls->addWidget(drop_=new QPushButton(ui::tr("Verwerfen","Discard")));
        connect(mark_,&QPushButton::clicked,this,[this]{
            if (!mark(before_->value(),after_->value())) state_->setText(ui::tr("Frische Messwerte fehlen oder es gibt bereits einen Vorfall.","No fresh readings or an existing incident."));
        });
        connect(export_,&QPushButton::clicked,this,&Diagnosis::save);
        connect(drop_,&QPushButton::clicked,this,[this]{
            if (closing_ || busy() || !unsaved()) return;
            deciding_=true;
            buttons();
            const auto answer=QMessageBox::question(this,ui::tr("Vorfall verwerfen","Discard incident"),ui::tr("Die markierte Aufnahme verwerfen?","Discard the marked recording?"),
                                                  QMessageBox::Yes|QMessageBox::Cancel,QMessageBox::Cancel);
            deciding_=false;
            if (answer!=QMessageBox::Yes || closing_) {buttons();return;}
            ring_.release();
            state_->setText(ui::tr("Vorfall verworfen. Live-Verlauf läuft weiter.","Incident discarded. Live history continues."));
            buttons();
        });
        layout->addLayout(controls);
        auto *automatic=new QHBoxLayout;
        automatic->addWidget(autoClock_=new TraceCheckBox(ui::tr("Takt-Trace starten","Start clock trace")));
        autoClock_->setObjectName("autoClock");
        autoClock_->setToolTip(ui::tr("Zwei aufeinanderfolgende gültige CPU-Messungen unter der Schwelle markieren einmalig einen Vorfall mit Vorlauf und Nachlauf. Erst Speichern schreibt ihn auf die SSD.",
                                     "Two consecutive valid CPU readings below the threshold mark one incident with pre- and post-trigger data. Only Save writes to disk."));
        automatic->addWidget(label(ui::tr("CPU unter","CPU below")));
        automatic->addWidget(threshold_=new QSpinBox);
        threshold_->setObjectName("traceBelowMHz");
        threshold_->setAccessibleName(ui::tr("Taktgrenze","Clock threshold"));
        threshold_->setRange(1,maxCoreMHz);
        threshold_->setSingleStep(trace_limits::stepMHz);
        threshold_->setValue(lowClockMHz);
        threshold_->setSuffix(" MHz");
        ui::ViewChoice::remember(before_,"trace-before");
        ui::ViewChoice::remember(after_,"trace-after");
        ui::ViewChoice::remember(threshold_,"trace-mhz");
        automatic->addSpacing(12);
        automatic->addWidget(state_,1);
        layout->addLayout(automatic);
        connect(autoClock_,&QCheckBox::toggled,this,[this](bool enabled) {
            if (traceAvailable(TraceOrigin::Local)) armTrace(enabled);
            else {
                autoClock_->sync(trace_.active());
                buttons();
            }
        });
        for (auto *box:{threshold_,before_,after_})
            connect(box,&QSpinBox::valueChanged,this,&Diagnosis::reviseTrace);
        expiry_.setTimerType(Qt::PreciseTimer);
        expiry_.setSingleShot(true);
        connect(&expiry_,&QTimer::timeout,this,&Diagnosis::expire);
        endpoint_.history=[this]() -> const IncidentRing * {return closing_?nullptr:&ring_;};
        endpoint_.current=[this]{return sessionFresh(ageMs()) ? recent_ : QJsonObject{};};
        endpoint_.snapshotAge=[this]{return ageMs();};
        endpoint_.traceActive=[this]{return trace_.active();};
        endpoint_.capabilities=[this] {
            auto result=sessionStatus(recent_,ageMs());
            result["host"]=host_;
            result["self"]=self_.report(ring_,result["age_ms"].toInteger(-1));
            result["can_mark"]=result["ready"].toBool() && canMark();
            result["writing"]=writing_;
            result["pending"]=ring_.pending();
            result["trace_active"]=endpoint_.traceActive();
            result["unsaved"]=unsaved();
            if (!closing_ && applicationState) result["app"]=applicationState();
            return result;
        };
        endpoint_.request=[this](int pre,int post){return mark(pre,post);};
        ownsSession_=endpoint_.advertise();
        state_->setText(ownsSession_ ?
            ui::tr("Fünf Minuten im RAM. Auch mit ktc mark erreichbar.","Five minutes in RAM. Also accessible via ktc mark.") :
            ui::tr("Fünf Minuten im RAM. Hier direkt markieren. Der Sitzungsbus fehlt oder ist belegt.","Five minutes in RAM. Mark here. Session bus busy or unavailable."));
        buttons();
    } else layout->addWidget(state_);
}
void Diagnosis::markNetwork() {
    if (mark_ && !mark(before_->value(),after_->value()))
        state_->setText(ui::tr("Frische Messwerte fehlen oder es gibt bereits einen Vorfall.","No fresh readings or an existing incident."));
}
void Diagnosis::setHealthView(HealthView *view) {
    if (health_) health_->removeEventFilter(this);
    health_=view;
    if (!health_) return;
    health_->installEventFilter(this);
    refreshHealth();
}
void Diagnosis::refreshHealth() {
    if (!health_ || !health_->isVisible() || health_->window()->isMinimized()) return;
    const auto age=ageMs();
    health_->refresh(host_,(mark_ || following_) && !sessionFresh(age)?QJsonObject{}:recent_);
    if (mark_) health_->showMonitor(sessionFresh(age)?self_.report(ring_,age,SelfMonitor::Audience::Local):QJsonObject{});
}
bool Diagnosis::eventFilter(QObject *watched,QEvent *event) {
    if (event->type()==QEvent::Show && health_ && watched==health_)
        refreshHealth();
    return QWidget::eventFilter(watched,event);
}
bool Diagnosis::traceAvailable(TraceOrigin origin) const {
    // The console requires a fresh session. The user can always disarm a
    // live trace locally if the stream fails.
    return mark_ && !closing_ && !busy() && !unsaved() &&
        ((origin==TraceOrigin::Local && trace_.active()) || sessionFresh(ageMs()));
}
QJsonObject Diagnosis::traceState() const {
    if (!mark_ || closing_) return {};
    return {{"active",trace_.active()},{"token",traceRevision_},{"available",traceAvailable(TraceOrigin::Console)},
            {"below_mhz",threshold_->value()},{"before_s",before_->value()},{"after_s",after_->value()}};
}
bool Diagnosis::applyTrace(const QString &action,const QString &value) {
    if (!traceAvailable(TraceOrigin::Console)) return false;
    const bool start=action=="trace-start";
    if (trace_.active()==start) return false;
    if (start) {
        const auto request=console::traceSettings(value);
        if (!request || request->revision!=traceRevision_) return false;
        const QSignalBlocker a(threshold_),b(before_),c(after_);
        threshold_->setValue(request->thresholdMHz);
        before_->setValue(request->beforeS);
        after_->setValue(request->afterS);
    } else if (action!="trace-stop" || value!=traceRevision_) return false;
    armTrace(start);
    return true;
}
void Diagnosis::reviseTrace() {
    traceRevision_=console::token();
    autoClock_->sync(trace_.active());
}
void Diagnosis::armTrace(bool enabled) {
    trace_=enabled?Trace{Trace::Phase::Armed,threshold_->value(),before_->value(),after_->value()}:Trace{};
    reviseTrace();
    buttons();
    state_->setText(enabled?ui::tr("Trace aktiv. Zwei Messpunkte unter der Grenze lösen aus. Nur im RAM.",
                                   "Trace armed. Two readings below the threshold trigger a capture in RAM.")
                           :ui::tr("Trace gestoppt. Live-Verlauf läuft weiter.","Trace stopped. Live history continues."));
}
void Diagnosis::observeTrace(bool freshPair) {
    if (!trace_.active()) return;
    // Only post-arm deliveries may form a pair. Stale rows and interrupted
    // streams cannot contribute one half of the next trigger.
    if (closing_ || !sessionFresh(ageMs())) {
        trace_.phase=Trace::Phase::Armed;
        return;
    }
    if (trace_.phase==Trace::Phase::Observing && freshPair && ring_.sustainedLowClock(trace_.belowMHz)) {
        mark(trace_.beforeS,trace_.afterS,MarkSource::LowClock,trace_.belowMHz);
        return;
    }
    trace_.phase=Trace::Phase::Observing;
}
void Diagnosis::setClosing(bool closing) {
    closing_=closing;
    if (mark_) buttons();
}
qint64 Diagnosis::ageMs() const {
    return following_?remoteAge(remoteReceived_,remoteAgeMs_):sessionAgeMs(recent_,sampledBootUs_);
}
bool Diagnosis::canMark() const {
    return !closing_ && !busy() && sessionFresh(ageMs()) && ring_.canMark(monotonicUs());
}
void Diagnosis::finishTail() {
    state_->setText(ring_.interrupted() ? ui::tr("Nachlauf unterbrochen. Teilaufnahme verfügbar.","Post-trigger recording interrupted. Partial recording available.") :
                    ui::tr("Vorfall bereit mit %1 Messpunkten.","Incident ready with %1 samples.").arg(ring_.rows().size()));
}
void Diagnosis::expire() {
    if (!mark_) return;
    // One observation governs both expiry and rearming. A clock crossing
    // between two decisions must never leave a pending tail without a timer.
    const auto age=ageMs();
    const bool fresh=sessionFresh(age);
    const auto remaining=std::chrono::microseconds(ring_.remainingUs(monotonicUs()));
    if (ring_.pending() && (!fresh || remaining<=remaining.zero())) {
        ring_.interrupt();
        finishTail();
    }
    if (!fresh) {
        expiry_.stop();
        refreshHealth();
        renderCurrent();
    } else {
        // Always recompute from the current capture, even on a delayed timeout
        // that belonged to an earlier sample. The last valid ms is inclusive.
        auto delay=std::chrono::milliseconds(maxIntervalMs-age+1);
        if (ring_.pending()) delay=std::min(delay,std::chrono::ceil<std::chrono::milliseconds>(remaining));
        expiry_.start(delay);
    }
    buttons();
}
void Diagnosis::buttons() {
    const bool available=!closing_ && !busy();
    const bool free=available && !unsaved();
    mark_->setEnabled(canMark());
    autoClock_->setEnabled(traceAvailable(TraceOrigin::Local));
    const bool configurable=free && !trace_.active();
    before_->setEnabled(configurable);
    after_->setEnabled(configurable);
    threshold_->setEnabled(configurable);
    export_->setEnabled(available && ring_.ready());
    drop_->setEnabled(available && unsaved());
}
bool Diagnosis::mark(int before,int after,MarkSource source,int belowMHz) {
    const auto now=monotonicUs();
    if (!canMark() || !ring_.mark(before,after,now,source,belowMHz)) {
        expire();
        return false;
    }
    trace_={};
    reviseTrace();
    buttons();
    plot_->mark(now);
    state_->setText(ring_.pending() ? ui::tr("Markiert. Nachlauf bis zu %1 Sekunden.","Marked. Recording for up to %1 seconds.").arg(after) :
                                    ui::tr("Vorfall bereit zum Speichern.","Incident ready to save."));
    const auto marker=ring_.rows().back().value("events").toArray().last().toObject();
    events_->appendMessage(marker["message"].toString(),true);
    expire();
    return true;
}
void Diagnosis::save() {
    if (closing_ || busy() || !ring_.ready()) return;
    deciding_=true;
    buttons();
    const auto base=QDir::homePath()+QDateTime::currentDateTime().toString("'/Vorfall_'yyyyMMdd_HHmmss");
    const auto path=QFileDialog::getSaveFileName(this,ui::tr("Neuen Aufnahmeordner anlegen","Create new recording folder"),base,{},nullptr,QFileDialog::DontConfirmOverwrite);
    deciding_=false;
    if (path.isEmpty() || closing_ || !ring_.ready()) {buttons();return;}
    writing_=true;
    buttons();
    auto job=new QFutureWatcher<QString>(this);
    connect(job,&QFutureWatcher<QString>::finished,this,[this,job,path]{
        const auto error=job->result();
        writing_=false;
        if (error.isEmpty()) ring_.release();
        state_->setText(error.isEmpty() ? ui::tr("Vorfall gespeichert in ","Incident saved to ")+path : error);
        buttons();
        job->deleteLater();
    });
    auto info=host_;
    info["post_complete"]=!ring_.interrupted();
    job->setFuture(QtConcurrent::run([rows=ring_.rows(),info,path]{return saveBundle(rows,info,path);}));
}
void Diagnosis::push(const QJsonObject &s,qint64 sampledBootMs,const QJsonObject &readers) {
    const bool pending=ring_.pending();
    const bool freshPrevious=(pending || trace_.active()) && sessionFresh(ageMs());
    // A delayed delivery can win the event-loop race against the timer.
    if (pending && (!freshPrevious || !ring_.remainingUs(monotonicUs())))
        ring_.interrupt();
    sampledBootUs_=sampledBootMs>0 && sampledBootMs<=std::numeric_limits<qint64>::max()/usPerMs
        ? sampledBootMs*usPerMs : -1;
    if (pending && !sessionFresh(sessionAgeMs(s,sampledBootUs_))) ring_.interrupt();
    ring_.push(s);
    if (mark_) self_.observe(s,readers);
    if (pending && ring_.ready()) finishTail();
    plot_->push(s);
    showCurrent(s);
    events_->appendSample(s);
    observeTrace(freshPrevious);
    expire();
}
void Diagnosis::showCurrent(const QJsonObject &s) {
    recent_=s;
    refreshHealth();
    // The marker endpoint, incident detector, events and plots must keep
    // receiving all samples, including while the live page is hidden.
    if (!mark_ || (isVisible() && !window()->isMinimized())) renderCurrent();
}
void Diagnosis::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    if (mark_ && !recent_.isEmpty() && !window()->isMinimized()) {
        expire();
        if (sessionFresh(ageMs())) renderCurrent();
    }
}
void Diagnosis::renderCurrent() {
    if ((mark_ || following_) && !sessionFresh(ageMs())) {
        notes_->setText(ui::tr("Keine aktuelle Messung","No current reading"));
        notes_->setToolTip({});
        source_->clear();
        source_->setToolTip({});
        fans_->clear();
        return;
    }
    const auto &s=recent_;
    QStringList notes;
    for (const auto &evt:s.value("diagnoses").toArray()) notes.append(evt.toObject().value("message").toString());
    const auto sources=s.value("sources").toObject();
    const auto q=s.value("quality").toObject();
    notes_->setText(notes.isEmpty()?ui::tr("Keine aktuelle Diagnosemeldung","No current diagnostic message"):notes.first());
    notes_->setToolTip(notes.join('\n'));
    source_->setText(ui::tr("Journal %1   ·   AMD %2   ·   CPU-Leistung %3   ·   NVML %4   ·   Intel-Zähler %5","Journal %1   ·   AMD %2   ·   CPU power %3   ·   NVML %4   ·   Intel counters %5")
            .arg(stateName(sources["journal"].toString()),stateName(sources["amd_metrics"].toString()),
                 stateName(sources["powercap"].toString()),stateName(q["gpu_thermal"].toObject()["state"].toString()),
                 stateName(sources["intel_thermal"].toString())));
    source_->setToolTip(s.value("journal_message").toString()+
        ui::tr(" Lücken %1, verworfen %2."," Gaps %1, dropped %2.").arg(s["journal_gaps"].toInteger()).arg(s["journal_dropped"].toInteger()));
    const auto mode=quality::usable(s,"fan_mode") ? s["fan_mode"].toString() : QString();
    const auto owner=mode=="mainboard"?ui::tr("Mainboard","Motherboard"):mode=="program"?ui::tr("Programm","Program"):mode=="external"?ui::tr("Extern","External"):
                    mode=="recovery"?ui::tr("Rückgabe läuft","Handing back"):ui::tr("Unbekannt","Unknown");
    fans_->setText(ui::tr("Lüftersteuerung   %1   ·   Alter beim Abtasten   ·   Drehzahlcache bis 1 s\n","Fan control   %1   ·   Age at sample time   ·   RPM cache up to 1 s\n").arg(owner)+
                   fanLine(s,1)+"\n"+fanLine(s,2));
}
void Diagnosis::follow() {
    if (following_ || mark_) return;
    following_=true;
    network_->setReplay(false);
    network_->setControl(false);
    networkCursor_->hide();
    setWindowTitle(ui::tr("XMG Thermik   ·   Laufende Sitzung","XMG Thermik   ·   Active session"));
    notes_->setText(ui::tr("Verbindung zum laufenden Empfänger …","Connecting to the active receiver …"));
    auto *row=new QHBoxLayout;
    auto *pre=new QSpinBox;
    auto *post=new QSpinBox;
    for (auto *box:{pre,post}) {
        box->setRange(0,box==pre?maxBeforeS:maxAfterS);
        box->setSuffix(" s");
        box->setValue(box==pre?defaultBeforeS:defaultAfterS);
        row->addWidget(label(box==pre?ui::tr("Vorlauf","Before"):ui::tr("Nachlauf","After")));
        row->addWidget(box);
    }
    row->addStretch();
    auto *incident=new ActionButton(ui::tr("Vorfall markieren","Mark incident"));
    incident->setObjectName("record");
    auto *retry=new ActionButton(ui::tr("Speichern wiederholen","Retry save"));
    retry->setObjectName("retryIncident");
    for (auto *box:{pre,post})
        connect(box,&QSpinBox::valueChanged,incident,&ActionButton::invalidatePress);
    incident->setEnabled(false);
    retry->hide();
    row->addWidget(incident);
    row->addWidget(retry);
    static_cast<QVBoxLayout*>(layout())->addLayout(row);
    // Only the GUI thread touches this state. A completed future still owns
    // its slot until the corresponding finished signal is processed.
    struct Remote {
        SessionTarget target;
        // The plot cursor outlives a failed poll. Display validity does not.
        QString session,owner;
        qint64 seq=0;
        sample_clock::Stamp firstReceipt;
        enum class Poll { Idle, Pending, Discard, Publishing };
        Poll poll=Poll::Idle;
        bool submitting=false;
        bool canMark=false,canRetry=false;
    };
    const auto remote=std::make_shared<Remote>();
    auto *gesture=new QTimer(this);
    gesture->setSingleShot(true);
    gesture->setTimerType(Qt::PreciseTimer);
    // The input gesture can outlive both the write and a successful refresh.
    const auto enable=[remote,gesture,incident,retry] {
        const bool free=!gesture->isActive() && !remote->submitting && remote->target.valid();
        incident->setEnabled(free && remote->canMark);
        retry->setEnabled(free && remote->canRetry && !remote->target.incident.isEmpty());
    };
    connect(gesture,&QTimer::timeout,this,enable);
    const auto invalidate=[this,remote,retry,enable](const QString &message) {
        expiry_.stop();
        remote->target={};
        recent_={};
        remoteReceived_={};
        remoteAgeMs_=-1;
        enable();
        retry->hide();
        network_->updateSample({});
        refreshHealth();
        renderCurrent();
        state_->setText(message.isEmpty()?ui::tr("Warte auf aktuelle Messungen …","Waiting for current readings …"):message);
    };
    expiry_.setSingleShot(true);
    expiry_.setTimerType(Qt::PreciseTimer);
    expiry_.setParent(this);
    expiry_.setObjectName("followExpiry");
    connect(&expiry_,&QTimer::timeout,this,[this,invalidate] {
        const auto age=ageMs();
        if (!sessionFresh(age)) invalidate({});
        else expiry_.start(std::chrono::milliseconds(maxIntervalMs-age+1));
    });
    auto *action=new QFutureWatcher<QJsonObject>(this);
    connect(action,&QFutureWatcher<QJsonObject>::finished,this,[this,action,remote]{
        remote->submitting=false;
        events_->appendMessage(action->result()["message"].toString());
    });
    for (auto *button:{incident,retry}) {
        button->onClick([=,this](bool) {
            if (remote->poll==Remote::Poll::Publishing || gesture->isActive() || remote->submitting ||
                !remote->target.valid() || !button->isEnabled()) return;
            if (!sessionFresh(ageMs())) {invalidate({});return;}
            remote->submitting=true;
            if (remote->poll==Remote::Poll::Pending) remote->poll=Remote::Poll::Discard;
            const auto target=std::exchange(remote->target,SessionTarget{});
            const auto send=[target,markNow=button==incident,a=pre->value(),b=post->value()]{
                return markNow?markFor(target,a,b):retryFor(target);
            };
            gesture->start(QApplication::doubleClickInterval());
            enable();
            action->setFuture(QtConcurrent::run(send));
        });
    }
    auto *query=new QFutureWatcher<RemoteReading>(this);
    auto *timer=new QTimer(this);
    timer->setObjectName("followPoll");
    connect(query,&QFutureWatcher<RemoteReading>::finished,this,[=,this] {
        if (remote->poll==Remote::Poll::Discard) {remote->poll=Remote::Poll::Idle;return;}
        if (remote->poll!=Remote::Poll::Pending) return;
        // Log and table updates can invoke nested slots. Neither dispatch
        // nor another poll may observe a partially published replacement.
        remote->poll=Remote::Poll::Publishing;
        const auto reading=query->result();
        const auto &view=reading.view;
        const auto &response=view.response;
        const auto caps=response["capabilities"].toObject();
        const auto sample=response["sample"].toObject();
        const auto session=sample.value("session_id").toString();
        const auto seq=sample.value("seq").toInteger();
        const bool changed=session!=remote->session || view.target.owner!=remote->owner;
        const bool duplicate=!changed && seq==remote->seq;
        // Do not rejuvenate a repeated sample, including after a reconnect
        // to an older peer without suspend-aware timestamps.
        const auto age=remoteAge(reading.received,reading.ageMs);
        if (!caps["ready"].toBool() || !sessionFresh(age) || session.isEmpty() || session!=caps["session_id"] ||
            seq<=0 || (!changed && seq<remote->seq) ||
            (duplicate && !sessionFresh(remoteAge(remote->firstReceipt,0)))) {
            invalidate(response.value("ok").toBool()?QString{}:response.value("message").toString());
            remote->poll=Remote::Poll::Idle;
            return;
        }
        // Invalidate before changing any target or causing a nested signal.
        if (changed || remote->target.incident!=view.target.incident || !sessionFresh(ageMs())) {
            remote->target={};
            enable();
        }
        if (changed) {
            plot_->clear();
            events_->replace({});
            remote->session=session;
            remote->owner=view.target.owner;
            remote->seq=0;
        }
        remoteReceived_=reading.received;
        remoteAgeMs_=reading.ageMs;
        expiry_.start(std::chrono::milliseconds(maxIntervalMs-age+1));
        if (!duplicate) {
            const auto skipped=seq-remote->seq-1;
            if (remote->seq>0 && skipped>0) events_->appendMessage(ui::tr("%1 Proben in der Ansicht übersprungen.","%1 samples skipped in the view.").arg(skipped));
            plot_->push(sample);
            events_->appendSample(sample);
            remote->seq=seq;
            remote->firstReceipt=reading.received;
        }
        if (!duplicate || recent_.isEmpty()) {
            host_=caps["host"].toObject();
            network_->updateSample(netdiag::displaySample(sample));
            showCurrent(sample);
        }
        const auto failure=caps["last_error"].toString();
        remote->target=view.target;
        remote->canMark=caps["can_mark"].toBool();
        remote->canRetry=caps["can_retry"].toBool();
        retry->setVisible(!failure.isEmpty());
        retry->setToolTip(remote->target.incident.isEmpty()
            ? ui::tr("Keine eindeutige Vorfallskennung. Bitte den Sitzungsdienst aktualisieren.","No unique incident ID. Please update the session service.") : QString{});
        const auto mode=caps["mode"]=="gui"?ui::tr("Andere Oberfläche","Other window"):caps["mode"]=="service"?ui::tr("Sitzungsdienst","Session service"):ui::tr("Beobachtung","Observer");
        const auto status=caps["writing"].toBool()?ui::tr("Speichern läuft","Saving"):caps["pending"].toBool()?
            ui::tr("Nachlauf aktiv","Post-trigger recording"):!failure.isEmpty()?failure:caps["last_folder"].toString();
        state_->setText(ui::tr("%1   ·   Probe %2   ·   %3 ms alt   %4","%1   ·   Sample %2   ·   %3 ms old   %4").arg(mode)
            .arg(seq).arg(age).arg(status));
        if (!sessionFresh(ageMs())) invalidate({});
        else enable();
        remote->poll=Remote::Poll::Idle;
    });
    const auto poll=[this,query,remote,invalidate] {
        if (!recent_.isEmpty() && !sessionFresh(ageMs())) invalidate({});
        if (remote->poll!=Remote::Poll::Idle || remote->submitting) return;
        remote->poll=Remote::Poll::Pending;
        query->setFuture(QtConcurrent::run(&readRemote));
    };
    connect(timer,&QTimer::timeout,this,poll);
    timer->start(defaultIntervalMs);
    poll();
}
void Diagnosis::load(const QString &path) {
    const auto generation=++loadGeneration_;
    auto watcher=new QFutureWatcher<Playback>(this);
    connect(watcher,&QFutureWatcher<Playback>::finished,this,[this,watcher,generation,path] {
        watcher->deleteLater();
        if (generation!=loadGeneration_) return;
        auto playback=watcher->future().takeResult();
        if (!playback.info.error.isEmpty()) {notes_->setText(playback.info.error);return;}
        path_=path;
        host_=playback.info.host;
        plot_->display(std::move(playback.series));
        showCurrent(playback.last);
        events_->replace(std::move(playback.events));
        energyReplay_=std::move(playback.energy);
        networkHistory_=std::move(playback.network);
        network_->setReplay(true);
        {
            const QSignalBlocker blocked(networkCursor_);
            const int last=std::max(0,networkHistory_.size()-1);
            networkCursor_->setRange(0,last);
            networkCursor_->setValue(last);
            networkCursor_->setEnabled(last>0);
            network_->replayRange(networkHistory_.range(last));
        }
        notes_->setText(ui::tr("Wiedergabe   ·   %1 Messpunkte unter 1 GHz","Replay   ·   %1 readings below 1 GHz").arg(playback.dips));
        state_->setText(ui::tr("%1 Messpunkte   ·   %2   ·   Angaben zur letzten Probe   ·   Keine Hardwaresteuerung","%1 readings   ·   %2   ·   Last sample   ·   No hardware control")
                .arg(playback.count).arg(host_["sku"].toString())+"\n"+playback.gameplay);
        if (networkHistory_.truncated())
            state_->setText(state_->text()+ui::tr(" · Netzwerkverlauf auf jüngste Proben gekürzt."," · Network history limited to recent samples."));
    });
    watcher->setFuture(QtConcurrent::run([path]{
        Playback playback;
        StutterDetector detector;
        playback.info=scanCapture(path,[&](const QJsonObject &input){
            auto row=input;
            const auto event=detector.push(input);
            if (!event.isEmpty()) {
                auto events=input.value("events").toArray();
                const bool marked=std::any_of(events.cbegin(),events.cend(),[](const QJsonValue &item) {
                    const auto entry=item.toObject();
                    return entry["source"]=="XPresent" && entry["kind"]=="marker";
                });
                if (!marked) {
                    events.append(event);
                    row["events"]=events;
                }
            }
            playback.network.remember(row);
            playback.series.append(row);
            playback.events.appendSample(row);
            playback.energy.remember(row,!playback.count);
            const auto mhz=input["cpu_mhz"].toDouble();
            if (mhz>0 && mhz<lowClockMHz && quality::usable(input,"cpu_mhz"))
                ++playback.dips;
            ++playback.count;
            playback.last=std::move(row);
        });
        if (playback.count) playback.energy.remember(playback.last,true);
        playback.gameplay=detector.summary()["message"].toString();
        return playback;
    }));
}
void Diagnosis::closeEvent(QCloseEvent *event) {
    if (busy()) event->ignore(); else event->accept();
}
}
