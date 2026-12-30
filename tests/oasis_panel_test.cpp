#include "oasis_panel.hpp"
#include "oasis_preferences.hpp"
#include <QCheckBox>
#include <QSpinBox>
#include "oasis_curve_editor.hpp"
#include "oasis_feedback.hpp"
#include "oasis_panel_limits.h"
#include "sampleclock.hpp"
#include "telemetry.hpp"
#include <QApplication>
#include <QComboBox>
#include <QFile>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include "oasis_profiles.hpp"
#include <QInputDialog>
#include <QTemporaryDir>
#include <QThreadPool>
#include <QTimer>
#include <cassert>

namespace {
using namespace ktc;
using namespace ktc::oasis_panel;
const QString id(32,'a'),target="saved:"+id;
QJsonObject bindingReply() {
    return {{"ok",true},{"saved",true},{"model","LCT22002"},{"label","LCT22002 · …:AB:CD"},{"id",id}};
}
QJsonObject status(int flow=2) {
    auto response=bindingReply();
    response["handshake"]=true;
    response["connection_retained"]=true;
    response["firmware"]="MCU F/W Version: 2.0.0.4";
    response["flow_code"]=flow;
    response["flow_ok"]=flow==2;
    response["setpoints_verified"]=false;
    response["accepted_frames"]=0;
    response["expected_frames"]=0;
    response["write_state"]="not_sent";
    response["write_accepted"]=false;
    return response;
}
QJsonObject delivery(const QStringList &args) {
    auto reply=status();
    const auto action=args.at(actionIndex);
    const bool led=action=="led";
    reply["action"]=action;
    reply["accepted_frames"]=led?1:3;
    reply["expected_frames"]=led?1:3;
    reply["write_state"]="accepted";
    reply["write_accepted"]=true;
    reply["dry_run"]=false;
    if (led) {
        reply["led_mode"]=args.at(modeIndex);
        reply["red"]=args.at(redIndex).toInt();
        reply["green"]=args.at(greenIndex).toInt();
        reply["blue"]=args.at(blueIndex).toInt();
        reply["led_verified"]=false;
    } else {
        reply["fan_pct"]=args.at(fanIndex).toInt();
        reply["pump_pct"]=args.at(pumpIndex).toInt();
        reply["pump_volts"]=8;
        reply["sample_boot_ms"]=args.at(stampIndex).toLongLong();
        reply["pre_flow_code"]=2;
    }
    return reply;
}
QJsonObject sample(int sequence=1) {
    const auto at=monotonicUs();
    QJsonObject m{{"unit","°C"},{"state","valid"},{"source","test"},{"mono_us",at},{"age_ms",0}};
    return {{"schema",telemetrySchema},{"session_id","session"},{"boot_id","boot"},{"segment",0},
            {"seq",sequence},{"mono_us",at},{"cpu_c",60},{"gpu_c",70},
            {"quality",QJsonObject{{"cpu_c",m},{"gpu_c",m}}}};
}
void confirm(QAbstractButton *item,std::function<void()> during={},bool agree=true) {
    assert(item && item->isEnabled());
    bool asked=false;
    QTimer::singleShot(0,[&]{
        auto *dialog=qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        assert(dialog && dialog->defaultButton()==dialog->button(QMessageBox::Cancel));
        assert(!item->isEnabled());
        asked=true;
        if (during) during();
        dialog->button(agree?QMessageBox::Yes:QMessageBox::Cancel)->click();
    });
    item->click();
    assert(asked);
}
// Synchronous host with a manually released response barrier. No QProcess or D-Bus.
struct Fixture {
    QStringList pending;
    QList<QStringList> sent;
    OasisPanel panel{nullptr,{
        [this](const QStringList &args){
            assert(pending.isEmpty());
            pending=args;
            panel.ready(false,false);
            return true;
        },
        [this]{
            assert(!pending.isEmpty());
            sent.append(pending);
            panel.dispatched(pending);
        },
        [this]{release();}}};
    QCheckBox *startup=panel.findChild<QCheckBox *>("oasisCurveStartup");
    QCheckBox *link=panel.findChild<QCheckBox *>("oasisAutoConnect");
    QPushButton *start=panel.findChild<QPushButton *>("oasisStart");
    QPushButton *stop=panel.findChild<QPushButton *>("oasisStop");
    QPushButton *led=panel.findChild<QPushButton *>("oasisLedApply");
    QLabel *mode=panel.findChild<QLabel *>("oasisMode");
    QLabel *meter=panel.findChild<QLabel *>("oasisFlow");
    QLabel *transfer=panel.logPage()->findChild<QLabel *>("oasisDelivery");
    explicit Fixture(bool restored=false) {
        assert(panel.logPage()->findChild<QLabel *>("oasisFirmware"));
        assert(panel.findChild<oasis_curve::Editor *>() && startup && link);
        assert(start && stop && led && mode && meter && transfer);
        pending={"oasis","saved"};
        panel.dispatched(pending);
        complete(bindingReply());
        panel.updateSample(sample());
        assert((restored || sent.isEmpty()) && !start->isEnabled() && !stop->isEnabled() && !led->isEnabled());
    }
    void release() {
        assert(!pending.isEmpty());
        pending.clear();
        panel.ready(true,true);
    }
    void complete(QJsonObject reply) {
        assert(!pending.isEmpty());
        if (!reply.contains("action")) reply["action"]=pending.at(actionIndex);
        panel.finished(pending,reply);
        release();
    }
    void probe(QJsonObject response=status()) {
        // Preserve the one-shot status path including its non-retained reply.
        pending={"oasis","status",target};
        panel.ready(false,false);
        sent.append(pending);
        panel.dispatched(pending);
        complete(response);
    }
    void connectSaved(QJsonObject response=status()) {
        auto *button=panel.findChild<QPushButton *>("oasisConnect");
        assert(button && button->isEnabled());
        button->click();
        assert(pending==QStringList({"oasis","connect",target,"--discover","--apply"}));
        button->click();
        complete(response);
    }
    void launch() {
        confirm(start,[this]{
            assert(panel.consoleStatus()["phase"]=="confirming");
            start->click();
            led->click();
        });
        assert(pending==QStringList({"oasis","watch",target}) && stop->isEnabled());
        assert(panel.consoleStatus()["phase"]=="starting" && panel.consoleStatus()["busy"]==true);
        complete(status());
        assert(mode->text()=="Aktiv" && !led->isEnabled() && stop->isEnabled());
        assert(panel.consoleStatus()["phase"]=="running" && panel.consoleStatus()["busy"]==false);
    }
    void command() {
        panel.updateSample(sample(2));
        assert(pending.mid(0,5)==QStringList({"oasis","curve",target,"76","83"}));
        assert(pending.at(stampIndex).toLongLong()<=sample_clock::bootMs());
        assert(pending.last()=="--apply");
    }
};
void connectionAutomation() {
    Retry retry;
    assert(retry.due(123) && !retry.due(-1));
    for (const auto wait:retryPeriods) {
        retry.failed(400);
        const auto due=400+std::chrono::duration_cast<std::chrono::milliseconds>(wait).count();
        assert(!retry.due(399) && !retry.due(due-1) && retry.due(due));
    }
    retry.failed(900);
    assert(retry.delaySeconds()==retryPeriods.back().count());
    retry.reset();
    assert(retry.due(901));
    {
        Fixture f;
        auto *automatic=f.panel.findChild<QCheckBox *>("oasisAutoConnect");
        assert(automatic && !automatic->isChecked());
        automatic->click();
        assert(approved(target) && !approved("saved:"+QString(32,'b')));
        f.panel.updateSample(sample(),false);
        assert(f.pending.isEmpty());
        f.panel.updateSample(sample(2));
        const auto connect=QStringList{"oasis","connect",target,"--discover","--apply"};
        assert(f.pending==connect);
        assert(f.panel.consoleStatus()["connecting"]==true);
        f.panel.updateSample(sample(3));
        assert(f.sent.size()==1);
        f.complete({{"ok",false},{"failure_stage","connection"}});
        f.panel.updateSample(sample(4));
        assert(f.sent.size()==1 && f.pending.isEmpty());
        assert(f.panel.consoleStatus()["auto_connect"]==true);
        f.connectSaved();
        assert(f.sent.size()==2 && f.panel.consoleStatus()["connected"]==true);
    }
    {
        Fixture lost(true);
        lost.complete({{"ok",false},{"failure_stage","binding"}});
        assert(lost.panel.consoleStatus()["saved"].isNull());
        assert(lost.panel.consoleStatus()["auto_connect"]==false);
        lost.panel.updateSample(sample(2));
        assert(lost.sent.size()==1 && lost.pending.isEmpty());
    }
    Fixture restored(true);
    auto *automatic=restored.panel.findChild<QCheckBox *>("oasisAutoConnect");
    assert(automatic->isChecked() && restored.sent.size()==1);
    automatic->click();
    assert(!approved(target));
    restored.complete(status(1));
    assert(restored.panel.consoleStatus()["auto_connect"]==false);
    restored.panel.updateSample(sample(2));
    assert(restored.sent.size()==1 && restored.pending.isEmpty());
    assert(restored.panel.consoleStatus()["phase"]=="off");
    restored.panel.shutdown();
    restored.panel.updateSample(sample(3));
    assert(restored.sent.size()==1);
}

void firstStart() {
    Fixture f;
    auto disconnected=status();
    disconnected["connection_retained"]=false;
    f.connectSaved(disconnected);
    assert(!f.start->isEnabled() && !f.led->isEnabled());
    auto missing=status();
    missing.remove("flow_code");
    missing["flow_ok"]=QJsonValue::Null;
    f.connectSaved(missing);
    assert(!f.start->isEnabled());
    f.connectSaved(status(1));
    assert(f.start->isEnabled() && f.start->text().contains("Pumpe"));
    auto *pump=f.panel.findChild<QSpinBox *>("oasisPump");
    auto *fan=f.panel.findChild<QSpinBox *>("oasisFan");
    pump->setValue(79);
    fan->setValue(68);
    confirm(f.start,{},false);
    assert(f.pending.isEmpty());
    confirm(f.start,[&]{pump->setValue(81);});
    assert(f.pending.isEmpty());
    confirm(f.start);
    assert(f.pending==QStringList({"oasis","set",target,"68","81","--apply"}));
    auto abnormal=delivery(f.pending);
    abnormal["flow_code"]=1;
    abnormal["flow_ok"]=false;
    f.complete(abnormal);
    assert(f.panel.consoleStatus()["phase"]=="off" && !f.start->isEnabled());
    f.connectSaved(status(1));
    confirm(f.start);
    f.complete(delivery(f.pending));
    assert(f.panel.consoleStatus()["phase"]=="running");
    f.panel.updateSample(sample(2));
    assert(f.pending.isEmpty());
    f.stop->click();
    assert(f.panel.consoleStatus()["phase"]=="off");
    f.connectSaved(status(1));
    confirm(f.start);
    f.stop->click();
    f.complete(delivery(f.pending));
    assert(f.panel.consoleStatus()["phase"]=="off");
}
void curveStartup() {
    using namespace oasis_curve;
    const Startup accepted{target,{}};
    assert(startup()==Startup{} && !saveStartup({},{"invalid",{}}));
    {
        Fixture f;
        assert(!f.startup->isEnabled());
        f.connectSaved();
        assert(!f.startup->isEnabled());
        f.link->click();
        confirm(f.startup,{},false);
        assert(startup()==Startup{} && !f.startup->isChecked());
        confirm(f.startup);
        assert(startup()==accepted && f.startup->isChecked() && f.pending.isEmpty());
        f.panel.updateSample(sample(2));
        assert(f.sent.size()==1 && !f.panel.consoleStatus()["curve_pending"].toBool());
    }
    {
        Fixture f(true);
        assert(f.startup->isChecked() && f.panel.consoleStatus()["curve_pending"]==true);
        assert(f.pending[1]=="connect");
        f.complete(status());
        f.panel.updateSample(sample(2),false);
        assert(f.pending.isEmpty());
        f.panel.updateSample(sample(3));
        assert(f.pending==QStringList({"oasis","watch",target}) && !f.panel.modeOwned());
        f.complete(status());
        f.panel.stopMode();
        assert(f.panel.consoleStatus()["phase"]=="running");
        f.panel.updateSample(sample(4));
        assert(f.pending.mid(0,5)==QStringList({"oasis","curve",target,"76","83"}));
        auto bad=delivery(f.pending);
        bad["write_state"]="partial";
        bad["accepted_frames"]=2;
        bad["write_accepted"]=false;
        bad["ok"]=false;
        f.complete(bad);
        f.panel.updateSample(sample(4));
        assert(f.pending.isEmpty() && f.sent.size()==3 && f.panel.consoleStatus()["phase"]=="off");
    }
    {
        Fixture f(true);
        f.complete(status());
        f.panel.updateSample(sample(2));
        f.complete(status());
        assert(f.panel.consoleStatus()["phase"]=="running");
        f.panel.setModePriority(true);
        f.panel.setModePriority(false);
        f.panel.updateSample(sample(3));
        assert(f.pending.isEmpty() && f.panel.consoleStatus()["phase"]=="off");
        assert(f.startup->isEnabled() && f.startup->isChecked());
    }
    for (const auto &kind:QStringList{"pump","blocked","failed","lost","revoked","manual","reload","stale"}) {
        Fixture f(true);
        if (kind=="blocked") f.panel.setModePriority(true);
        auto response=status(kind=="pump"?1:2);
        if (kind=="lost") response["connection_retained"]=false;
        if (kind=="failed") response={{"ok",false},{"failure_stage","connection"}};
        f.complete(response);
        if (kind=="manual") f.connectSaved();
        if (kind=="reload") {
            f.pending={"oasis","saved"};
            f.panel.dispatched(f.pending);
            f.complete(bindingReply());
            assert(f.panel.consoleStatus()["curve_pending"]==false);
            f.panel.updateSample(sample(2));
            assert(f.pending[1]=="connect");
            f.complete(status());
        }
        f.panel.updateSample(sample(3));
        if (kind=="revoked" || kind=="stale") {
            assert(f.pending[1]=="watch");
            f.complete(status());
            if (kind=="revoked") assert(saveStartup(accepted,{}));
            else f.panel.updateSample({});
        }
        f.panel.updateSample(sample(4));
        assert(f.pending.isEmpty() && f.panel.consoleStatus()["phase"]=="off");
        for (const auto &call:f.sent) assert(call[1]=="connect" || call[1]=="watch");
        if (kind=="revoked") assert(saveStartup({},accepted));
    }
    for (const auto &other:{Startup{"saved:"+QString(32,'b'),{}},
                            Startup{target,{limits::quietFan,limits::quietPump}}}) {
        assert(saveStartup(accepted,other));
        Fixture f(true);
        f.complete(status());
        f.panel.updateSample(sample(2));
        assert(f.pending.isEmpty() && !f.startup->isChecked());
        assert(saveStartup(other,accepted));
    }
    {
        Fixture f(true);
        f.complete(status());
        f.panel.findChild<QPushButton *>("oasisCurveQuiet")->click();
        assert(!f.startup->isChecked() && startup()==Startup{});
        f.panel.findChild<QPushButton *>("oasisCurveBalanced")->click();
        f.panel.updateSample(sample(2));
        assert(!f.startup->isChecked() && f.pending.isEmpty());
        confirm(f.startup);
        f.link->click();
        assert(startup()==Startup{} && !approved(target));
    }
    {
        assert(approve(target,true) && saveStartup({},accepted));
        Fixture f(true);
        f.complete(status());
        confirm(f.panel.findChild<QPushButton *>("oasisForget"));
        assert(f.pending[1]=="forget");
        f.complete({{"ok",true},{"saved",false}});
        assert(startup()==Startup{} && !approved(target) && f.panel.modeTarget().isEmpty());
    }
}
void library() {
    using namespace oasis_curve;
    const Curve quiet{limits::quietFan,limits::quietPump};
    {
        Fixture f;
        f.panel.findChild<QPushButton *>("oasisCurveQuiet")->click();
        auto *save=f.panel.findChild<QPushButton *>("oasisSaveProfile");
        QTimer::singleShot(0,[]{
            auto *dialog=qobject_cast<QInputDialog *>(QApplication::activeModalWidget());
            assert(dialog);
            dialog->setTextValue("Leise am Abend");
            dialog->accept();
        });
        save->click();
        assert(profiles()->value("Leise am Abend")==quiet && f.sent.isEmpty());
        f.panel.findChild<QPushButton *>("oasisCurveBalanced")->click();
    }
    {
        Fixture f;
        auto *names=f.panel.findChild<QComboBox *>("oasisProfiles");
        assert(names && names->count()==1 && f.panel.draft()==Curve{});
        names->activated(0);
        assert(f.panel.draft()==quiet && names->currentText()=="Leise am Abend");
        f.panel.findChild<QPushButton *>("oasisCurveEarly")->click();
        QTimer::singleShot(0,[]{
            auto *dialog=qobject_cast<QInputDialog *>(QApplication::activeModalWidget());
            assert(dialog && dialog->textValue()=="Leise am Abend");
            dialog->reject();
        });
        f.panel.findChild<QPushButton *>("oasisSaveProfile")->click();
        assert(profiles()->value("Leise am Abend")==quiet);
        names->activated(0);
        auto *remove=f.panel.findChild<QPushButton *>("oasisDeleteProfile");
        confirm(remove,{},false);
        assert(names->count()==1);
        confirm(remove);
        assert(names->count()==0 && profiles()==Profiles{} && f.sent.isEmpty());
        f.panel.findChild<QPushButton *>("oasisCurveBalanced")->click();
    }
}
void drafts() {
    const Draft values{72,80,"breathe","#AABBFF"};
    {
        Fixture f;
        f.panel.findChild<QSpinBox *>("oasisFan")->setValue(values.fan);
        f.panel.findChild<QSpinBox *>("oasisPump")->setValue(values.pump);
        f.panel.findChild<QLineEdit *>("oasisRgb")->setText(values.rgb);
        auto *mode=f.panel.findChild<QComboBox *>("oasisEffect");
        mode->setCurrentIndex(mode->findData(values.effect));
        f.panel.shutdown();
        assert(f.sent.isEmpty() && loadDraft()==values);
    }
    {
        Fixture f;
        assert(f.panel.findChild<QSpinBox *>("oasisFan")->value()==values.fan);
        assert(f.panel.findChild<QSpinBox *>("oasisPump")->value()==values.pump);
        assert(f.panel.findChild<QLineEdit *>("oasisRgb")->text()==values.rgb);
        assert(f.panel.findChild<QComboBox *>("oasisEffect")->currentData()==values.effect);
        f.panel.findChild<QLineEdit *>("oasisRgb")->setText("#AA");
        f.panel.findChild<QSpinBox *>("oasisFan")->setValue(73);
        f.panel.shutdown();
        assert(f.sent.isEmpty() && loadDraft()->rgb==values.rgb && loadDraft()->fan==73);
    }
    assert(!saveDraft({0,0,"off","#000000"}));
    assert(!approve("saved:fake",true));
}
void consoleSnapshot() {
    Fixture f;
    const auto initial=f.panel.consoleStatus();
    assert(initial["saved"]==true && initial["model"]=="LCT22002" && initial["phase"]=="off");
    assert(initial["fresh"]==false && initial["age_ms"].isNull() && initial["firmware"].isNull());
    assert(initial["flow_code"].isNull() && initial["flow_ok"].isNull() && initial["last_write"].isNull());
    auto reading=status(0);
    reading["message"]="00:11:22:33:44:55";
    reading["firmware"]="CoolingSystem 00:11:22:33:44:55 V1.00.00";
    reading.remove("connection_retained");
    f.probe(reading);
    const auto observed=f.panel.consoleStatus();
    assert(observed["firmware"]=="1.00.00" && observed["connection_retained"].isNull());
    assert(observed["fresh"]==true && observed["age_ms"].toInteger(-1)>=0);
    assert(observed["flow_code"]==0 && observed["flow_ok"]==false);
    const auto bytes=QJsonDocument(observed).toJson();
    assert(!bytes.contains("00:11:22:33:44:55") && !bytes.contains("AB:CD") && !bytes.contains(id.toUtf8()));
    assert(f.sent.size()==1 && f.pending.isEmpty());
    f.probe();
    f.launch();
    f.command();
    const auto pending=f.panel.consoleStatus();
    assert(pending["busy"]==true && pending["last_write"].isNull());
    f.complete(delivery(f.pending));
    const auto active=f.panel.consoleStatus();
    const auto write=active["last_write"].toObject();
    assert(active["firmware"]=="2.0.0.4" && active["flow_code"]==2 && active["flow_ok"]==true);
    assert(active["connection_retained"]==true && !f.pending.size());
    assert(write["action"]=="curve" && write["write_state"]=="accepted");
    assert(write["accepted_frames"]==3 && write["expected_frames"]==3);
    assert(write["ack_fan_pct"]==76 && write["ack_pump_pct"]==83);
    assert(write["setpoints_verified"]==false && write["age_ms"].toInteger(-1)>=0);
    f.stop->click();
    f.launch();
    const auto watched=f.panel.consoleStatus();
    assert(watched["last_write"].toObject()["age_ms"].toInteger(-1)>=watched["age_ms"].toInteger());
    assert(watched["last_write"].toObject()["ack_fan_pct"]==76 && f.sent.size()==5);
    f.stop->click();
    f.panel.ready(false,true);
    const auto unavailable=f.panel.consoleStatus();
    assert(unavailable["fresh"]==false && unavailable["firmware"].isNull() && unavailable["flow_ok"].isNull());
    f.panel.ready(true,true);
    auto other=status();
    other["id"]=QString(32,'b');
    f.probe(other);
    const auto changed=f.panel.consoleStatus();
    assert(changed["saved"].isNull() && changed["model"].isNull() && changed["last_write"].isNull());
    assert(changed["fresh"]==false && changed["flow_code"].isNull());
    f.panel.dispatched({"oasis","saved"});
    f.panel.finished({"oasis","saved"},{{"ok",true},{"action","saved"},{"saved",false}});
    assert(f.panel.consoleStatus()["saved"]==false);
}
void lighting() {
    Fixture f;
    auto *hex=f.panel.findChild<QLineEdit *>("oasisRgb");
    auto *effect=f.panel.findChild<QComboBox *>("oasisEffect");
    assert(hex && effect);
    hex->setText("#AABBFF");
    assert(!f.led->isEnabled());
    f.probe(status(1));
    assert(f.led->isEnabled() && !f.start->isEnabled() && f.meter->text().contains("Code 1"));
    confirm(f.led,[&]{hex->setText("#0055FF");});
    assert(f.pending.isEmpty() && f.sent.size()==1);
    confirm(f.led);
    assert(f.pending==QStringList({"oasis","led",target,"static","0","85","255","--apply"}));
    auto mismatch=delivery(f.pending);
    mismatch["red"]=42;
    f.complete(mismatch);
    assert(!f.led->isEnabled() && !f.start->isEnabled());
    f.probe();
    effect->setCurrentIndex(effect->findData("off"));
    confirm(f.led);
    assert(f.pending==QStringList({"oasis","led",target,"off","0","0","0","--apply"}));
    f.complete(delivery(f.pending));
    assert(f.transfer->text().contains("1/1") && f.led->isEnabled());
    const auto led=f.panel.consoleStatus()["last_write"].toObject();
    assert(led["action"]=="led" && led["accepted_frames"]==1 && led["expected_frames"]==1);
    assert(led["ack_fan_pct"].isNull() && led["ack_pump_pct"].isNull() && led["setpoints_verified"]==false);
    auto missing=status();
    missing.remove("flow_code");
    missing["flow_ok"]=QJsonValue::Null;
    f.probe(missing);
    assert(f.meter->text().startsWith("Unbekannt") && !f.start->isEnabled());
    const auto unknown=f.panel.consoleStatus();
    assert(unknown["fresh"]==true && unknown["flow_code"].isNull() && unknown["flow_ok"].isNull());
    auto disconnected=status();
    disconnected["connection_retained"]=false;
    f.probe(disconnected);
    assert(!f.start->isEnabled() && f.led->isEnabled());
    auto bad=status();
    bad["flow_ok"]=false;
    f.probe(bad);
    assert(!f.start->isEnabled() && !f.led->isEnabled());
}
void control() {
    Fixture f;
    f.probe();
    confirm(f.start,{},false);
    assert(f.pending.isEmpty());
    confirm(f.start,[&]{f.panel.updateSample({});});
    assert(f.pending.isEmpty() && f.sent.size()==1);
    f.panel.updateSample(sample());
    confirm(f.start);
    f.stop->click();
    assert(!f.stop->isEnabled() && !f.start->isEnabled());
    f.complete(status());
    f.panel.updateSample(sample());
    assert(f.mode->text()=="Aus" && f.sent.size()==2);
    f.launch();
    f.panel.updateSample(sample(1),false);
    assert(f.pending.isEmpty() && f.mode->text()=="Aktiv");
    f.command();
    const auto args=f.pending;
    const auto reply=delivery(args);
    f.panel.finished({"oasis","watch",target},status());
    assert(f.stop->isEnabled() && !f.start->isEnabled());
    f.stop->click();
    f.stop->click();
    assert(!f.stop->isEnabled() && !f.start->isEnabled());
    assert(f.panel.consoleStatus()["phase"]=="stopping" && f.panel.consoleStatus()["busy"]==true);
    f.complete(reply);
    assert(f.mode->text()=="Aus" && f.transfer->text().contains("3/3"));
    f.panel.finished(args,reply);
    f.launch();
    f.panel.updateSample(sample(3));
    assert(f.pending.isEmpty() && f.sent.size()==5);
    f.panel.updateSample({});
    assert(f.mode->text()=="Aus" && !f.start->isEnabled());
    f.panel.updateSample(sample(4));
    assert(f.sent.size()==5);
    f.launch();
    f.panel.shutdown();
    f.panel.updateSample(sample(5));
    assert(f.sent.size()==6 && !f.start->isEnabled() && !f.stop->isEnabled());
    const auto closed=f.panel.consoleStatus();
    assert(closed["phase"]=="closed" && closed["fresh"]==false && closed["flow_ok"].isNull());
    assert(closed["last_write"].isNull());
}
void failure() {
    for (const auto kind:{"partial","pump","locked","uncertain","wrong-time","bad-flow","lost","accepted"}) {
        Fixture f;
        f.probe();
        f.launch();
        f.command();
        auto reply=delivery(f.pending);
        if (QString(kind)=="locked" || QString(kind)=="uncertain") {
            const bool locked=QString(kind)=="locked";
            if (locked) reply.remove("id");
            reply["failure_stage"]=locked?"lock":"write";
            reply["write_state"]=locked?"not_sent":"uncertain";
            reply["accepted_frames"]=0;
            reply["write_accepted"]=false;
            reply["ok"]=false;
        } else if (QString(kind)=="partial" || QString(kind)=="pump") {
            reply["write_state"]="partial";
            reply["accepted_frames"]=QString(kind)=="pump"?2:1;
            reply["write_accepted"]=false;
            reply["ok"]=false;
        } else if (QString(kind)=="wrong-time") reply["sample_boot_ms"]=0;
        else if (QString(kind)=="bad-flow") {
            reply["ok"]=false;
            reply["flow_code"]=1;
            reply["flow_ok"]=false;
        } else if (QString(kind)=="lost") reply={{"ok",false},{"message","00:11:22:33:44:55"}};
        else {
            assert(QString(kind)=="accepted");
            f.panel.updateSample({});
        }
        f.complete(reply);
        assert(f.mode->text()=="Aus" && !f.start->isEnabled());
        const auto snapshot=f.panel.consoleStatus();
        const auto write=snapshot["last_write"].toObject();
        assert(snapshot["phase"]=="off" && snapshot["busy"]==false);
        assert(write["setpoints_verified"]==false && write["action"]=="curve");
        if (QString(kind)=="lost" || QString(kind)=="wrong-time") {
            assert(write["write_state"]=="unknown" && write["accepted_frames"].isNull());
        } else {
            assert(write["write_state"]==reply["write_state"] && write["accepted_frames"]==reply["accepted_frames"]);
        }
        if (QString(kind)=="bad-flow" || QString(kind)=="accepted") {
            assert(snapshot["fresh"]==true && snapshot["flow_ok"]==reply["flow_ok"]);
            assert(write["ack_pump_pct"]==83 && write["ack_fan_pct"]==76);
        } else {
            assert(snapshot["fresh"]==false && snapshot["flow_ok"].isNull());
            assert(write["ack_fan_pct"].isNull());
            if (QString(kind)=="pump") assert(write["ack_pump_pct"]==83);
            else assert(write["ack_pump_pct"].isNull());
        }
        if (QString(kind)=="locked") assert(f.transfer->text()=="Nichts gesendet");
        if (QString(kind)=="pump") assert(f.transfer->text().contains("2/3") && f.transfer->text().contains("Pumpe"));
        if (QString(kind)=="partial") assert(f.transfer->text().contains("1/3"));
        if (QString(kind)=="bad-flow") assert(f.meter->text().contains("Code 1") && f.transfer->text().contains("3/3"));
        f.panel.updateSample(sample(4));
        assert(f.pending.isEmpty() && f.sent.size()==3);
        QThreadPool::globalInstance()->waitForDone();
    }
}
}
int main(int argc,char **argv) {
    QTemporaryDir tmp;
    assert(tmp.isValid());
    qputenv("XDG_CONFIG_HOME",tmp.path().toUtf8());
    qputenv("XDG_STATE_HOME",tmp.path().toUtf8());
    QApplication app(argc,argv);
    {
        Fixture f;
        const auto draft=f.panel.draft();
        const oasis_curve::Curve quiet{oasis_curve::limits::quietFan,oasis_curve::limits::quietPump};
        assert(f.panel.modeTarget()==target && !f.panel.startMode(target,quiet));
        f.connectSaved(status(1));
        assert(!f.panel.startMode(target,quiet) && !f.panel.modeOwned());
        f.probe();
        assert(!f.panel.startMode("saved:"+QString(32,'b'),quiet));
        assert(f.panel.startMode(target,quiet) && f.panel.modeOwned());
        assert(f.pending==QStringList({"oasis","watch",target}) && f.panel.draft()==quiet);
        f.complete(status());
        assert(f.panel.consoleStatus()["phase"]=="running");
        f.panel.stopMode();
        assert(!f.panel.modeOwned() && f.panel.draft()==draft && f.pending.isEmpty());
        f.launch();
        f.panel.stopMode();
        assert(f.panel.consoleStatus()["phase"]=="running");
        f.stop->click();
        assert(f.panel.startMode(target,quiet));
        f.panel.stopMode();
        f.complete(status());
        assert(f.panel.consoleStatus()["phase"]=="off" && !f.panel.modeOwned() && f.panel.draft()==draft);
    }
    QThreadPool::globalInstance()->waitForDone();
    consoleSnapshot();
    QThreadPool::globalInstance()->waitForDone();
    lighting();
    QThreadPool::globalInstance()->waitForDone();
    control();
    QThreadPool::globalInstance()->waitForDone();
    failure();
    QThreadPool::globalInstance()->waitForDone();
    connectionAutomation();
    QThreadPool::globalInstance()->waitForDone();
    firstStart();
    QThreadPool::globalInstance()->waitForDone();
    curveStartup();
    QThreadPool::globalInstance()->waitForDone();
    library();
    QThreadPool::globalInstance()->waitForDone();
    drafts();
    QThreadPool::globalInstance()->waitForDone();
    QFile log(tmp.filePath("KeyTempControl/oasis.log"));
    assert(log.open(QIODevice::ReadOnly));
    const auto rows=log.readAll();
    assert(rows.contains("Zugriffssperre"));
    assert(rows.contains("Teilübertragung") && !rows.contains("AB:CD") &&
           !rows.contains("00:11:22:33:44:55") && !rows.contains(id.toUtf8()));
}
