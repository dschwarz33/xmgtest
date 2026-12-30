#include "control.hpp"
#include "energyeditor.hpp"
#include "helperprotocol.hpp"
#include "telemetry.hpp"
#include "quality.hpp"
#include "sampleclock.hpp"
#include <QTemporaryDir>
#include <QFile>
#include "tachometer.hpp"
#include "oasis_store.hpp"
#include "records.hpp"

#include <QApplication>
#include <QComboBox>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPushButton>
#include <QSpinBox>
#include <QThread>
#include <QTimer>
#include <cassert>
#include <cstdio>
#include <atomic>
#include <ctime>
#include <limits>

namespace {
// Advance Linux's suspend-aware clock without delaying Qt's event loop.
std::atomic<time_t> asleepSeconds{};
}
extern "C" int __real_clock_gettime(clockid_t,timespec *);
extern "C" int __wrap_clock_gettime(clockid_t clock,timespec *stamp) {
    const auto rc=__real_clock_gettime(clock,stamp);
    if (rc==0 && clock==CLOCK_BOOTTIME) stamp->tv_sec+=asleepSeconds.load();
    return rc;
}

namespace {
const QString ticket=QString(32,'a'), id=QString(32,'b'), target="saved:"+id;
const QString label="LCT22002 · …:A1:B2";
constexpr auto script="KTC_TEST_RESPONSE";
constexpr int timeoutMs=3500;

// Run the test executable itself as the CLI. No real ktc or Bluetooth bus.
void expect(const QStringList &args, QJsonObject reply) {
    if (!reply.contains("command")) reply["command"]="oasis";
    if (!reply.contains("version")) reply["version"]=KTC_VERSION;
    if (reply["command"]=="oasis" && !reply.contains("action")) reply["action"]=args.first();
    reply["api"]=ktc::apiVersion;
    if (!reply.contains("ok")) reply["ok"]=true;
    reply["args"]=QJsonArray::fromStringList(args);
    qputenv(script,QJsonDocument(reply).toJson(QJsonDocument::Compact));
}
int fakeCli(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    auto reply=QJsonDocument::fromJson(qgetenv(script)).object();
    const auto wire=app.arguments().mid(1);
    if (!ktc::helper::compatible(wire)) return 2;
    auto operation=wire.mid(ktc::helper::prefixLength);
    if (qEnvironmentVariableIsSet("KTC_TEST_CALLS")) {
        QFile log(qEnvironmentVariable("KTC_TEST_CALLS"));
        if (!log.open(QIODevice::Append)) return 2;
        const auto line=operation.join(" ").toUtf8()+"\n";
        if (log.write(line)!=line.size()) return 2;
    }
    if (operation.value(0)=="profile" && operation.value(5)=="--owner") {
        assert(operation.at(6)==":1.27" && operation.at(7)=="--request");
        reply["request"]=QJsonObject{{"id",operation.at(8)},{"owner",operation.at(6)},
            {"target",operation.at(2)},{"previous",operation.at(4)},{"status","confirmed"},
            {"profile",operation.at(2)}};
        operation.remove(5,4);
    }
    if (operation.takeFirst()!=reply["command"].toString() ||
        reply.take("args")!=QJsonArray::fromStringList(operation)) return 2;
    if (reply.contains("hold")) {
        QFile f(reply.value("hold").toString());
        if (!f.open(QIODevice::Append) || f.write("x")!=1) return 2;
        f.close();
        QThread::msleep(timeoutMs*2);
    }
    std::puts(QJsonDocument(reply).toJson(QJsonDocument::Compact).constData());
    return reply.value("ok").toBool() ? 0 : 1;
}
template<class Predicate>
void until(Predicate ready) {
    QElapsedTimer timer;
    timer.start();
    while (!ready()) {
        assert(timer.elapsed()<timeoutMs);
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
}
void answer(QPushButton *button, QMessageBox::StandardButton choice) {
    assert(button->isEnabled());
    bool shown=false;
    QTimer::singleShot(0,[&] {
        auto *dialog=qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        assert(dialog && dialog->defaultButton()==dialog->button(QMessageBox::Cancel));
        shown=true;
        dialog->button(choice)->click();
    });
    button->click();
    assert(shown);
}
QJsonObject observation(const QString &profile,qint64 stamp=ktc::monotonicUs()) {
    const auto now=ktc::monotonicUs();
    const QJsonObject meta{{"unit","text"},{"source","PowerProfiles"},{"state","valid"},
                           {"mono_us",stamp},{"age_ms",(now-stamp)/ktc::usPerMs}};
    return {{"schema",ktc::telemetrySchema},{"profile",profile},{"mono_us",now},
            {"energy",QJsonObject{{"owner",":1.27"},{"active",profile},{"mono_us",stamp},{"holds",QJsonArray{}}}},
            {"quality",QJsonObject{{"profile",meta}}}};
}
void click(QPushButton *button,QEvent::Type event) {
    const auto pos=button->rect().center();
    const auto global=button->mapToGlobal(pos);
    QMouseEvent press(event,pos,global,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
    QMouseEvent release(QEvent::MouseButtonRelease,pos,global,Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
    QApplication::sendEvent(button,&press);
    QApplication::sendEvent(button,&release);
}
} // namespace

int main(int argc,char **argv) {
    if (argc>1) return fakeCli(argc,argv);
    QApplication app(argc,argv);
    QTemporaryDir temp;
    assert(temp.isValid());
    qputenv("XDG_STATE_HOME",QFile::encodeName(temp.path()));
    qputenv("XDG_CONFIG_HOME",QFile::encodeName(temp.path()));
    const auto calls=temp.filePath("calls");
    qputenv("KTC_TEST_CALLS",QFile::encodeName(calls));
    const auto commands=[&] {
        QFile file(calls);
        assert(file.open(QIODevice::ReadOnly));
        return file.readAll();
    };
    expect({"saved"},{{"saved",false}});
    ktc::Control control(nullptr,app.applicationFilePath());
    auto *page=control.oasisPage();
    auto button=[&](const QString &name)->QPushButton * {
        for (auto *item:page->findChildren<QPushButton *>())
            if (item->text()==name) return item;
        qFatal("Fehlender Schalter %s",qPrintable(name));
    };
    auto *scan=button("Bluetooth-Suche"), *reload=button("Lokal neu laden");
    auto *remember=page->findChild<QPushButton *>("oasisRemember");
    auto *forget=page->findChild<QPushButton *>("oasisForget");
    assert(remember && forget);
    auto *apply=button("Werte senden …"), *probe=button("Verbinden");
    auto *device=page->findChild<QComboBox *>("oasisDevices");
    auto done=[&] {
        assert(control.busy() && !apply->isEnabled() && !scan->isEnabled());
        until([&]{return !control.busy();});
    };
    done();
    assert(scan->isEnabled() && !remember->isEnabled() && !apply->isEnabled() && !probe->isEnabled());
    auto *owner=control.findChild<QLabel *>("fanOwner");
    assert(owner);
    // The capabilities report can arrive after STOP. Neither its cached GET
    // nor its free-form message may reinstate an expired owner.
    QJsonObject caps{{"driver",QJsonObject{{"model_match",true},{"active",true}}},
                     {"control",QJsonObject{{"mode","program"},{"message","Altes Programm"}}},
                     {"message","Veraltete Rückmeldung"}};
    control.updateCooling(caps);
    assert(owner->text().contains("unbestätigt"));
    control.updateFanOwner("Programm bestätigt");
    caps["control"]=QJsonObject{{"mode","mainboard"},{"message","Altes Mainboard"}};
    control.updateCooling(caps);
    assert(owner->text()=="Programm bestätigt");
    control.updateFanOwner("Rückgabe unbestätigt");
    control.updateCooling(caps);
    assert(owner->text()=="Rückgabe unbestätigt");
    control.updateFanOwner("Mainboard bestätigt");
    assert(owner->text()=="Mainboard bestätigt");
    control.updateCooling({{"message","Kein unterstütztes Gerät"}});
    assert(owner->text()=="Kein unterstütztes Gerät");
    auto *profiles=control.profilePage()->findChild<QComboBox*>();
    control.updateProfile({});
    assert(!profiles->isEnabled() && profiles->currentIndex()==-1);
    // A sample may be delivered while the first profile request is in flight.
    const auto pollStart=ktc::monotonicUs()-ktc::usPerMs;
    const auto noValue=[](qint64 rowStamp) {
        const QJsonObject missing{{"source","PowerProfiles"},{"state","unavailable"},{"mono_us",QJsonValue::Null}};
        return QJsonObject{{"schema",ktc::telemetrySchema},{"mono_us",rowStamp},
                           {"quality",QJsonObject{{"profile",missing}}}};
    };
    assert(control.updateProfile(noValue(pollStart+1)).isEmpty());
    const auto arrived=observation("balanced",pollStart);
    assert(control.updateProfile(arrived)=="balanced" && profiles->isEnabled());
    auto failed=noValue(ktc::monotonicUs());
    const QJsonObject error{{"source","PowerProfiles"},{"state","unavailable"},{"mono_us",pollStart+1}};
    failed["quality"]=QJsonObject{{"profile",error}};
    assert(control.updateProfile(failed).isEmpty() && !profiles->isEnabled());
    assert(control.updateProfile(arrived).isEmpty());
    control.updateProfile({});
    const auto expired=ktc::monotonicUs()-(ktc::quality::maxAgeMs("profile")+1)*ktc::usPerMs;
    assert(control.updateProfile(observation("balanced",expired)).isEmpty() && !profiles->isEnabled());
    assert(control.updateProfile(observation("invalid")).isEmpty() && !profiles->isEnabled());
    auto occupied=observation("balanced");
    auto occupiedPower=occupied.value("energy").toObject();
    occupiedPower["holds"]=QJsonArray{QJsonObject{{"ApplicationId","other"}}};
    occupied["energy"]=occupiedPower;
    control.updateProfile(occupied);
    assert(!profiles->isEnabled());
    until([&]{return ktc::monotonicUs()>occupied["mono_us"].toInteger();});
    control.updateProfile(observation("balanced"));
    assert(profiles->isEnabled() && profiles->currentData()=="balanced");
    profiles->setCurrentIndex(profiles->findData("performance"));
    control.updateProfile(observation("balanced"));
    assert(profiles->currentData()=="performance");
    control.updateProfile(observation("power-saver"));
    assert(profiles->currentData()=="power-saver");
    ktc::Tachometer tach(1,nullptr);
    tach.push({{"fans",QJsonObject{{"ktc_xmg fan1",3010}}}});
    assert(tach.accessibleName().isEmpty());
    tach.show();
    assert(tach.accessibleName().contains("3010"));
    tach.hide();
    tach.push({});
    tach.show();
    assert(tach.accessibleName().contains("ohne Messwert"));
    const auto stamp=ktc::monotonicUs();
    QJsonObject slow{{"unit","rpm"},{"age_ms",600},{"state","valid"},{"source","hwmon/ktc_xmg fan1"},
                     {"mono_us",stamp-600*ktc::usPerMs},{"cache_ms",1000}};
    QJsonObject reading{{"schema",ktc::telemetrySchema},{"mono_us",stamp},
                        {"fans",QJsonObject{{"ktc_xmg fan1",3010}}},
                        {"quality",QJsonObject{{"fans.ktc_xmg fan1",slow}}}};
    tach.push(reading);
    assert(tach.accessibleName().contains("ohne Messwert"));
    slow["age_ms"]=0;
    slow["mono_us"]=stamp;
    reading["quality"]=QJsonObject{{"fans.ktc_xmg fan1",slow}};
    tach.push(reading);
    assert(tach.accessibleName().contains("3010"));
    until([&]{return tach.accessibleName().contains("ohne Messwert");});

    const QJsonObject live{{"label",label},{"token",ticket},{"saved",false}};
    const QJsonObject cached{{"label","Alt"},{"saved",false},{"cached_only",true}};
    auto search=[&](QJsonArray found,int lifetime=ktc::lct::selectionSeconds) {
        expect({"scan","5"},{{"devices",found},{"selection_seconds",lifetime}});
        scan->click();
        done();
        assert(!remember->isEnabled() && device->currentIndex()==-1);
    };
    search({live,live,cached});
    assert(!device->count());
    search({live},1);
    device->setCurrentIndex(0);
    assert(remember->isEnabled());
    until([&]{return device->count()==0;});
    assert(!remember->isEnabled());

    search({live,cached});
    assert(device->count()==1 && !probe->isEnabled());
    device->setCurrentIndex(0);
    answer(remember,QMessageBox::Cancel);
    assert(!control.busy() && !probe->isEnabled() && !apply->isEnabled());
    const QJsonObject saved{{"id",id},{"saved",true},{"label",label},{"model","LCT22002"}};
    auto handshake=saved;
    handshake["handshake"]=true;
    handshake["expected_frames"]=0;
    handshake["accepted_frames"]=0;
    handshake["write_state"]="not_sent";
    handshake["write_accepted"]=false;
    handshake["setpoints_verified"]=false;
    handshake["flow_ok"]=true;
    handshake["flow_code"]=2;
    handshake["firmware"]="CoolingSystem FW V1.00.00";
    handshake["connection_retained"]=true;
    expect({"remember",ticket,"--connect","--apply"},handshake);
    answer(remember,QMessageBox::Yes);
    done();
    assert(apply->isEnabled() && probe->isEnabled() && !scan->isEnabled() && device->count()==0);
    answer(apply,QMessageBox::Cancel);
    assert(!control.busy());
    auto sent=handshake;
    sent["write_accepted"]=true;
    sent["write_state"]="accepted";
    sent["accepted_frames"]=3;
    sent["expected_frames"]=3;
    sent["dry_run"]=false;
    sent["setpoints_verified"]=false;
    sent["fan_pct"]=80;
    sent["pump_pct"]=80;
    sent["pump_volts"]=8;
    const QList<QSpinBox *> spins{page->findChild<QSpinBox *>("oasisFan"),page->findChild<QSpinBox *>("oasisPump")};
    for (auto *spin:spins) {assert(spin);spin->setValue(80);}
    const auto before=commands();
    QTimer::singleShot(0,[&] {
        auto *dialog=qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        assert(dialog && dialog->text().count("80 %")==2 && control.busy());
        assert(!apply->isEnabled() && !forget->isEnabled() && !reload->isEnabled());
        apply->click();
        reload->click();
        for (auto *spin:spins) spin->setValue(90);
        dialog->button(QMessageBox::Yes)->click();
    });
    apply->click();
    assert(!control.busy() && apply->isEnabled() && commands()==before);
    for (auto *spin:spins) spin->setValue(80);
    expect({"set",target,"80","80","--apply"},sent);
    answer(apply,QMessageBox::Yes);
    done();
    assert(apply->isEnabled());

    expect({"saved"},saved);
    reload->click();
    done();
    assert(!apply->isEnabled() && probe->isEnabled());
    expect({"connect",target,"--discover","--apply"},handshake);
    probe->click();
    done();
    assert(apply->isEnabled());

    // A failed send or exchanged binding invalidates the previous handshake.
    expect({"set",target,"80","80","--apply"},{{"ok",false}});
    answer(apply,QMessageBox::Yes);
    done();
    assert(!apply->isEnabled());
    auto changed=handshake;
    changed["id"]=QString(32,'c');
    expect({"connect",target,"--discover","--apply"},changed);
    probe->click();
    done();
    assert(!probe->isEnabled() && !apply->isEnabled() && !forget->isEnabled());
    expect({"saved"},saved);
    reload->click();
    done();
    answer(forget,QMessageBox::Cancel);
    assert(!control.busy() && probe->isEnabled());
    expect({"forget",target,"--apply"},{{"saved",false}});
    answer(forget,QMessageBox::Yes);
    done();
    assert(scan->isEnabled() && !probe->isEnabled() && !apply->isEnabled());

    // Even after a fresh profile update an incompatible helper stays locked.
    expect({"saved"},{{"saved",false},{"version","0.10.0"}});
    reload->click();
    done();
    auto *profileButton=control.profilePage()->findChild<QPushButton*>();
    control.updateProfile(observation("balanced"));
    profiles->setCurrentIndex(profiles->findData("performance"));
    assert(!profileButton->isEnabled() && !scan->isEnabled() && reload->isEnabled());
    profileButton->click();
    assert(!control.busy());
    expect({"saved"},{{"saved",false}});
    reload->click();
    done();
    assert(profileButton->isEnabled());
    expect({"set","performance","--from","balanced","--apply"},{{"command","profile"},{"profile","performance"}});
    profileButton->click();
    profileButton->click();
    assert(!profileButton->isEnabled() && !profiles->isEnabled());
    done();
    assert(commands().count("profile set")==1 && profiles->currentData()=="performance");
    // The row is fresh, but its underlying D-Bus poll began before the confirmation.
    const auto old=observation("balanced",ktc::monotonicUs()-500*ktc::usPerMs);
    assert(ktc::quality::usable(old,"profile"));
    assert(control.updateProfile(noValue(ktc::monotonicUs()))=="performance");
    assert(control.updateProfile(old)=="performance" && profiles->currentData()=="performance");
    const auto beforeTimeout=observation("balanced");
    profiles->setCurrentIndex(profiles->findData("balanced"));
    const auto log=temp.filePath("attempts");
    expect({"set","balanced","--from","performance","--apply"},{{"command","profile"},{"hold",log}});
    profileButton->click();
    until([&]{return QFile::exists(log);});
    auto *deadline=control.findChild<QTimer*>("helperDeadline");
    assert(deadline && deadline->isActive());
    deadline->start(1);
    done();
    assert(!profileButton->isEnabled() && !profiles->isEnabled() && reload->isEnabled());
    expect({"saved"},{{"saved",false}});
    reload->click();
    done();
    assert(control.updateProfile(beforeTimeout).isEmpty());
    assert(!profiles->isEnabled() && !profileButton->isEnabled());
    profileButton->click();
    assert(!control.busy() && commands().count("profile set")==2);
    assert(control.updateProfile(observation("balanced"))=="balanced" && profiles->isEnabled());
    profiles->setCurrentIndex(profiles->findData("performance"));
    assert(profileButton->isEnabled());
    QFile count(log);
    assert(count.open(QIODevice::ReadOnly) && count.readAll()=="x");

    QJsonObject firmware{{"can_control",true},{"profile","balanced"},{"interface","mock"},
                         {"profile_boot_us",ktc::sample_clock::readUs(CLOCK_BOOTTIME)},
                         {"profile_mono_us",ktc::monotonicUs()}};
    control.updateCooling(firmware);
    QPushButton *toggle=nullptr;
    for (auto *item:control.findChildren<QPushButton *>())
        if (item->text()=="Kühlprofil cool aktivieren") toggle=item;
    assert(toggle && toggle->isEnabled());
    auto cool=firmware;
    cool["command"]="fans";
    cool["profile"]="cool";
    cool["confirmed"]=true;
    expect({"set","cool","--from","balanced","--apply"},cool);
    control.show();
    QCoreApplication::processEvents();
    click(toggle,QEvent::MouseButtonPress);
    done();
    control.updateCooling(firmware);
    assert(!toggle->isEnabled() && toggle->text()=="Zurück zu balanced");
    click(toggle,QEvent::MouseButtonDblClick);
    toggle->click();
    until([&]{return toggle->isEnabled();});
    assert(!control.busy() && commands().count("fans set")==1 && toggle->text()=="Zurück zu balanced");
    const auto fanAttempts=temp.filePath("fan-attempts");
    expect({"set","balanced","--from","cool","--apply"},{{"command","fans"},{"hold",fanAttempts}});
    toggle->click();
    until([&]{return QFile::exists(fanAttempts);});
    deadline->start(1);
    done();
    assert(!toggle->isEnabled() && profiles->isEnabled());
    expect({"saved"},{{"saved",false}});
    reload->click();
    done();
    control.updateCooling(firmware);
    assert(!toggle->isEnabled() && commands().count("fans set")==2);
    firmware["profile_boot_us"]=ktc::sample_clock::readUs(CLOCK_BOOTTIME);
    firmware["profile_mono_us"]=ktc::monotonicUs();
    control.updateCooling(firmware);
    until([&]{return toggle->isEnabled();});
    assert(toggle->text()=="Kühlprofil cool aktivieren");
    // A held press cannot follow a profile switch or a new firmware target.
    const auto fanCommands=commands();
    const auto mouse=[toggle](QEvent::Type type) {
        const auto pos=toggle->rect().center();
        QMouseEvent event(type,pos,toggle->mapToGlobal(pos),Qt::LeftButton,
                          type==QEvent::MouseButtonPress?Qt::LeftButton:Qt::NoButton,Qt::NoModifier);
        QApplication::sendEvent(toggle,&event);
    };
    const auto freshFirmware=[&] {
        until([&]{return ktc::monotonicUs()>firmware["profile_mono_us"].toInteger();});
        firmware["profile_boot_us"]=ktc::sample_clock::readUs(CLOCK_BOOTTIME);
        firmware["profile_mono_us"]=ktc::monotonicUs();
        return firmware;
    };
    const auto refreshFirmware=[&](const QString &profile,const QString &interface) {
        firmware["profile"]=profile;
        firmware["interface"]=interface;
        control.updateCooling(freshFirmware());
    };
    mouse(QEvent::MouseButtonPress);
    assert(toggle->isDown());
    refreshFirmware("cool","mock");
    assert(toggle->text()=="Zurück zu balanced" && toggle->isEnabled());
    mouse(QEvent::MouseButtonRelease);
    assert(!control.busy() && commands()==fanCommands);
    mouse(QEvent::MouseButtonPress);
    assert(toggle->isDown());
    refreshFirmware("cool","other");
    refreshFirmware("cool","mock");
    mouse(QEvent::MouseButtonRelease);
    assert(!control.busy() && commands()==fanCommands);
    refreshFirmware("balanced","mock");
    const auto oldProfile=observation("balanced");
    const auto oldStamp=oldProfile["mono_us"].toInteger();
    until([&]{return ktc::monotonicUs()>oldStamp;});
    const auto verifiedAt=ktc::monotonicUs();
    assert(control.temporaryProfile("performance",verifiedAt));
    assert(!control.temporaryProfile("balanced",verifiedAt));
    assert(control.updateProfile(oldProfile)=="performance");
    until([&]{return ktc::monotonicUs()>verifiedAt;});
    assert(control.temporaryProfile({},ktc::monotonicUs()));
    assert(control.updateProfile(oldProfile).isEmpty());

    // Exercise the same editor used in the tray with synthetic fan feedback.
    // Both AC and battery request the already active profile, so no bus
    // operation is expected or permitted.
    assert(qputenv("XDG_CONFIG_HOME",temp.path().toUtf8()));
    assert(qputenv("DBUS_SYSTEM_BUS_ADDRESS","unix:path=/invalid"));
    // The tray receives every sample even with no visible editor and no
    // refreshLabels call. A power-only choice must never ask for a fan curve.
    const ktc::apps::Rule onlyPower{"Power","","performance","performance",false,std::nullopt};
    assert(ktc::apps::save({},{onlyPower}).isEmpty());
    {
        ktc::EnergyEditor hidden;
        hidden.bindRules(&control,[](const auto &,quint64)->bool {assert(false);return false;},
                         [](quint64){assert(false);});
        hidden.observe(observation("performance"),false);
        hidden.findChild<QPushButton *>("startApplicationProfile")->click();
        assert(hidden.active() && control.profileBusy() && !profileButton->isEnabled());
        const auto committedStamp=ktc::monotonicUs();
        until([&]{return ktc::monotonicUs()>committedStamp;});
        hidden.observe(observation("balanced"),false);
        assert(!hidden.active() && !control.profileBusy());
    }
    const ktc::apps::Rule preset{"Test","","performance","performance",false,ktc::curve::early()};
    assert(ktc::apps::save({onlyPower},{preset}).isEmpty());
    ktc::EnergyEditor editor;
    auto *start=editor.findChild<QPushButton *>("startApplicationProfile");
    auto *stop=editor.findChild<QPushButton *>("stopApplicationProfile");
    assert(start && stop && !start->isEnabled() && !stop->isEnabled());
    int starts=0,stops=0;
    quint64 profileToken=0;
    bool reject=false;
    editor.bindRules(&control,[&](const auto &c,quint64 token) {
        assert(!start->isEnabled() && stop->isEnabled() && editor.active());
        start->click();
        ++starts;
        assert(c==preset.cooling && token>profileToken);
        profileToken=token;
        if (reject) editor.coolingEnded(token);
        return !reject;
    },[&](quint64 token) {
        assert(token==profileToken && !editor.active());
        ++stops;
        editor.coolingEnded(token);
    });
    editor.observe(observation("performance"),true);
    start->click();
    assert(!starts);
    editor.observe(observation("performance"),false);
    start->click();
    start->click();
    assert(editor.active() && starts==1);
    editor.coolingEnded(profileToken+1);
    assert(editor.active());
    stop->click();
    stop->click();
    assert(!editor.active() && stops==1);
    start->click();
    assert(starts==2 && editor.active());
    editor.coolingEnded(profileToken-1);
    assert(editor.active());
    editor.coolingEnded(profileToken);
    assert(!editor.active() && stops==1);
    reject=true;
    start->click();
    assert(!editor.active() && starts==3 && stops==1);
    reject=false;
    start->click();
    assert(editor.active() && starts==4);
    const auto committed=ktc::monotonicUs();
    until([&]{return ktc::monotonicUs()>committed;});
    editor.observe(observation("balanced"),false);
    assert(!editor.active() && stops==2);
    editor.observe(observation("performance"),false);
    start->click();
    editor.shutdown();
    editor.shutdown();
    assert(!editor.active() && starts==5 && stops==3);
    // Both queued sensor results and helper replies can cross suspend even
    // when the GUI receives them well before its awake-time timer expires.
    // Even a short suspend revokes a press if the profile name stays unchanged.
    control.updateCooling(freshFirmware());
    mouse(QEvent::MouseButtonPress);
    assert(toggle->isDown());
    asleepSeconds+=std::chrono::seconds{1}.count();
    control.updateCooling(freshFirmware());
    mouse(QEvent::MouseButtonRelease);
    assert(!control.busy() && toggle->isEnabled() && commands()==fanCommands);
    const auto delayed=freshFirmware();
    const auto previousCalls=commands().count("fans set");
    const auto sleep=std::chrono::duration_cast<std::chrono::seconds>(std::chrono::minutes{1});
    asleepSeconds+=sleep.count();
    control.updateCooling(delayed);
    assert(!toggle->isEnabled());
    toggle->click();
    assert(!control.busy() && commands().count("fans set")==previousCalls);
    auto missing=freshFirmware();
    missing.remove("profile_boot_us");
    control.updateCooling(missing);
    assert(!toggle->isEnabled());
    auto future=freshFirmware();
    future["profile_boot_us"]=std::numeric_limits<qint64>::max();
    control.updateCooling(future);
    assert(!toggle->isEnabled());
    control.updateCooling(freshFirmware());
    until([&]{return toggle->isEnabled();});
    expect({"set","cool","--from","balanced","--apply"},cool);
    toggle->click();
    assert(control.busy());
    asleepSeconds+=sleep.count();
    done();
    assert(commands().count("fans set")==previousCalls+1);
    assert(toggle->text()=="Kühlprofil nicht verfügbar");
    assert(!toggle->isEnabled());
    control.updateCooling(freshFirmware());
    until([&]{return toggle->isEnabled();});
    assert(toggle->text()=="Kühlprofil cool aktivieren");
    control.shutdown();
    assert(!profileButton->isEnabled() && !toggle->isEnabled() && !reload->isEnabled());
    return 0;
}
