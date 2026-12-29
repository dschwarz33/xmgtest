#include "diagnosis.hpp"
#include "healthview.hpp"
#include "recording.hpp"
#include "recordingbutton.hpp"
#include <QApplication>
#include <QKeyEvent>
#include <QJsonDocument>
#include <QLabel>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QSpinBox>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QThreadPool>
#include <atomic>
#include <cassert>
#include <chrono>
#include <ctime>
#include <utility>

namespace {
using namespace ktc;
using namespace std::chrono_literals;
// Allow a bounded handoff from the instrumented reader to the Qt event loop.
constexpr auto timeout=3s;
// A suspended interval longer than the maximum supported session age.
constexpr auto sleepSeconds=std::chrono::ceil<std::chrono::seconds>(std::chrono::milliseconds(maxIntervalMs))+1s;
// Include a conservative D-Bus round trip longer than the suspend detection threshold.
constexpr auto transportDelay=300ms;
enum class Reply { Initial, Owner, Session, Incident, Failure, Restore, Next, Expired };
std::atomic<Reply> script{Reply::Initial};
std::atomic<int> marks{},retries{};
std::atomic<time_t> asleep{};
std::atomic<qint64> initialStamp{};

void drain() {
    // All workers below return synchronously from the fake transport. Wait
    // for the handoff before processing callbacks or checking negative cases.
    assert(QThreadPool::globalInstance()->waitForDone(int(std::chrono::milliseconds(timeout).count())));
    QCoreApplication::processEvents();
}
void mouse(QPushButton *button,QEvent::Type type,bool inside=true) {
    const auto at=inside?button->rect().center():QPoint(-1,-1);
    QMouseEvent event(type,at,button->mapToGlobal(at),type==QEvent::MouseMove?Qt::NoButton:Qt::LeftButton,
                      type==QEvent::MouseButtonRelease?Qt::NoButton:Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(button,&event);
}
struct Viewer {
    Diagnosis view{true};
    HealthView health{&view};
    QPushButton *mark,*retry;
    QTableWidget *table;
    QTimer *poll;
    QPlainTextEdit *log;
    Viewer() {
        script=Reply::Initial;
        marks=retries=0;
        initialStamp=monotonicUs();
        view.follow();
        view.setHealthView(&health);
        view.show();
        health.show();
        poll=view.findChild<QTimer*>("followPoll");
        mark=view.findChild<QPushButton*>("record");
        retry=view.findChild<QPushButton*>("retryIncident");
        table=health.findChild<QTableWidget*>();
        log=view.findChild<QPlainTextEdit*>();
        assert(mark && retry && table && poll && log);
        poll->stop();
        drain();
        assert(mark->isEnabled() && retry->isEnabled() && table->rowCount()==1);
        assert(displays("Probe 1") && log->toPlainText().count("fixture-event")==1);
    }
    bool displays(const QString &text) const {
        for (auto *label:view.findChildren<QLabel*>(Qt::FindDirectChildrenOnly))
            if (label->text().contains(text)) return true;
        return false;
    }
    void query(Reply reply) {
        script=reply;
        assert(QMetaObject::invokeMethod(poll,"timeout",Qt::DirectConnection));
    }
    void refresh(Reply reply) {query(reply); drain();}
};
void retarget(Reply reply,bool retry) {
    Viewer fixture;
    auto *button=retry?fixture.retry:fixture.mark;
    mouse(button,QEvent::MouseButtonPress);
    assert(button->isDown());
    mouse(button,QEvent::MouseMove,false);
    assert(!button->isDown());
    fixture.refresh(reply);
    assert(fixture.displays("changed-target"));
    mouse(button,QEvent::MouseMove);
    mouse(button,QEvent::MouseButtonRelease);
    drain();
    assert(!marks && !retries && button->isEnabled());
    // A deliberate second press targets the refreshed recipient exactly once.
    button->click();
    button->click();
    drain();
    assert(marks==int(!retry) && retries==int(retry));
}
void duringRefresh() {
    Viewer fixture;
    bool reentered=false;
    QObject::connect(fixture.log,&QPlainTextEdit::textChanged,&fixture.view,[&] {
        if (std::exchange(reentered,true)) return;
        // A nested slot must see neither the superseded nor a partially
        // published target while the new session replaces the old history.
        fixture.mark->click();
    });
    fixture.refresh(Reply::Session);
    drain();
    assert(reentered && !marks && fixture.mark->isEnabled());
}
void submissionWindow() {
    Viewer fixture;
    // Disabling the initiator runs synchronous event filters. Their edits
    // must not change the arguments of the already committed request.
    struct Filter final : QObject {
        QSpinBox *field=nullptr;
        bool edited=false;
        bool eventFilter(QObject *,QEvent *event) override {
            if (event->type()==QEvent::EnabledChange && !std::exchange(edited,true))
                field->setValue(field->value()+1);
            return false;
        }
    } filter;
    filter.field=fixture.view.findChild<QSpinBox*>(Qt::FindDirectChildrenOnly);
    assert(filter.field);
    fixture.mark->installEventFilter(&filter);
    fixture.mark->click();
    drain();
    assert(filter.edited && marks==1);
}
void changeWindow() {
    Viewer fixture;
    auto *time=fixture.view.findChild<QSpinBox*>(Qt::FindDirectChildrenOnly);
    assert(time);
    mouse(fixture.mark,QEvent::MouseButtonPress);
    time->setValue(time->value()+1);
    mouse(fixture.mark,QEvent::MouseButtonRelease);
    drain();
    assert(!marks && fixture.mark->isEnabled());
    // New samples alone must not cancel an otherwise unchanged gesture.
    mouse(fixture.mark,QEvent::MouseButtonPress);
    fixture.refresh(Reply::Next);
    assert(fixture.displays("Probe 2"));
    mouse(fixture.mark,QEvent::MouseButtonRelease);
    drain();
    assert(marks==1);
}
void disconnect() {
    Viewer fixture;
    fixture.refresh(Reply::Failure);
    assert(!fixture.mark->isEnabled() && !fixture.retry->isEnabled());
    assert(fixture.displays("Keine aktuelle Messung") && fixture.table->rowCount()==0);
    fixture.health.hide();
    fixture.health.show();
    assert(!fixture.table->rowCount());
    fixture.refresh(Reply::Restore);
    assert(fixture.displays("Probe 1") && !fixture.displays("Keine aktuelle Messung"));
    assert(fixture.mark->isEnabled() && fixture.table->rowCount()==1);
    assert(fixture.log->toPlainText().count("fixture-event")==1);
    fixture.refresh(Reply::Expired);
    assert(!fixture.mark->isEnabled() && fixture.table->rowCount()==0);
}
void expiry() {
    Viewer fixture;
    auto *expiry=fixture.view.findChild<QTimer*>("followExpiry");
    assert(expiry && expiry->isActive());
    asleep+=sleepSeconds.count();
    assert(QMetaObject::invokeMethod(expiry,"timeout",Qt::DirectConnection));
    assert(!fixture.mark->isEnabled() && !fixture.table->rowCount());
    fixture.refresh(Reply::Restore);
    assert(!fixture.mark->isEnabled() && !fixture.table->rowCount());
    fixture.refresh(Reply::Next);
    assert(fixture.mark->isEnabled() && fixture.table->rowCount()==1);
    // Expiry can win between the physical press and a delayed timer event.
    mouse(fixture.mark,QEvent::MouseButtonPress);
    asleep+=sleepSeconds.count();
    mouse(fixture.mark,QEvent::MouseButtonRelease);
    drain();
    assert(!marks && !fixture.mark->isEnabled() && !fixture.table->rowCount());
}
void queuedReply() {
    Viewer fixture;
    fixture.query(Reply::Next);
    assert(QThreadPool::globalInstance()->waitForDone(int(std::chrono::milliseconds(timeout).count())));
    asleep+=sleepSeconds.count();
    QCoreApplication::processEvents();
    assert(!fixture.mark->isEnabled() && !fixture.table->rowCount());
}
void recordingGestures() {
    RecordingButton record;
    record.show();
    // Exactly one row fills the test recording and triggers an automatic stop.
    const QJsonObject sample{{"seq",1}};
    Recording recording(QJsonDocument(sample).toJson(QJsonDocument::Compact).size()+1);
    int commands=0;
    record.onClick([&](bool on) {
        ++commands;
        if (on) assert(recording.start([]{return true;}));
        else recording.stop();
        record.commit(recording.active());
    });
    const auto idle=record.revision();
    mouse(&record,QEvent::MouseButtonPress);
    assert(record.isDown());
    // Commit a console start while the local start button is still held.
    assert(recording.start([]{return true;}));
    record.commit(recording.active());
    assert(record.revision()!=idle && record.isChecked());
    mouse(&record,QEvent::MouseButtonRelease);
    assert(recording.active() && record.isChecked() && !commands);
    const auto started=record.revision();
    QKeyEvent press(QEvent::KeyPress,Qt::Key_Space,Qt::NoModifier);
    QApplication::sendEvent(&record,&press);
    assert(record.isDown());
    assert(recording.append(sample) && !recording.active());
    record.commit(recording.active());
    QKeyEvent release(QEvent::KeyRelease,Qt::Key_Space,Qt::NoModifier);
    QApplication::sendEvent(&record,&release);
    assert(!commands && !record.isChecked() && record.revision()!=started);
    assert(!recording.active() && recording.unsaved());
    record.click();
    assert(commands==1 && recording.active() && record.isChecked());
    record.click();
    assert(commands==2 && !recording.active() && !record.isChecked());
}
}

extern "C" int __real_clock_gettime(clockid_t,timespec *);
extern "C" int __wrap_clock_gettime(clockid_t clock,timespec *stamp) {
    const int rc=__real_clock_gettime(clock,stamp);
    if (!rc && clock==CLOCK_BOOTTIME) stamp->tv_sec+=asleep.load();
    return rc;
}
SessionView inspectFake() asm("__wrap__ZN3ktc14inspectSessionEv");
SessionView inspectFake() {
    const auto step=script.load();
    if (step==Reply::Failure) return {{{"message","offline"}},{}};
    const auto seq=step==Reply::Next?2:1;
    const auto stamp=seq==1?initialStamp.load():monotonicUs();
    const QString id=step==Reply::Session?"B":"A";
    const qint64 reported=step==Reply::Expired?maxIntervalMs+1:transportDelay.count();
    QJsonObject sample{{"session_id",id},{"seq",seq},{"mono_us",stamp},{"schema",telemetrySchema},
                       {"boot_id","test"},{"session_age_ms",reported},{"cpu_mhz",2400},
                       {"events",QJsonArray{QJsonObject{{"message","fixture-event"}}}}};
    sample["quality"]=QJsonObject{{"cpu_mhz",QJsonObject{{"unit","MHz"},{"state","valid"},
        {"source","CPPC/L3"},{"mono_us",stamp},{"age_ms",0}}}};
    QJsonObject caps{{"ready",true},{"session_id",id},{"can_retry",true},{"can_mark",true},
                     {"last_error",step==Reply::Initial?"error":"changed-target"}};
    return {{{"ok",true},{"sample",sample},{"capabilities",caps}},
            {step==Reply::Owner?":1.2":":1.1",id,step==Reply::Incident?"new":"old"}};
}
QJsonObject markFake(const SessionTarget&,int,int) asm("__wrap__ZN3ktc7markForERKNS_13SessionTargetEii");
QJsonObject markFake(const SessionTarget &target,int before,int after) {
    ++marks;
    assert(target.owner==(script==Reply::Owner?":1.2":":1.1"));
    assert(target.id==(script==Reply::Session?"B":"A"));
    if (script==Reply::Initial) assert(before==defaultBeforeS && after==defaultAfterS);
    assert(before>=0 && after>=0);
    return {{"message","ok"}};
}
QJsonObject retryFake(const SessionTarget&) asm("__wrap__ZN3ktc8retryForERKNS_13SessionTargetE");
QJsonObject retryFake(const SessionTarget &target) {
    ++retries;
    assert(target.id==(script==Reply::Session?"B":"A"));
    assert(target.incident==(script==Reply::Incident?"new":"old"));
    return {{"message","ok"}};
}
int main(int argc,char **argv) {
    QTemporaryDir home;
    assert(home.isValid());
    qputenv("HOME",home.path().toUtf8());
    qputenv("XDG_RUNTIME_DIR",home.path().toUtf8());
    qputenv("DBUS_SESSION_BUS_ADDRESS","unix:path=/nonexistent");
    qputenv("DBUS_SYSTEM_BUS_ADDRESS","unix:path=/nonexistent");
    QApplication app(argc,argv);
    retarget(Reply::Owner,false);
    retarget(Reply::Session,false);
    retarget(Reply::Session,true);
    retarget(Reply::Incident,true);
    duringRefresh();
    submissionWindow();
    changeWindow();
    disconnect();
    expiry();
    queuedReply();
    recordingGestures();
}
