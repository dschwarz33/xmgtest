#include "oasis_curve_editor.hpp"
#include "oasis_profiles.hpp"
#include "curve_autosave.h"
#include "oasis_curve_view_limits.h"
#include "oasis_protocol.hpp"
#include "telemetry.hpp"
#include "language.hpp"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QElapsedTimer>
#include <QThread>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPushButton>
#include <QSpinBox>
#include <QTemporaryDir>
#include <barrier>
#include <cassert>
#include <thread>
#include <limits>

namespace {
using namespace ktc::oasis_curve;
// Simulated timestamps start after the entire validity window.
constexpr qint64 originMs=5000;
// The hardware-free fixture uses the monitor's 500 ms GUI cadence.
constexpr qint64 tickMs=500;

QJsonObject row(qint64 elapsedMs,double cpu=60,double gpu=50) {
    const auto at=(originMs+elapsedMs)*ktc::usPerMs;
    const auto metadata=[at](const char *name) {
        return QJsonObject{{"unit","°C"},{"state","valid"},{"source",name},{"mono_us",at},{"age_ms",0}};
    };
    return {{"schema",ktc::telemetrySchema},{"session_id","session"},{"boot_id","boot"},
            {"segment",0},{"seq",elapsedMs+1},{"mono_us",at},{"cpu_c",cpu},{"gpu_c",gpu},
            {"quality",QJsonObject{{"cpu_c",metadata("hwmon/CPU")},{"gpu_c",metadata("NVML")}}}};
}

void metadata(QJsonObject &sample,const QString &sensor,const QString &field,QJsonValue value) {
    auto quality=sample.value("quality").toObject();
    auto entry=quality.value(sensor).toObject();
    entry[field]=value;
    quality[sensor]=entry;
    sample["quality"]=quality;
}

std::optional<Duty> step(Controller &control,qint64 elapsedMs,double cpu=60,double gpu=50) {
    return control.update({},row(elapsedMs,cpu,gpu),(originMs+elapsedMs)*ktc::usPerMs,originMs+elapsedMs);
}

void curves() {
    const Curve balanced;
    assert(valid(balanced));
    assert(valid({limits::quietFan,limits::quietPump}) && valid({limits::earlyFan,limits::earlyPump}));
    assert((preview(balanced,35)==Duty{50,60}));
    assert((preview(balanced,45)==Duty{52,62}));
    assert((preview(balanced,55)==Duty{59,68}));
    assert((preview(balanced,65)==Duty{70,78}));
    assert((preview(balanced,85)==Duty{100,100}));
    assert((preview(balanced,120)==Duty{100,100}));
    for (double c:{-1.0,0.0,limits::maximumSensorC+1,std::numeric_limits<double>::quiet_NaN(),
                   std::numeric_limits<double>::infinity()}) assert(!preview(balanced,c));
    auto bad=balanced;
    bad.fan.front()=ktc::lct::minFan-1;
    assert(!valid(bad) && !preview(bad,70));
    bad=balanced;
    bad.pump.front()=ktc::lct::minPump-1;
    assert(!valid(bad));
    bad=balanced;
    bad.pump[1]=bad.pump[2]+1;
    assert(!valid(bad));
    bad=balanced;
    bad.fan.back()=ktc::lct::maxDuty-1;
    assert(!valid(bad));
}

void qualityAndContinuity() {
    const auto now=originMs*ktc::usPerMs;
    const auto ageLimit=ktc::curve::maxAgeMs*ktc::usPerMs;
    assert(hottest(row(0),now)==60);
    assert(hottest(row(0,40,70),now)==70);
    assert(hottest(row(0),now+ageLimit)==60);
    assert(!hottest(row(0),now+ageLimit+1));
    assert(!hottest(row(0),now-1));
    assert(!hottest(row(0),std::numeric_limits<qint64>::max()));
    for (const auto *key:{"cpu_c","gpu_c"}) {
        auto stale=row(0);
        metadata(stale,key,"mono_us",now-ageLimit);
        metadata(stale,key,"age_ms",ktc::curve::maxAgeMs);
        assert(hottest(stale,now)==60 && !hottest(stale,now+1));
        metadata(stale,key,"cache_ms",1);
        assert(!hottest(stale,now));
        auto invalid=row(0);
        metadata(invalid,key,"state","stale");
        assert(!hottest(invalid,now));
        invalid=row(0);
        metadata(invalid,key,"unit","W");
        assert(!hottest(invalid,now));
        invalid=row(0);
        metadata(invalid,key,"age_ms",1);
        assert(!hottest(invalid,now));
        invalid=row(0);
        invalid.remove(key);
        assert(!hottest(invalid,now));
        invalid[key]=0;
        assert(!hottest(invalid,now));
        invalid[key]=131;
        assert(!hottest(invalid,now));
        invalid[key]=70;
        invalid.remove("quality");
        invalid.remove("schema");
        assert(!hottest(invalid,now));
    }
    const auto reject=[](QJsonObject next,qint64 bootOffset=tickMs) {
        Controller c;
        assert(step(c,0));
        assert(!c.update({},next,now+tickMs*ktc::usPerMs,originMs+bootOffset));
        assert(c.failed() && !step(c,tickMs+tickMs));
        c.reset();
        assert(!c.failed() && step(c,0));
    };
    reject(row(0));
    reject(row(tickMs),tickMs+300);
    reject(row(tickMs),-1);
    reject(row(tickMs),std::numeric_limits<qint64>::max()-originMs);
    for (const auto *key:{"cpu_c","gpu_c","quality","session_id","boot_id","segment","seq","mono_us"}) {
        auto next=row(tickMs);
        next.remove(key);
        reject(next);
    }
    for (const auto *key:{"session_id","boot_id"}) {
        auto next=row(tickMs);
        next[key]="another";
        reject(next);
    }
    for (const auto *key:{"segment","seq"}) {
        auto next=row(tickMs);
        next[key]=1;
        reject(next);
    }
    auto older=row(tickMs);
    metadata(older,"gpu_c","mono_us",now-ktc::usPerMs);
    metadata(older,"gpu_c","age_ms",tickMs+1);
    reject(older);
    Controller gap;
    assert(step(gap,0) && !step(gap,ktc::curve::maxAgeMs+1) && gap.failed());
    Controller changed;
    assert(step(changed,0));
    assert(!changed.update({limits::quietFan,limits::quietPump},row(tickMs),
                           now+tickMs*ktc::usPerMs,originMs+tickMs) && changed.failed());
}

void rateAndFilter() {
    const auto period=limits::minimumPeriod.count();
    Controller c;
    const auto first=step(c,0);
    assert((first==Duty{63,72}));
    c.sent(*first,originMs);
    for (qint64 t=tickMs;t<period;t+=tickMs) assert(!step(c,t,40,85));
    assert(!step(c,period-1,40,85));
    auto full=step(c,period,40,85);
    assert((full==Duty{100,100}));
    c.sent(*full,originMs+period);
    for (qint64 t=tickMs;t<period;t+=tickMs) assert(!step(c,period+t,40,40));
    // The median still contains two hot readings on the first cold tick.
    const auto reduced=step(c,period+period,40,40);
    assert((reduced==Duty{81,81}));
    assert(!c.failed());

    c.reset();
    c.sent(*first,originMs);
    assert(c.failed());
    c.reset();
    assert(step(c,0));
    c.sent(*first,originMs+1);
    assert(c.failed());
    c.reset();
    assert(step(c,0));
    c.sent(*full,originMs);
    assert(c.failed());
    c.reset();
    assert(step(c,0));
    c.sent(*first,originMs);
    c.sent(*first,originMs);
    assert(c.failed());

    c.reset();
    assert(step(c,0));
    c.sent(*first,originMs);
    for (qint64 t=tickMs;t<=period;t+=tickMs) assert(!step(c,t,60));
    assert(!step(c,period+tickMs,80));
    assert(!step(c,period+tickMs*2,60));
    assert(!step(c,period+tickMs*3,60));
    assert(!step(c,period+tickMs*4,80));
    // Two of the last three inputs are now hot. A skipped dispatch is not a send.
    assert(step(c,period+tickMs*5,80)==preview({},80));
    assert(step(c,period+tickMs*6,80)==preview({},80));
    assert(!c.failed());

    c.reset();
    const auto warm=step(c,0,70);
    assert(warm);
    c.sent(*warm,originMs);
    for (qint64 t=tickMs;t<=period;t+=tickMs) assert(!step(c,t,68));
    assert(!step(c,period+tickMs,71));
    assert(!step(c,period+tickMs*2,71));
    assert(!c.failed());

    c.reset();
    const auto nearlyFull=step(c,0,84);
    assert((nearlyFull==Duty{99,100}));
    c.sent(*nearlyFull,originMs);
    for (qint64 t=tickMs;t<period;t+=tickMs) assert(!step(c,t,84));
    assert(step(c,period,85)==full && !c.failed());
}

void pointer(QWidget *plot,QEvent::Type type,int duty) {
    const auto rect=QRectF(plot->rect()).adjusted(view::left,view::top,-view::right,-view::bottom);
    const auto x=rect.left()+rect.width()*(60-limits::temperatures.front())/
                 (limits::temperatures.back()-limits::temperatures.front());
    const auto y=rect.bottom()-rect.height()*(duty-ktc::lct::minFan)/(ktc::lct::maxDuty-ktc::lct::minFan);
    const QPointF pos(x,y);
    QMouseEvent event(type,pos,plot->mapToGlobal(pos),type==QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                      type==QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(plot,&event);
}

void savedProfiles(const QTemporaryDir &folder) {
    const Curve quiet{limits::quietFan,limits::quietPump};
    const Profiles day{{"Tag",{}}},night{{"Nacht",quiet}};
    assert(savedDraftMatches({}) && !savedDraftMatches(quiet));
    assert(profiles()==Profiles{} && startup()==Startup{});
    assert(!saveProfiles({},{{" Leer ",{}}}));
    assert(!saveProfiles({},{{QString(maxProfileChars+1,'x'),{}}}));
    Profiles many;
    for (int i=0;i<=maxProfiles;++i) many[QString::number(i)]=quiet;
    assert(!saveProfiles({},many));
    auto invalid=quiet;
    invalid.pump.back()=0;
    assert(!saveProfiles({},{{"Ungueltig",invalid}}));
    std::barrier start(2);
    bool first=false,second=false;
    {
        std::jthread a([&]{start.arrive_and_wait();first=saveProfiles({},day);});
        std::jthread b([&]{start.arrive_and_wait();second=saveProfiles({},night);});
    }
    assert(first!=second && profiles()==(first?day:night));
    const auto current=profiles();
    assert(current && !saveProfiles({},day) && saveProfiles(*current,{}));
    const Startup next{"saved:"+QString(32,'b'),quiet};
    assert(!saveStartup({},{next.target,invalid}));
    assert(saveStartup({},next) && !saveStartup({},{}) && startup()==next);
    assert(saveStartup(next,{}));
    for (const auto *name:{"oasis-start.json","oasis-profiles.json"}) {
        QFile broken(folder.filePath("KeyTempControl/"+QString(name)));
        assert(broken.open(QIODevice::WriteOnly|QIODevice::Truncate));
        assert(broken.write("{")==1);
    }
    assert(!profiles() && !startup());
    assert(!saveProfiles({},day) && !saveStartup({},next));
}

void concurrentDrafts() {
    using namespace ktc::curve_draft;
    const File file("test-concurrent.json");
    const auto original=file.read();
    assert(original && original->bytes.isEmpty());
    const auto race=[&](Snapshot expected) {
        std::barrier start(2);
        std::optional<Snapshot> first,second;
        {
            std::jthread a([&]{
                start.arrive_and_wait();
                first=file.publish(expected,R"({"duty":70})");
            });
            std::jthread b([&]{
                start.arrive_and_wait();
                second=file.publish(expected,R"({"duty":80})");
            });
        }
        assert(first.has_value()!=second.has_value());
        const auto winner=first ? first : second;
        assert(file.read()==winner);
        return *winner;
    };
    const auto published=race(*original);
    // Initial creation and replacement must each have just one winner.
    race(published);
    assert(!file.publish(published,R"({"duty":90})"));
}

void editor(const QTemporaryDir &folder) {
    Editor editor;
    editor.resize(820,440);
    editor.show();
    QApplication::processEvents();
    const auto file=folder.filePath("KeyTempControl/oasis-curves.json");
    assert(!QFile::exists(file));
    const auto button=[&editor](const char *name) {
        const auto control=editor.findChild<QPushButton *>(name);
        assert(control);
        return control;
    };
    const auto box=[&editor](const char *name) {
        const auto control=editor.findChild<QSpinBox *>(name);
        assert(control);
        return control;
    };
    auto *plot=editor.findChild<QWidget *>("oasisCurvePlot");
    assert(plot && editor.curve()==Curve{});
    assert(editor.summary().contains("Lüfter") && editor.summary().contains("Pumpe"));
    editor.setTemperature(65);
    const auto live=editor.findChild<QLabel *>("notice");
    assert(live && live->text().contains("70 %") && live->text().contains("78 %"));
    editor.setTemperature({});
    assert(!live->text().contains("%"));
    editor.setTemperature(std::numeric_limits<double>::quiet_NaN());
    assert(!live->text().contains("%"));
    assert(!box("oasisFan85")->isEnabled() && !box("oasisPump85")->isEnabled());
    assert(box("oasisFan40")->minimum()==50 && box("oasisPump40")->minimum()==60);
    pointer(plot,QEvent::MouseButtonPress,63);
    pointer(plot,QEvent::MouseMove,65);
    pointer(plot,QEvent::MouseMove,67);
    pointer(plot,QEvent::MouseButtonRelease,70);
    assert(editor.curve().fan[2]==70 && editor.curve().pump[2]==72);
    button("oasisCurveUndo")->click();
    assert(editor.curve()==Curve{} && !button("oasisCurveUndo")->isEnabled());
    button("oasisPumpCurve")->click();
    pointer(plot,QEvent::MouseButtonPress,72);
    pointer(plot,QEvent::MouseButtonRelease,99);
    assert(editor.curve().pump[2]==83 && editor.curve().fan[2]==63);
    button("oasisCurveUndo")->click();
    pointer(plot,QEvent::MouseButtonPress,72);
    editor.setLocked(true);
    assert(!box("oasisFan50")->isEnabled() && !box("oasisPump60")->isEnabled());
    for (const auto *name:{"oasisCurveSave","oasisCurveLoad"})
        assert(!editor.findChild<QPushButton *>(name));
    for (const auto *name:{"oasisCurveUndo","oasisCurveEarly"}) {
        assert(!button(name)->isEnabled());
        button(name)->click();
    }
    box("oasisPump60")->setValue(73);
    assert(box("oasisPump60")->value()==72 && !QFile::exists(file));
    editor.setLocked(false);
    pointer(plot,QEvent::MouseMove,80);
    pointer(plot,QEvent::MouseButtonRelease,80);
    assert(editor.curve()==Curve{});
    // Locking cancels any in-progress text that was not part of the confirmed snapshot.
    auto *field=box("oasisFan60");
    field->setFocus();
    field->findChild<QLineEdit *>()->setText("66 %");
    editor.setLocked(true);
    assert(editor.curve()==Curve{} && field->value()==63 && field->text()=="63 %");
    editor.setLocked(false);
    box("oasisFan60")->setValue(66);
    box("oasisPump60")->setValue(69);
    const auto saved=editor.curve();
    assert(saved.fan[2]==66 && saved.pump[2]==69 && !QFile::exists(file));
    const auto waitFor=[](const Editor &subject,const QString &message) {
        constexpr int intervalMs=5,timeoutMs=3000;
        const auto *label=subject.findChild<QLabel *>("oasisCurveSaveStatus");
        assert(label);
        QElapsedTimer elapsed;
        elapsed.start();
        while (!label->text().contains(message) && !elapsed.hasExpired(timeoutMs)) {
            QApplication::processEvents();
            QThread::msleep(intervalMs);
        }
        assert(label->text().contains(message));
    };
    waitFor(editor,"Lokal gespeichert");
    assert(QFile::exists(file));
    Editor next;
    assert(next.curve()==saved);
    button("oasisCurveQuiet")->click();
    assert(editor.curve().fan==limits::quietFan);
    button("oasisCurveUndo")->click();
    assert(editor.curve()==saved);
    button("oasisCurveEarly")->click();
    assert(editor.curve().pump==limits::earlyPump);
    button("oasisCurveUndo")->click();
    assert(editor.curve()==saved);
    // A close before the debounce timer expires flushes the latest edit.
    {
        Editor writer;
        writer.findChild<QPushButton *>("oasisCurveEarly")->click();
        writer.findChild<QPushButton *>("oasisCurveQuiet")->click();
    }
    // A stale editor must not overwrite a newer, even perfectly valid file.
    next.findChild<QPushButton *>("oasisCurveEarly")->click();
    waitFor(next,"nicht gespeichert");
    assert(Editor{}.curve().fan==limits::quietFan);
    const auto refuseInvalid=[&] {
        assert(!savedDraftMatches({}));
        Editor unsafe;
        assert(unsafe.curve()==Curve{});
        unsafe.findChild<QPushButton *>("oasisCurveEarly")->click();
        waitFor(unsafe,"nicht gespeichert");
    };
    QFile config(file);
    assert(config.open(QIODevice::ReadOnly));
    const auto bytes=config.readAll();
    config.close();
    assert(!bytes.contains("enable") && !bytes.contains("address"));
    auto data=QJsonDocument::fromJson(bytes).object();
    data["autostart"]=true;
    for (const auto &invalid:{QJsonDocument(data).toJson(),QByteArray("{"),QByteArray(limits::fileBytes+1,'x')}) {
        assert(config.open(QIODevice::WriteOnly|QIODevice::Truncate));
        assert(config.write(invalid)==invalid.size());
        config.close();
        refuseInvalid();
        assert(config.open(QIODevice::ReadOnly) && config.readAll()==invalid);
        config.close();
    }
    assert(config.remove());
    const auto sentinel=folder.filePath("private");
    QFile other(sentinel);
    assert(other.open(QIODevice::WriteOnly));
    assert(other.write(bytes)==bytes.size());
    other.close();
    assert(QFile::link(sentinel,file));
    refuseInvalid();
    assert(QFileInfo(file).isSymLink());
    assert(other.open(QIODevice::ReadOnly) && other.readAll()==bytes);
    assert(QFile::remove(file));
    assert(::mkfifo(QFile::encodeName(file).constData(),ktc::curve_draft::filePermissions)==0);
    refuseInvalid();
    assert(!QFileInfo(file).isFile());
    ui::english=true;
    Editor english;
    assert(english.summary().contains("Pump") && english.summary().contains("Fan"));
}
}

int main(int argc,char **argv) {
    QTemporaryDir folder;
    if (!folder.isValid() || !qputenv("XDG_CONFIG_HOME",folder.path().toUtf8())) return 1;
    QApplication app(argc,argv);
    curves();
    qualityAndContinuity();
    rateAndFilter();
    concurrentDrafts();
    savedProfiles(folder);
    editor(folder);
}
