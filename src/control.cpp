#include "language.hpp"
#include "control.hpp"
#include "energyobserver.hpp"
#include "profiles.hpp"
#include "control_limits.h"
#include "helperprotocol.hpp"
#include "quality.hpp"
#include "sampleclock.hpp"
#include "telemetry.hpp"
#include "tachometer.hpp"
#include "records.hpp"
#include "oasis_panel.hpp"
#include <QSignalBlocker>
#include <chrono>
#include <QComboBox>
#include <QApplication>
#include <QJsonDocument>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>
#include <QJsonArray>

namespace ktc {
QLabel *text(const QString &s,const char *role) {
    auto *item=new QLabel(s);
    item->setObjectName(role);
    item->setTextFormat(Qt::PlainText);
    item->setWordWrap(true);
    return item;
}
namespace {
QVBoxLayout *content(QWidget *page) {
    auto *v=new QVBoxLayout(page);
    v->setContentsMargins(0,14,0,0);
    v->setSpacing(13);
    return v;
}
QVBoxLayout *box(QVBoxLayout *parent,const QString &name) {
    auto *block=new QFrame;
    block->setObjectName("box");
    auto *v=new QVBoxLayout(block);
    v->setContentsMargins(20,16,20,16);
    v->setSpacing(10);
    v->addWidget(text(name,"heading"));
    parent->addWidget(block);
    return v;
}
QHBoxLayout *line(QVBoxLayout *v) {
    auto *h=new QHBoxLayout;
    h->setSpacing(10);
    v->addLayout(h);
    return h;
}
}
bool Control::Observation::fresh() const {
    if (!source.valid()) return false;
    const auto age=sample_clock::ageUs(source,sample_clock::currentStamp());
    return age>=0 && sample_clock::millis(age)<quality::maxAgeMs("profile");
}
void Control::Observation::record(qint64 startedUs,bool valid,std::optional<qint64> bootUs) {
    expiry.stop();
    source={};
    const auto now=sample_clock::currentStamp();
    if (startedUs<=0 || startedUs>now.monoUs) return;
    cutoffUs=startedUs;
    if (!valid) return;
    // Fedora observations arrive in a resume-checked row. Firmware reports
    // travel independently and must carry their own acquisition clock pair.
    const sample_clock::Stamp start{startedUs,bootUs.value_or(now.bootUs-(now.monoUs-startedUs))};
    const auto age=sample_clock::ageUs(start,now);
    if (age<0) return;
    const auto remaining=quality::maxAgeMs("profile")-sample_clock::millis(age);
    if (remaining<=0) return;
    source=start;
    expiry.start(std::chrono::milliseconds(remaining));
}
Control::Control(QWidget *parent, const QString &cliPath)
    : QWidget(parent), external(new OasisPanel(this,{
        [this](const QStringList &args){return reserve(args);},
        [this]{dispatch();},[this]{release();},
        [this](bool on){emit oasisMonitoring(on);}})), profileWidget(new QWidget(this)),
      cli(cliPath.isEmpty() ? QCoreApplication::applicationDirPath()+"/ktc" : cliPath) {
    auto *panel=content(this);
    auto *profileLayout=content(profileWidget);
    profileLayout->setContentsMargins(0,0,0,0);
    auto *cpu=box(profileLayout,ui::tr("Fedora-Energieprofil","Fedora power profile"));
    cpu->addWidget(current=text(ui::tr("Wird gelesen","Reading")));
    auto *bar=line(cpu);
    profiles=new QComboBox;
    profiles->addItem(ui::tr("Ausgeglichen","Balanced"),"balanced");
    profiles->addItem(ui::tr("Leistung","Performance"),"performance");
    profiles->addItem(ui::tr("Energiesparen","Power saver"),"power-saver");
    bar->addWidget(profiles,1);
    bar->addWidget(setProfile=new QPushButton(ui::tr("Profil übernehmen","Apply profile")));
    cpu->addWidget(profileNote=text(ui::tr("Das Profil gilt systemweit und bleibt nach dem Beenden aktiv.","This system-wide setting stays active after you quit."),"notice"));
    auto *hw=box(panel,ui::tr("Lüfter im Notebook","Internal fans"));
    auto *tachometers=line(hw);
    tachometers->addWidget(primary=new Tachometer(1,this));
    tachometers->addWidget(secondary=new Tachometer(2,this));
    hw->addWidget(driverInfo=text(ui::tr("Prüfe XMG-Lesetreiber …","Checking XMG driver …"),"plain"));
    hw->addWidget(fanInfo=text(ui::tr("Prüfe Kernel-Schnittstellen","Checking kernel interfaces"),"fanOwner"));
    hw->addWidget(text(ui::tr("Die Umschaltung zwischen Mainboard und Programm findest du unter „Lüfterkurven“. Das Firmwareprofil kann auch die Rechenleistung ändern.","Switch between firmware and application control under Fan curves. The firmware profile may also affect performance.")));
    auto *hwbar=line(hw);
    hwbar->addWidget(setFan=new ActionButton(ui::tr("Kühlprofil nicht verfügbar","Cooling profile unavailable")));
    auto *detect=new QPushButton(ui::tr("Sensoren neu prüfen","Rescan sensors"));
    connect(detect,&QPushButton::clicked,this,&Control::refreshRequested);
    hwbar->addWidget(detect);
    hwbar->addStretch();
    panel->addWidget(localNote=text(ui::tr("Änderungen erfolgen erst nach einem Klick auf den jeweiligen Schalter.","Select an action to make a change."),"notice"));
    panel->addStretch();
    connect(profiles,&QComboBox::currentIndexChanged,this,&Control::enable);
    connect(setProfile,&QPushButton::clicked,this,[this] {
        if (!setProfile->isEnabled() || !fedora.fresh()) { enable(); return; }
        const auto target=profiles->currentData().toString();
        if (provider.isEmpty() || !holdsClear || applicationProfile || busy()) return;
        const auto ticket=ppd::request("manual",provider,active,target);
        if (!reserve({"profile","set",target,"--from",active,"--owner",provider,
                      "--request",ticket["id"].toString(),"--apply"})) return;
        manualRequest=ticket;
        providerChanged=false;
        energy::publishRequest(manualRequest);
        dispatch();
    });
    setFan->onClick([this](bool) {
        if (!setFan->isEnabled() || !firmware.fresh() || toggleGuard.isActive()) { enable(); return; }
        const auto from=state.value("profile").toString();
        // A quick reply must not turn the second click into the inverse command.
        toggleGuard.start(QApplication::doubleClickInterval());
        submit({"fans","set",from=="cool"?"balanced":"cool","--from",from,"--apply"});
    });
    for (auto *timer:{&toggleGuard,&fedora.expiry,&firmware.expiry}) {
        timer->setSingleShot(true);
        timer->setTimerType(Qt::PreciseTimer);
    }
    connect(&toggleGuard,&QTimer::timeout,this,&Control::enable);
    connect(&fedora.expiry,&QTimer::timeout,this,[this]{showProfile({});});
    connect(&firmware.expiry,&QTimer::timeout,this,[this] {
        setFan->setText(ui::tr("Kühlprofil nicht verfügbar","Cooling profile unavailable"));
        enable();
    });
    deadline.setParent(this);
    deadline.setObjectName("helperDeadline");
    deadline.setSingleShot(true);
    deadline.setTimerType(Qt::PreciseTimer);
    worker.setStandardInputFile(QProcess::nullDevice());
    worker.setStandardErrorFile(QProcess::nullDevice());
    connect(&deadline,&QTimer::timeout,this,[this] {
        if (pending.isEmpty()) return;
        // Keep the process slot reserved until finished. A delayed reply
        // can never complete a later request or trigger a write retry.
        timedOut=true;
        worker.kill();
    });
    connect(&worker,&QProcess::started,this,[this] {
        if (timedOut || closing) worker.kill();
    });
    connect(&worker,&QProcess::errorOccurred,this,[this](QProcess::ProcessError e) {
        if (e==QProcess::FailedToStart) reject("ktc konnte nicht gestartet werden.");
    });
    connect(&worker,&QProcess::finished,this,[this](int code,QProcess::ExitStatus status) {
        const auto reply=QJsonDocument::fromJson(worker.readAllStandardOutput()).object();
        if (pending.isEmpty() || closing) return;
        if (timedOut) {
            reject(ui::tr("Zeitüberschreitung bei ktc. Ergebnis unbekannt. Zustand erneut prüfen.","The helper timed out. Result unknown. Check status again."));
        } else if (status!=QProcess::NormalExit || reply["api"].toInt()!=apiVersion ||
            reply["command"].toString()!=pending.first() || reply["version"].toString()!=KTC_VERSION ||
            !reply["ok"].isBool() || reply["ok"].toBool()!=(code==0)) {
            reject(ui::tr("Ungültige Antwort von ktc. Version und aktuellen Zustand prüfen.","Invalid helper response. Check version and status."));
        } else {
            if (!compatible) {
                profileNote->setText(ui::tr("Das Profil gilt systemweit und bleibt nach dem Beenden aktiv.","This system-wide setting stays active after you quit."));
                localNote->setText(ui::tr("Änderungen erfolgen erst nach einem Klick auf den jeweiligen Schalter.","Select an action to make a change."));
            }
            compatible=true;
            finish(reply);
        }
    });
    submit({"oasis","saved"});
}
QWidget *Control::oasisPage() const {return external;}
QJsonObject Control::oasisState() const {return external->consoleStatus();}
bool Control::busy() const {return !pending.isEmpty();}
void Control::shutdown() {
    closing=true;
    external->shutdown();
    deadline.stop();
    if (worker.state()!=QProcess::NotRunning) worker.kill();
    enable();
}
QLabel *Control::feedback() const {
    if (pending.value(0)=="oasis") return external->feedback();
    return pending.value(0)=="profile" ? profileNote : localNote;
}
void Control::submit(const QStringList &args) {
    if (reserve(args)) dispatch();
}
bool Control::reserve(const QStringList &args) {
    if (closing || busy() || (!compatible && args!=QStringList{"oasis","saved"})) return false;
    timedOut=false;
    pending=args;
    enable();
    return true;
}
void Control::dispatch() {
    const auto action=pending.value(1);
    if (pending.first()=="oasis") external->dispatched(pending);
    feedback()->setText(action=="scan"?"Suche nach OASIS läuft …":ui::tr("Warte auf Bestätigung …","Waiting for confirmation …"));
    if (closing) {release(); return;}
    const bool radio=pending.first()=="oasis" && action!="saved" && action!="forget";
    if (pending.first()!="oasis") {
        helperStarted=sample_clock::currentStamp();
        const auto &observation=pending.first()=="fans"?firmware:fedora;
        if (!helperStarted.valid() || !observation.fresh()) {
            finish({{"ok",false},{"message",ui::tr("Profilstatus veraltet. Bitte erneut prüfen.",
                                                   "Profile status expired. Check again.")}});
            return;
        }
    }
    deadline.start(radio ? control_limits::radioTimeout : control_limits::localTimeout);
    worker.start(cli,helper::guarded(pending));
}
void Control::release() {
    pending.clear();
    enable();
}
void Control::reject(const QString &message) {
    if (closing || pending.isEmpty()) return;
    if (timedOut) {
        finish({{"ok",false},{"message",message}});
        return;
    }
    compatible=false;

    const QString note=message+" Schreibzugriffe gesperrt. Unter OASIS lokal neu laden.";
    profileNote->setText(note);
    localNote->setText(note);
    finish({{"ok",false},{"message",note}});
}
void Control::finish(const QJsonObject &reply) {
    if (pending.isEmpty()) return;
    deadline.stop();
    const bool radio=pending.first()=="oasis";
    if (radio) {
        external->finished(pending,reply);
    } else {
        // A result (including a timeout) supersedes every poll started before
        // its completion. An unrelated helper reply cannot lift this cutoff.
        const auto completed=sample_clock::currentStamp();
        const auto now=completed.valid()?completed.monoUs:monotonicUs();
        // QProcess::finished can be delivered before the queued timer event.
        // A sleep or expired deadline makes the outcome uncertain even on exit 0.
        const auto elapsed=sample_clock::ageUs(helperStarted,completed);
        const bool timely=elapsed>=0 && std::chrono::microseconds(elapsed)<control_limits::localTimeout;
        const bool ok=timely && reply.value("ok").toBool();
        const bool matches=ok && reply.value("profile")==pending.value(2);
        const bool fans=pending.first()=="fans";
        const auto ticket=reply["request"].toObject();
        const bool sameTicket=timely && !manualRequest.isEmpty() && ticket["id"]==manualRequest["id"] &&
            ticket["owner"]==manualRequest["owner"] && ticket["target"]==manualRequest["target"] &&
            ticket["previous"]==manualRequest["previous"];
        const bool confirmed=matches && (fans ? reply.value("confirmed").toBool() :
            sameTicket && !providerChanged && ticket["status"]=="confirmed" &&
            ticket["profile"]==pending.value(2));
        if (fans) {
            firmware.record(now,confirmed && reply.value("can_control").toBool(),completed.bootUs);
            if (confirmed) showCooling(reply);
            else setFan->setText(ui::tr("Kühlprofil nicht verfügbar","Cooling profile unavailable"));
        } else {
            if (sameTicket && ticket["before"].isObject()) manualRequest["before"]=ticket["before"];
            if (sameTicket && reply["after"].isObject()) manualRequest["after"]=reply["after"];
            energy::publishRequest(ppd::outcome(manualRequest,confirmed,
                sameTicket && !providerChanged ? reply["profile"].toString():QString{},
                providerChanged ? ui::tr("Fedora-Dienst gewechselt.","Fedora service changed.") : reply["message"].toString()));
            manualRequest={};
            fedora.record(now,confirmed,completed.bootUs);
            showProfile(fedora.fresh()?pending.value(2):QString{});
        }
        feedback()->setText(reply.value("ok").toBool() && !confirmed ? ui::tr("Profilwechsel unbestätigt. Warte auf eine neue Messung.","Profile change unconfirmed. Waiting for a new reading.")
                                            : reply.value("message").toString());
        emit refreshRequested();
    }
    release();
}
void Control::enable() {
    const bool free=compatible && !closing && !busy();
    profiles->setEnabled(free && !applicationProfile && holdsClear && !provider.isEmpty() && fedora.fresh() && !active.isEmpty());
    setProfile->setEnabled(profiles->isEnabled() && profiles->currentIndex()>=0 &&
                           profiles->currentData().toString()!=active);
    setFan->setEnabled(free && firmware.fresh() && !toggleGuard.isActive() && state.value("can_control").toBool());
    external->ready(free,!closing && !busy());
}
void Control::reserveApplicationProfile(bool reserved) {
    if (applicationProfile==reserved) return;
    applicationProfile=reserved;
    enable();
}
bool Control::temporaryProfile(const QString &name,qint64 verifiedUs) {
    if (closing || pending.value(0)=="profile" || verifiedUs<=fedora.cutoffUs ||
        verifiedUs>monotonicUs() || (!name.isEmpty() && profiles->findData(name)<0)) return false;
    fedora.record(verifiedUs,!name.isEmpty());
    const bool accepted=name.isEmpty() || fedora.fresh();
    showProfile(accepted?name:QString{});
    emit refreshRequested();
    return accepted;
}
QString Control::updateProfile(const QJsonObject &sample) {
    // A freshly assembled row can contain a poll that predates the command.
    // Use the field's query time, never the delivery time or row timestamp.
    const auto meta=sample.value("quality").toObject().value("profile").toObject();
    const auto stamp=meta.value("mono_us").toInteger();
    const auto name=sample.value("profile").toString();
    const auto power=sample["energy"].toObject();
    const auto owner=power["owner"].toString();
    if (!manualRequest.isEmpty() && power["mono_us"].toInteger()>manualRequest["mono_us"].toInteger() &&
        !owner.isEmpty() && owner!=manualRequest["owner"].toString())
        providerChanged=true;
    if (!closing && pending.value(0)!="profile") {
        if (stamp>fedora.cutoffUs) {
            const bool valid=meta.value("source")=="PowerProfiles" && quality::usable(sample,"profile") &&
                             profiles->findData(name)>=0;
            const bool clear=power["holds"].isArray() && power["holds"].toArray().isEmpty();
            const auto next=owner.startsWith(':') && power["mono_us"].toInteger()==stamp &&
                            power["active"]==name ? owner : QString{};
            const bool accessChanged=provider!=next || clear!=holdsClear;
            holdsClear=clear;
            provider=next;
            fedora.record(stamp,valid);
            showProfile(fedora.fresh()?name:QString{});
            if (accessChanged) {
                profiles->setToolTip(holdsClear ? QString{} :
                    ui::tr("Temporäre Profilanforderungen aktiv oder unbekannt.",
                           "Temporary profile requests active or unknown."));
                enable();
            }
        } else if (sample.isEmpty()) {
            // Expire the display without inventing a new profile observation.
            // A row with no completed request cannot supersede an in-flight
            // read, command acknowledgement or timeout.
            fedora.record(0,false);
            showProfile({});
        } else if (!fedora.fresh()) showProfile({});
    }
    return active;
}
void Control::showProfile(const QString &name) {
    // Preserve pending user selections and avoid reconfiguring every
    // cooling and Bluetooth control on each unchanged sensor sample.
    if (profileKnown && name==active) return;
    profileKnown=true;
    active=name;
    const int idx=profiles->findData(name);
    const QSignalBlocker guard(profiles);
    profiles->setCurrentIndex(idx);
    current->setText(idx<0?ui::tr("Aktives Profil nicht verfügbar","Active profile unavailable"):ui::tr("Aktiv   ·   ","Active   ·   ")+profiles->itemText(idx));
    enable();
}
void Control::updateFans(const QJsonObject &sample,bool allowOasis) {
    external->updateSample(sample,allowOasis);
    primary->push(sample);
    secondary->push(sample);
}
void Control::updateFanOwner(const QString &message) {
    fanOwner=message;
    refreshFanInfo();
}
void Control::refreshFanInfo() {
    // Capabilities can outlive a handoff. Only the shared, expiring owner
    // notification may update the controller state on this page.
    const auto driver=state.value("driver").toObject();
    const bool supported=driver.value("model_match").toBool() && driver.value("active").toBool();
    fanInfo->setText(supported ? fanOwner : state.value("message").toString());
}
void Control::updateCooling(const QJsonObject &capabilities) {
    if (closing || pending.value(0)=="fans") return;
    const auto stamp=capabilities.value("profile_mono_us").toInteger();
    if (firmware.cutoffUs && stamp<=firmware.cutoffUs) return;
    const auto profile=capabilities.value("profile").toString();
    if (!firmware.fresh()) setFan->invalidatePress();
    firmware.record(stamp,capabilities.value("can_control").toBool() &&
                    (profile=="balanced" || profile=="cool") && !capabilities.value("interface").toString().isEmpty(),
                    capabilities.value("profile_boot_us").toInteger(-1));
    showCooling(capabilities);
}
void Control::showCooling(const QJsonObject &capabilities) {
    // A changed target invalidates the original intent, even if a later
    // refresh switches back to the same profile before the release.
    if (state.value("profile")!=capabilities.value("profile") ||
        state.value("interface")!=capabilities.value("interface"))
        setFan->invalidatePress();
    state=capabilities;
    const auto driver=state.value("driver").toObject();
    const bool notebook=driver.value("model_match").toBool();
    primary->setVisible(notebook);
    secondary->setVisible(notebook);
    driverInfo->setText(driver.value("message").toString());
    refreshFanInfo();
    setFan->setVisible(!state.value("interface").toString().isEmpty());
    if (firmware.fresh() && state.value("can_control").toBool())
        setFan->setText(state.value("profile").toString()=="cool"?ui::tr("Zurück zu balanced","Return to balanced"):ui::tr("Kühlprofil cool aktivieren","Activate cool profile"));
    else setFan->setText(ui::tr("Kühlprofil nicht verfügbar","Cooling profile unavailable"));
    enable();
}
}
