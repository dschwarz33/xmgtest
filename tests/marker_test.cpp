// Exercise both ends of the GUI protocol on a private session bus.
#include "diagnosis.hpp"
#include "console_protocol.hpp"
#include "marker_limits.h"
#include <QProcess>
#include <QLabel>
#include <QCheckBox>
#include <QSpinBox>
#include <QTableWidget>
#include "healthview.hpp"
#include <QPlainTextEdit>
#include <QMouseEvent>
#include <QTimer>
#include <QUuid>
#include "sampleclock.hpp"
#include <QApplication>
#include <QDBusConnection>
#include <QDeadlineTimer>
#include <QPushButton>
#include <QTemporaryDir>
#include <thread>
#include <limits>
#include <cassert>
#include <chrono>
#include <memory>

namespace {
using namespace ktc;
using namespace ktc::marker_test;
template<class Predicate> void until(Predicate done) {
    QDeadlineTimer deadline(timeout);
    while (!done()) {
        assert(!deadline.hasExpired());
        QCoreApplication::processEvents();
        std::this_thread::sleep_for(poll);
    }
}

QJsonObject sample(const QString &id) {
    return {{"session_id",id},{"seq",1},{"mono_us",monotonicUs()},
            {"schema",telemetrySchema},{"boot_id","test"}};
}
struct Fake {
    Marker marker;
    int calls=0,retries=0,polls=0,seq=1;
    QString incident=QUuid::createUuid().toString(QUuid::WithoutBraces);
    explicit Fake(const QString &id) {
        marker.request=[this](int,int){++calls;return true;};
        marker.retry=[this](const QString &expected) {
            if (!expected.isEmpty() && expected!=incident) return false;
            ++retries;
            return true;
        };
        marker.current=[this,id]{
            auto result=sample(id);
            result["seq"]=seq;
            return result;
        };
        marker.capabilities=[this,id]{
            ++polls;
            return QJsonObject{{"mode","service"},{"ready",true},{"sources",QJsonObject{}},
                               {"api",apiVersion},{"can_mark",true},{"session_id",id},
                               {"seq",seq},{"incident_id",incident},{"can_retry",true}};
        };
        assert(marker.advertise());
    }
};

bool displays(QWidget &view,const QString &text) {
    for (auto *label:view.findChildren<QLabel*>())
        if (label->text().contains(text)) return true;
    return false;
}
void click(QPushButton *button,QEvent::Type type) {
    const auto point=button->rect().center();
    const auto global=button->mapToGlobal(point);
    QMouseEvent press(type,point,global,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
    QMouseEvent release(QEvent::MouseButtonRelease,point,global,Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
    QApplication::sendEvent(button,&press);
    QApplication::sendEvent(button,&release);
}

void fastPoll(bool replace) {
    auto backend=std::make_unique<Fake>("one");
    Diagnosis remote(true);
    remote.follow();
    remote.show();
    auto *button=remote.findChild<QPushButton *>("record");
    auto *responses=remote.findChild<QPlainTextEdit *>();
    QTimer *refresh=nullptr;
    // The first query was submitted synchronously by follow(). Advance each
    // subsequent poll only after receiving the preceding acknowledgment.
    for (auto *timer:remote.findChildren<QTimer *>(Qt::FindDirectChildrenOnly))
        if (timer->interval()==defaultIntervalMs && !timer->isSingleShot()) refresh=timer;
    assert(button && responses && refresh && !refresh->isSingleShot());
    refresh->stop();
    until([&]{return button->isEnabled();});
    if (replace) {
        backend.reset();
        backend=std::make_unique<Fake>("two");
    }
    const auto oldInterval=QApplication::doubleClickInterval();
    QApplication::setDoubleClickInterval(
        int(std::chrono::duration_cast<std::chrono::milliseconds>(doubleClickWindow).count()));
    QDeadlineTimer window(doubleClickWindow);
    click(button,QEvent::MouseButtonPress);
    until([&]{return !responses->toPlainText().isEmpty();});
    const int expected=replace?0:1;
    assert(backend->calls==expected && !button->isEnabled());
    backend->seq++;
    assert(QMetaObject::invokeMethod(refresh,"timeout",Qt::DirectConnection));
    until([&]{return displays(remote,"Probe 2");});
    assert(!window.hasExpired() && !button->isEnabled());
    click(button,QEvent::MouseButtonDblClick);
    // A completed status poll must not enable another command in this gesture.
    assert(!button->isEnabled());
    until([&]{return button->isEnabled();});
    assert(backend->calls==expected);
    button->click();
    until([&]{return backend->calls==expected+1;});
    QApplication::setDoubleClickInterval(oldInterval);
}

void changedIncident() {
    Fake backend("same-session");
    const auto old=inspectSession().target;
    assert(old.valid());
    // A second client saved A, then B failed at the same sample sequence.
    backend.incident=QUuid::createUuid().toString(QUuid::WithoutBraces);
    assert(!retryFor(old)["ok"].toBool() && !backend.retries);
    assert(!consoleRetryFor(old)["ok"].toBool() && !backend.retries);
    assert(retryFor(inspectSession().target)["ok"].toBool() && backend.retries==1);
    assert(consoleRetryFor(inspectSession().target)["ok"].toBool() && backend.retries==2);
    // Peers without incident IDs may still be addressed by legacy clients.
    backend.incident.clear();
    const auto legacy=inspectSession().target;
    assert(legacy.valid() && !retryFor(legacy)["ok"].toBool() && backend.retries==2);
    assert(!consoleRetryFor(legacy)["ok"].toBool() && backend.retries==2);
    assert(backend.marker.RetryExportFor(legacy.id) && backend.retries==3);
}

void consoleActions() {
    Fake backend("local");
    const auto target=inspectSession().target;
    assert(target.valid());
    const auto invoke=[&](const QString &action,const QString &value,qint64 issued) {
        return backend.marker.AppActionFor(target.id,KTC_VERSION,console::token(),action,value,issued);
    };
    const auto start=sample_clock::bootMs();
    const auto expired=start-session_limits::methodTimeout.count();
    assert(invoke("mark","1,0",expired).isEmpty());
    assert(invoke("retry",target.incident,expired).isEmpty());
    assert(invoke("mark","1,0",std::numeric_limits<qint64>::max()).isEmpty());
    for (const auto *invalid:{"","0","0,","+0,1","0,-1","01,0"," 1,0","1,2,3","301,0","0,121","2147483648,0"})
        assert(invoke("mark",invalid,sample_clock::bootMs()).isEmpty());
    assert(invoke("retry","",sample_clock::bootMs()).isEmpty());
    assert(invoke("retry","unexpected",sample_clock::bootMs()).isEmpty());
    assert(!consoleMarkFor(target,-1,0)["ok"].toBool());
    assert(!consoleMarkFor(target,0,maxAfterS+1)["ok"].toBool());
    assert(!backend.calls && !backend.retries);
    const auto result=consoleMarkFor(target,maxBeforeS,maxAfterS);
    assert(result["ok"]==true && result["before_s"]==maxBeforeS && result["after_s"]==maxAfterS);
    assert(backend.calls==1 && !backend.retries);

    IncidentRing history;
    const auto now=monotonicUs();
    for (int seq=1;seq<=40;++seq) {
        auto row=sample(target.id);
        row["segment"]=0;
        row["seq"]=seq;
        row["mono_us"]=now-(40-seq)*minIntervalMs*usPerMs;
        history.push(row);
    }
    backend.marker.history=[&]{return &history;};
    assert(backend.marker.HistoryFor(target.id,KTC_VERSION,console::token(),10,now,0,expired).isEmpty());
    assert(backend.marker.HistoryFor("other",KTC_VERSION,console::token(),10,now,0,start).isEmpty());
    assert(backend.marker.HistoryFor(target.id,"old",console::token(),10,now,0,start).isEmpty());
    const auto first=fetchHistoryPage(target,10,now,0);
    const auto cursor=first["next_us"].toInteger();
    assert(first["ok"]==true && cursor>0 && first["rows"].toArray().size()<40);
    const auto second=fetchHistoryPage(target,10,now,cursor);
    assert(second["ok"]==true && second["rows"].toArray().first()["mono_us"]==cursor);
    assert(fetchHistoryPage(target,10,now,cursor-1).value("ok")==false);
    backend.marker.history={};
    assert(fetchHistoryPage(target,10,now,cursor).value("ok")==false);

    // A reply can have a fresh monotonic timestamp but a stale suspend-aware age.
    backend.marker.current=[id=target.id] {
        auto row=sample(id);
        row["session_age_ms"]=maxIntervalMs+1;
        return row;
    };
    assert(!snapshotFor(target)["ok"].toBool());
}

QJsonObject frequencySample(int seq,int mhz,qint64 at) {
    auto row=sample("clock");
    row["seq"]=seq;
    row["mono_us"]=at;
    row["cpu_mhz"]=mhz;
    row["quality"]=QJsonObject{{"cpu_mhz",QJsonObject{{"unit","MHz"},{"source","CPPC/L3"},
        {"mono_us",at},{"age_ms",0},{"state","valid"}}}};
    return row;
}

void thresholdMarkers() {
    IncidentRing ring;
    const int threshold=600;
    ring.push(frequencySample(1,599,usPerSecond));
    ring.push(frequencySample(2,600,2*usPerSecond));
    assert(ring.sustainedLowClock() && !ring.sustainedLowClock(threshold));
    assert(!ring.mark(1,1,2*usPerSecond,MarkSource::LowClock,threshold));
    auto repeated=frequencySample(3,599,3*usPerSecond);
    repeated["quality"]=QJsonObject{{"cpu_mhz",QJsonObject{{"unit","MHz"},{"source","CPPC/L3"},
        {"mono_us",2*usPerSecond},{"age_ms",1000},{"state","valid"}}}};
    ring.push(repeated);
    assert(!ring.sustainedLowClock());
    ring.push(frequencySample(4,599,4*usPerSecond));
    assert(!ring.sustainedLowClock(0) && !ring.sustainedLowClock(maxCoreMHz+1));
    assert(ring.sustainedLowClock(threshold));
    assert(ring.mark(1,1,4*usPerSecond,MarkSource::LowClock,threshold));
    const auto event=ring.rows().back()["events"].toArray().last().toObject();
    assert(event["threshold_mhz"]==threshold && event["before_s"]==1 && event["after_s"]==1);
    assert(event["message"].toString().contains("600 MHz") && ring.pending());
    ring.push(frequencySample(5,1800,5*usPerSecond));
    assert(ring.ready() && !ring.interrupted() && ring.rows().size()==3);
}
void armTrace() {
    Diagnosis local;
    auto *clock=local.findChild<QCheckBox*>("autoClock");
    auto *threshold=local.findChild<QSpinBox*>("traceBelowMHz");
    auto *after=local.findChild<QSpinBox*>("traceAfter");
    assert(clock && threshold && after && !local.findChild<QCheckBox*>("autoStutter"));
    assert(!clock->isChecked() && threshold->value()==lowClockMHz);
    const auto prior=local.traceState().value("token").toString();
    threshold->setValue(600);
    assert(local.traceState().value("token")!=prior);
    after->setValue(0);
    const auto step=minIntervalMs*usPerMs;
    const auto start=monotonicUs()-7*step;
    local.push(frequencySample(1,598,start));
    const auto beforeArm=inspectSession().target;
    assert(beforeArm.valid());
    assert(!local.applyTrace("trace-start",prior+",600,0,0"));
    const auto token=local.traceState().value("token").toString();
    assert(local.applyTrace("trace-start",token+",600,120,0"));
    assert(clock->isChecked() && !threshold->isEnabled() && !after->isEnabled());
    assert(!consoleMarkFor(beforeArm,1,0)["ok"].toBool());
    assert(clock->isChecked() && !local.unsaved());
    local.push(frequencySample(2,599,start+step));
    assert(!local.unsaved());
    clock->click();
    assert(!clock->isChecked() && threshold->isEnabled());
    local.push(frequencySample(3,599,start+2*step));
    const auto manual=local.traceState().value("token").toString();
    assert(local.applyTrace("trace-start",manual+",600,120,0"));
    const auto armed=local.traceState().value("token").toString();
    local.push(frequencySample(4,599,start+3*step));
    local.push(frequencySample(5,600,start+4*step));
    auto stale=frequencySample(6,599,start+5*step);
    stale.remove("quality");
    local.push(stale);
    local.push(frequencySample(7,599,start+6*step));
    assert(!local.unsaved() && clock->isChecked());
    local.push(frequencySample(8,599,start+7*step));
    assert(local.unsaved() && !clock->isChecked() && !clock->isEnabled());
    assert(local.traceState().value("token")!=armed && !local.applyTrace("trace-stop",armed));
    assert(!sessionCommand({"status"})["capabilities"].toObject()["pending"].toBool());
    assert(local.findChild<QPlainTextEdit*>()->toPlainText().contains("600 MHz"));
}
void traceGestures() {
    Diagnosis local;
    local.show();
    auto *clock=local.findChild<QCheckBox*>("autoClock");
    auto *threshold=local.findChild<QSpinBox*>("traceBelowMHz");
    assert(clock && threshold);
    local.push(sample("clock"));
    const auto mouse=[clock](QEvent::Type type) {
        const auto point=clock->rect().center();
        QMouseEvent event(type,point,clock->mapToGlobal(point),type==QEvent::MouseMove?Qt::NoButton:Qt::LeftButton,
                          type==QEvent::MouseButtonRelease?Qt::NoButton:Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(clock,&event);
    };
    const auto doubleClickTail=[&] {
        mouse(QEvent::MouseButtonDblClick);
        mouse(QEvent::MouseButtonRelease);
    };
    for (const bool stop:{false,true}) {
        const auto token=local.traceState().value("token").toString();
        mouse(QEvent::MouseButtonPress);
        assert(clock->isDown() && clock->isChecked()==stop);
        const auto command=stop?"trace-stop":"trace-start";
        const auto value=stop?token:token+",1200,12,10";
        assert(local.applyTrace(command,value));
        const auto confirmed=local.traceState();
        assert(confirmed["active"]==!stop && confirmed["token"]!=token && confirmed["below_mhz"]==1200);
        mouse(QEvent::MouseButtonRelease);
        assert(local.traceState()==confirmed && clock->isChecked()==!stop && !clock->isDown());
        doubleClickTail();
        assert(local.traceState()==confirmed && clock->isChecked()==!stop && !clock->isDown());
        assert(!local.applyTrace(command,value));
    }

    // A settings change invalidates a held start, too.
    mouse(QEvent::MouseButtonPress);
    assert(clock->isDown());
    threshold->setValue(600);
    const auto changed=local.traceState();
    mouse(QEvent::MouseMove);
    mouse(QEvent::MouseButtonRelease);
    assert(local.traceState()==changed && !clock->isChecked());

    mouse(QEvent::MouseButtonPress);
    mouse(QEvent::MouseButtonRelease);
    const auto armed=local.traceState();
    assert(armed["active"]==true && armed["below_mhz"]==600);
    doubleClickTail();
    assert(local.traceState()==armed && clock->isChecked());

    // A scheduled Qt activation can run even after setDown(false).
    bool completed=false;
    QObject::connect(clock,&QCheckBox::clicked,&local,[&]{completed=true;});
    clock->animateClick();
    assert(clock->isDown() && local.applyTrace("trace-stop",armed["token"].toString()));
    const auto stopped=local.traceState();
    until([&]{return completed;});
    assert(!clock->isChecked() && local.traceState()==stopped);

    // A temporary loss of availability also revokes the queued gesture.
    completed=false;
    clock->animateClick();
    local.push(sample("clock"),sample_clock::bootMs()-maxIntervalMs-1);
    assert(!clock->isEnabled());
    local.push(sample("clock"));
    until([&]{return completed;});
    assert(!clock->isChecked() && local.traceState()==stopped);
}

void traceAvailability() {
    Diagnosis local;
    auto *clock=local.findChild<QCheckBox*>("autoClock");
    assert(clock);
    const auto rejectStart=[&] {
        const auto current=local.traceState();
        assert(current["active"]==false && current["available"]==false && !clock->isEnabled());
        clock->click();
        clock->setChecked(true);
        assert(!clock->isChecked() && local.traceState()==current);
        assert(!local.applyTrace("trace-start",current["token"].toString()+",1200,12,10"));
        assert(local.traceState()==current);
    };
    rejectStart();
    const auto stale=sample_clock::bootMs()-maxIntervalMs-1;
    local.push(sample("clock"),stale);
    rejectStart();
    local.push(sample("clock"));
    assert(clock->isEnabled() && local.traceState()["available"]==true);
    clock->click();
    assert(clock->isChecked() && local.traceState()["active"]==true);
    local.push(sample("clock"),stale);
    const auto active=local.traceState().value("token").toString();
    // The remote session needs a fresh sample. A local stop remains possible.
    assert(clock->isChecked() && clock->isEnabled() && local.traceState()["available"]==false);
    assert(!local.applyTrace("trace-stop",console::token()));
    assert(!local.applyTrace("trace-stop",active));
    clock->click();
    rejectStart();
    local.push(sample("clock"));
    const auto fresh=local.traceState().value("token").toString();
    assert(local.applyTrace("trace-start",fresh+",1200,12,10"));
    assert(!local.applyTrace("trace-stop",active));
    assert(local.applyTrace("trace-stop",local.traceState().value("token").toString()));
    assert(!clock->isChecked() && clock->isEnabled());
}

void healthTab() {
    Diagnosis local;
    auto view=std::make_unique<HealthView>(nullptr);
    local.setHealthView(view.get());
    local.push(frequencySample(1,1800,monotonicUs()));
    view->show();
    auto *table=view->findChild<QTableWidget*>();
    assert(table && table->rowCount()==1);
    auto *monitor=view->findChild<QLabel*>("selfMonitor");
    assert(monitor && monitor->isVisible() && !monitor->text().isEmpty());
    const auto stale=sample_clock::bootMs()-maxIntervalMs-1;
    local.push(frequencySample(2,2400,monotonicUs()),stale);
    assert(!monitor->isVisible() && monitor->text().isEmpty());
    view.reset();
    local.push(frequencySample(3,2400,monotonicUs()));
}
void minimizedHealthTab() {
    QWidget window;
    Diagnosis local;
    HealthView view(&window);
    view.setWindowFlags(Qt::Widget);
    local.setHealthView(&view);
    window.show();
    QCoreApplication::processEvents();
    local.push(frequencySample(1,1800,monotonicUs()));
    auto *table=view.findChild<QTableWidget*>();
    auto *monitor=view.findChild<QLabel*>("selfMonitor");
    assert(table && table->rowCount()==1 && monitor && monitor->isVisible());
    int changes=0;
    QObject::connect(table->model(),&QAbstractItemModel::dataChanged,&window,[&]{++changes;});
    for (const bool stale:{false,true}) {
        window.showMinimized();
        QCoreApplication::processEvents();
        assert(window.isMinimized() && view.isVisible());
        const auto text=monitor->text();
        const auto before=table->item(0,1)->text();
        changes=0;
        const auto now=sample_clock::bootMs();
        local.push(frequencySample(stale?3:2,stale?3000:2400,monotonicUs()),stale?now-maxIntervalMs-1:now);
        assert(!changes && table->rowCount()==1 && table->item(0,1)->text()==before);
        assert(!monitor->isHidden() && monitor->text()==text);
        // Restoring must not need a new delivery, even when expiry already ran.
        window.showNormal();
        QCoreApplication::processEvents();
        assert(!window.isMinimized());
        if (stale) {
            assert(!table->rowCount() && displays(view,"Keine aktuelle Messung"));
            assert(monitor->isHidden() && monitor->text().isEmpty());
        } else {
            assert(changes && table->rowCount()==1 && table->item(0,1)->text()!=before);
            assert(displays(view,"Probe 2") && monitor->isVisible() && monitor->text()!=text);
        }
    }
}
void staleBootTime() {
    Diagnosis local;
    local.show();
    const auto gap=std::chrono::duration_cast<std::chrono::milliseconds>(suspendGap).count();
    local.push(sample("suspended"),sample_clock::bootMs()-gap);
    auto *button=local.findChild<QPushButton *>("record");
    const auto state=sessionCommand({"status"})["capabilities"].toObject();
    assert(state["ready"]==false && state["can_mark"]==false);
    assert(button && !button->isEnabled() && displays(local,"Keine aktuelle Messung"));
    assert(!sessionCommand({"snapshot"})["ok"].toBool());
    assert(!markCommand({"1","0"})["ok"].toBool() && !local.unsaved());
    local.push(sample("invalid"),std::numeric_limits<qint64>::max());
    assert(!button->isEnabled() && !sessionCommand({"snapshot"})["ok"].toBool());
    local.push(sample("resumed"));
    assert(button->isEnabled() && sessionCommand({"snapshot"})["ok"].toBool());
}

void expiredSample() {
    Diagnosis local;
    local.show();
    auto row=sample("aged");
    row["mono_us"]=monotonicUs()-(maxIntervalMs-nearExpiry.count())*usPerMs;
    local.push(row);
    auto *button=local.findChild<QPushButton *>("record");
    auto *clock=local.findChild<QCheckBox*>("autoClock");
    assert(button && button->isEnabled() && clock && clock->isEnabled());
    until([&]{return !button->isEnabled();});
    assert(!clock->isEnabled() && local.traceState()["available"]==false);
    assert(!sessionCommand({"snapshot"})["ok"].toBool());
    assert(!markCommand({"1","0"})["ok"].toBool());
    assert(displays(local,"Keine aktuelle Messung"));
    local.push(sample("fresh"));
    assert(button->isEnabled());
}

void missingTail() {
    Diagnosis local;
    local.push(sample("waiting"));
    assert(markCommand({"0","1"})["ok"].toBool());
    QPushButton *save=nullptr;
    for (auto *button:local.findChildren<QPushButton*>())
        if (button->text().startsWith("Speichern")) save=button;
    assert(save && !save->isEnabled());
    until([&]{return save->isEnabled();});
    assert(local.unsaved() && displays(local,"Teilaufnahme"));
    assert(!sessionCommand({"status"})["capabilities"].toObject()["pending"].toBool());
}

void changedSession() {
    auto first=std::make_unique<Fake>("first");
    Diagnosis remote(true);
    remote.follow();
    auto *button=remote.findChild<QPushButton *>("record");
    assert(button);
    until([&]{return button->isEnabled();});
    assert(first->polls && !first->calls);
    const auto target=inspectSession().target;
    assert(target.valid() && target.id=="first");
    first.reset();
    // Same process and bus connection, different session behind the name.
    Fake second("second");
    button->click();
    button->click();
    assert(!button->isEnabled());
    until([&]{return button->isEnabled();});
    assert(second.polls && !second.calls);
    assert(!retryFor(target)["ok"].toBool() && !second.retries);
    assert(!consoleRetryFor(target)["ok"].toBool() && !second.retries);
    assert(!consoleMarkFor(target,1,0)["ok"].toBool() && !second.calls);
    assert(!markFor({},1,0)["ok"].toBool() && !second.calls);
    button->click();
    button->click();
    until([&]{return button->isEnabled();});
    assert(second.calls==1);
    assert(retryFor(inspectSession().target)["ok"].toBool() && second.retries==1);
}

void closing() {
    Diagnosis local;
    local.push(sample("local"));
    auto *button=local.findChild<QPushButton *>("record");
    assert(button && button->isEnabled());
    // A second process takes the wire path, rather than Qt's local shortcut.
    QProcess child;
    child.setProcessChannelMode(QProcess::ForwardedChannels);
    child.start(QCoreApplication::applicationFilePath(),{"--peer",QDBusConnection::sessionBus().baseService()});
    until([&]{return child.state()==QProcess::NotRunning;});
    assert(child.exitStatus()==QProcess::NormalExit && child.exitCode()==0);
    const auto status=[] {return sessionCommand({"status"})["capabilities"].toObject();};
    assert(status()["can_mark"].toBool());
    const auto target=inspectSession().target;
    assert(target.valid());
    local.setClosing(true);
    assert(!button->isEnabled() && !status()["can_mark"].toBool());
    assert(!markCommand({"1","0"})["ok"].toBool());
    assert(!markFor(target,1,0)["ok"].toBool() && !local.unsaved());
    assert(!consoleMarkFor(target,1,0)["ok"].toBool() && !local.unsaved());
    local.setClosing(false);
    assert(button->isEnabled() && status()["can_mark"].toBool());
    Diagnosis remote(true);
    remote.follow();
    auto *other=remote.findChild<QPushButton *>("record");
    assert(other);
    until([&]{return other->isEnabled();});
    other->click();
    other->click();
    until([&]{return local.unsaved();});
    assert(!button->isEnabled() && !other->isEnabled());
    assert(status()["pending"].toBool() && !status()["can_mark"].toBool());
    assert(!markCommand({"1","0"})["ok"].toBool());
    local.setClosing(true);
    assert(local.unsaved());
}
}

int main(int argc,char **argv) {
    QTemporaryDir dir;
    assert(dir.isValid());
    qputenv("HOME",dir.path().toUtf8());
    qputenv("XDG_CONFIG_HOME",dir.path().toUtf8());
    qputenv("XDG_RUNTIME_DIR",dir.path().toUtf8());
    qputenv("DBUS_SYSTEM_BUS_ADDRESS","unix:path=/nonexistent");
    if (argc==3 && QByteArrayView(argv[1])=="--peer") {
        QCoreApplication app(argc,argv);
        const auto view=inspectSession();
        const auto &target=view.target;
        assert(view.response["ok"].toBool());
        assert(!view.response["sample"].toObject().isEmpty());
        assert(target.valid());
        assert(target.id=="local");
        assert(target.owner==app.arguments().last());
        assert(!markFor({target.owner,"previous"},1,0)["ok"].toBool());
        return 0;
    }
    QApplication app(argc,argv);
    assert(QDBusConnection::sessionBus().isConnected());
    fastPoll(false);
    fastPoll(true);
    changedIncident();
    consoleActions();
    thresholdMarkers();
    armTrace();
    traceGestures();
    traceAvailability();
    healthTab();
    minimizedHealthTab();
    staleBootTime();
    expiredSample();
    missingTail();
    changedSession();
    closing();
}
