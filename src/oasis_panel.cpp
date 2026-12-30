#include "oasis_panel.hpp"
#include "oasis_panel_limits.h"
#include "oasis_preferences.hpp"
#include "oasis_profile_bar.hpp"
#include <QCheckBox>
#include "oasis_visual.hpp"
#include "oasis_feedback.hpp"
#include "oasis_log.hpp"
#include "oasis_curve_editor.hpp"
#include "oasis_protocol.hpp"
#include "oasis_store.hpp"
#include "language.hpp"
#include "sampleclock.hpp"
#include "telemetry.hpp"
#include <QComboBox>
#include <QDateTime>
#include <QFrame>
#include <QJsonArray>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSet>
#include <QSignalBlocker>
#include <QSpinBox>
#include <utility>
#include <QTimer>
#include <QVBoxLayout>

namespace ktc {
using namespace oasis_panel;
namespace {
using Level=OasisLog::Level;
using Ms=std::chrono::milliseconds;
// A reply cannot renew authorization if the machine slept during the transaction.
struct Stamp {
    qint64 boot=-1,mono=-1;
    static Stamp now() {return {sample_clock::bootMs(),sample_clock::millis(monotonicUs())};}
    bool current(Ms window,const Stamp &end=now()) const {
        if (boot<0 || mono<0 || end.boot<boot || end.mono<mono) return false;
        const auto age=end.boot-boot;
        return age<window.count() && std::abs(age-(end.mono-mono))<=resumeGap.count();
    }
};
QLabel *caption(const QString &value,const char *role="sub") {
    auto *field=new QLabel(value);
    field->setTextFormat(Qt::PlainText);
    field->setObjectName(role);
    field->setWordWrap(true);
    return field;
}
QLabel *tile(QHBoxLayout *row,const QString &title,const char *name) {
    auto *card=new QFrame;
    card->setObjectName("box");
    auto *body=new QVBoxLayout(card);
    body->setContentsMargins(15,9,15,10);
    body->setSpacing(3);
    body->addWidget(caption(title));
    auto *value=caption({},name);
    body->addWidget(value);
    row->addWidget(card,1);
    return value;
}
void tone(QLabel *label,const char *color) {
    label->setStyleSheet(QString("color:%1;font-weight:600;").arg(color));
}
const char *ink(Level level) {
    if (level==Level::Error) return "#ff9196";
    if (level==Level::Warning) return "#ffc181";
    return "#7ee6d0";
}
QString flowText(std::optional<int> code) {
    if (!code) return ui::tr("Unbekannt","Unknown");
    return (*code==lct::flowNormal ? ui::tr("Normal · Code %1","Normal · code %1")
                                  : ui::tr("Unbestätigt · Code %1","Unconfirmed · code %1")).arg(*code);
}
// Only protocol identifiers from this allowlist enter the local journal.
QString failureStage(const QString &stage) {
    if (stage=="lock") return ui::tr("Zugriffssperre","Access lock");
    if (stage=="binding") return ui::tr("Lokale Zuordnung","Local binding");
    if (stage=="bluez") return "BlueZ";
    if (stage=="sample") return ui::tr("Alter des Messwerts","Sample age");
    if (stage=="connection") return ui::tr("Bluetooth-Verbindung","Bluetooth connection");
    if (stage=="gatt") return ui::tr("GATT-Dienst","GATT service");
    if (stage=="firmware") return ui::tr("Firmwareprüfung","Firmware handshake");
    if (stage=="pre_flow") return ui::tr("Durchfluss vor dem Senden","Flow before transfer");
    if (stage=="write") return ui::tr("GATT-Übertragung","GATT transfer");
    if (stage=="flow") return ui::tr("Durchflussabfrage","Flow query");
    return {};
}
QString timeText() {return QTime::currentTime().toString("HH:mm:ss");}
// Only report the version number, never free-form device or transport text.
QString versionNumber(const QString &firmware) {
    static const QRegularExpression version(QStringLiteral(R"([0-9]+(?:\.[0-9]+)+)"));
    return version.match(firmware).captured();
}
QString deliveryKey(Delivery delivery) {
    switch (delivery) {
    case Delivery::Accepted:return QStringLiteral("accepted");
    case Delivery::Partial:return QStringLiteral("partial");
    case Delivery::Uncertain:return QStringLiteral("uncertain");
    case Delivery::NotSent:return QStringLiteral("not_sent");
    case Delivery::None:
    case Delivery::Invalid:break;
    }
    return QStringLiteral("unknown");
}
}

class OasisPanel::State final {
    // All transitions are serialized on the GUI thread. A stopped transaction
    // must finish in its own slot before a new command may be reserved.
    enum class Phase { Off, Confirming, Starting, Running, Stopping, Closed };
    OasisPanel *panel;
    Host host;
    Phase phase=Phase::Off;
    bool available=false,reloadable=false,loaded=false,retained=false,monitoring=false;
    Identity device;
    Retry retry;
    bool autoLink=false,blockedLink=false,linkAttempt=false,linkRequested=false;
    bool allowInitial=false;
    QTimer draftTimer;
    Draft persisted;
    QCheckBox *autoBox=new QCheckBox;
    QPushButton *manage=new QPushButton;
    QLabel *saveState=caption({}),*linkState=caption({});
    void saveTargets();
    void maintainLink(bool allowed);
    void autoChanged(bool enable);
    void connectSaved(bool automatic);
    [[nodiscard]] bool initialStart() const {
        return allowInitial && trusted() && retained && flow==initialFlowCode && sensor.current(sensorDeadline);
    }
    QString proposedLabel,ledChoice;
    QStringList flight;
    Stamp issued,issuedReading,verified,choice,sensor;
    // Delivery and telemetry age independently. A later watch refreshes
    // firmware and flow only, never the history of the last write.
    QString readingVersion;
    bool retainedKnown=false;
    QJsonObject lastWrite;
    qint64 writeBootMs=-1;
    qint64 lastCooling=-1;
    Ms choiceLifetime{};
    std::optional<int> flow;
    QTimer selectionExpiry,readingExpiry,sensorExpiry;
    oasis_curve::Controller controller;
    friend class OasisPanel;
    bool modeOwned=false;
    oasis_curve::Curve approved;
    QWidget *journal=nullptr;
    oasis_curve::ProfileBar *profiles=nullptr;
    QCheckBox *startupBox=new QCheckBox;
    std::optional<oasis_curve::Startup> consent;
    const Stamp opened=Stamp::now();
    bool firstLookup=true,startupPending=false,startupActive=false,modePriority=false;
    // The startup deadline applies through the first outgoing target pair.
    bool awaitingFirstWrite=false;
    [[nodiscard]] bool matchesDraft() const;
    [[nodiscard]] bool authorized() const;
    [[nodiscard]] bool revokeStartup();
    void changeStartup(bool enable);
    void setupDevice(QVBoxLayout *root);
    void setupCooling(QVBoxLayout *root);
    QComboBox *devices=new QComboBox;
    QLabel *identity=caption({},"heading"),*firmware,*meter,*transfer,*mode;
    QPushButton *reload,*probe,*forget,*scan,*remember,*apply,*start,*stop;
    Dial *fan=new Dial(false),*pump=new Dial(true);
    Lighting *lighting=new Lighting;
    oasis_curve::Editor *editor=new oasis_curve::Editor;
    OasisLog *log=new OasisLog;
    bool ready() const {return available && phase==Phase::Off;}
    bool trusted() const {return device.bound() && verified.current(validFor);}
    bool canStart() const {return trusted() && retained && flow==lct::flowNormal && sensor.current(sensorDeadline);}
    void build();
    void refresh();
    void mark(Level level,const QString &text,bool record=true);
    void clearSelection();
    void candidates(const QJsonObject &reply);
    void forgetReading();
    void expireReading();
    void bind(Identity value,bool known);
    void request(const QStringList &args);
    void prompt(const QStringList &args,const QString &title,const QString &text,
                const std::function<bool()> &unchanged);
    void select();
    void remove();
    void send(bool led);
    void activate();
    void halt(Level level,const QString &why);
    void receive(const QStringList &args,const QJsonObject &reply);
    void rememberWrite(const QString &action,const QJsonObject &reply,const Feedback &result);
    QString phaseKey() const;
    void radio(const QStringList &args,const QJsonObject &reply,const Feedback &result);
    void failed(const QJsonObject &reply,const QString &detail);
public:
    QLabel *note=caption({},"notice");
    State(OasisPanel *owner,Host callbacks):panel(owner),host(std::move(callbacks)) {
        build();
        if (const auto draft=loadDraft()) {
            fan->value->setValue(draft->fan);
            pump->value->setValue(draft->pump);
            lighting->restore(draft->effect,draft->rgb);
        }
        persisted={fan->value->value(),pump->value->value(),lighting->effectName(),lighting->colorCode()};
        draftTimer.setSingleShot(true);
        draftTimer.setInterval(saveDelay);
        const auto edited=[this]{
            if (phase==Phase::Closed) return;
            draftTimer.start();
            saveState->setText(ui::tr("Speichere …","Saving …"));
        };
        connect(fan->value,&QSpinBox::valueChanged,panel,edited);
        connect(pump->value,&QSpinBox::valueChanged,panel,edited);
        lighting->onEdit(edited);
        connect(&draftTimer,&QTimer::timeout,panel,[this]{saveTargets();});
        for (auto *timer:{&selectionExpiry,&readingExpiry,&sensorExpiry}) {
            timer->setSingleShot(true);
            timer->setTimerType(Qt::PreciseTimer);
        }
        connect(&selectionExpiry,&QTimer::timeout,panel,[this]{
            clearSelection();
            mark(Level::Warning,ui::tr("Auswahl abgelaufen. Bitte erneut suchen.","Selection expired. Search again."));
            refresh();
        });
        connect(&readingExpiry,&QTimer::timeout,panel,[this]{
            expireReading();
            refresh();
        });
        connect(&sensorExpiry,&QTimer::timeout,panel,[this]{
            sensor={};
            editor->setTemperature({});
            halt(Level::Warning,ui::tr("Temperaturdaten fehlen.","Temperature readings missing."));
            refresh();
        });
        bind({},false);
        refresh();
    }
    ~State() {if (draftTimer.isActive()) saveTargets();}
    void availability(bool free,bool reloadAllowed) {
        available=free;
        reloadable=reloadAllowed;
        if (!free && reloadAllowed) {
            forgetReading();
            halt(Level::Error,ui::tr("Hilfsprogramm prüfen.","Check helper."));
        }
        refresh();
    }
    void dispatched(const QStringList &args);
    void finished(const QStringList &args,const QJsonObject &reply);
    void update(const QJsonObject &sample,bool allowCommands);
    void shutdown();
    [[nodiscard]] QJsonObject consoleStatus() const;
};

QString OasisPanel::State::phaseKey() const {
    switch (phase) {
    case Phase::Off:return QStringLiteral("off");
    case Phase::Confirming:return QStringLiteral("confirming");
    case Phase::Starting:return QStringLiteral("starting");
    case Phase::Running:return QStringLiteral("running");
    case Phase::Stopping:return QStringLiteral("stopping");
    case Phase::Closed:return QStringLiteral("closed");
    }
    return QStringLiteral("unknown");
}
QJsonObject OasisPanel::State::consoleStatus() const {
    const auto now=Stamp::now();
    const auto action=flight.value(actionIndex);
    const bool changing=action=="saved" || action=="remember" || action=="forget";
    QJsonObject out{{"phase",phaseKey()},{"busy",!flight.isEmpty()},{"saved",QJsonValue::Null},
                    {"model",QJsonValue::Null},{"fresh",false},{"age_ms",QJsonValue::Null},
                    {"firmware",QJsonValue::Null},{"flow_code",QJsonValue::Null},
                    {"flow_ok",QJsonValue::Null},{"connection_retained",QJsonValue::Null},
                    {"last_write",QJsonValue::Null}};
    out["auto_connect"]=autoLink && loaded && !changing && phase!=Phase::Closed;
    out["curve_autostart"]=matchesDraft() && !changing && phase!=Phase::Closed;
    out["curve_pending"]=startupPending;
    out["connecting"]=action=="connect" || action=="remember";
    out["auto_paused"]=autoLink && blockedLink;
    out["connected"]=QJsonValue::Null;
    out["curve_ready"]=false;
    if (!loaded || changing || phase==Phase::Closed) return out;
    out["saved"]=device.bound();
    if (!device.bound()) return out;
    out["model"]=device.model;
    if (!lastWrite.isEmpty()) {
        auto history=lastWrite;
        if (writeBootMs>=0 && now.boot>=writeBootMs) history["age_ms"]=now.boot-writeBootMs;
        out["last_write"]=history;
    }
    // The timer may not have fired yet after a suspend or delayed event loop.
    if (!issuedReading.current(validFor,now)) return out;
    out["fresh"]=true;
    out["age_ms"]=now.boot-issuedReading.boot;
    if (!readingVersion.isEmpty()) out["firmware"]=readingVersion;
    if (retainedKnown) {
        out["connection_retained"]=retained;
        out["connected"]=retained;
    }
    out["curve_ready"]=ready() && canStart();
    if (flow) {
        out["flow_code"]=*flow;
        out["flow_ok"]=*flow==lct::flowNormal;
    }
    return out;
}

void OasisPanel::State::setupDevice(QVBoxLayout *root) {
    auto *connection=new QFrame;
    connection->setObjectName("box");
    auto *card=new QVBoxLayout(connection);
    card->setContentsMargins(14,8,14,9);
    auto *top=new QHBoxLayout;
    card->addLayout(top);
    root->addWidget(connection);
    top->addWidget(identity,1);
    autoBox->setObjectName("oasisAutoConnect");
    autoBox->setText(ui::tr("Automatisch verbinden","Auto-connect"));
    autoBox->setToolTip(ui::tr("Nur mit dieser OASIS verbinden. Für Kurven ist eine eigene Freigabe nötig.",
                               "Connect only to this OASIS. Curves require separate approval."));
    top->addWidget(autoBox);
    top->addWidget(probe=new QPushButton(ui::tr("Verbinden","Connect")));
    probe->setObjectName("oasisConnect");
    top->addWidget(scan=new QPushButton(ui::tr("Bluetooth-Suche","Bluetooth search")));
    devices->setObjectName("oasisDevices");
    devices->setPlaceholderText(ui::tr("Eigene OASIS auswählen","Select your OASIS"));
    top->addWidget(devices,2);
    top->addWidget(remember=new QPushButton(ui::tr("Gerät koppeln …","Link device …")));
    remember->setObjectName("oasisRemember");
    scan->setObjectName("oasisSearch");
    manage->setText(ui::tr("Geräteoptionen","Device options"));
    manage->setCheckable(true);
    top->addWidget(manage);
    auto *details=new QHBoxLayout;
    card->addLayout(details);
    details->addWidget(linkState,1);
    linkState->setObjectName("oasisConnectionState");
    details->addWidget(caption(ui::tr("Durchfluss","Flow")));
    details->addWidget(meter=caption({},"oasisFlow"));
    meter->setWordWrap(false);
    auto *options=new QHBoxLayout;
    card->addLayout(options);
    options->addStretch();
    options->addWidget(reload=new QPushButton(ui::tr("Lokal neu laden","Reload saved device")));
    options->addWidget(forget=new QPushButton(ui::tr("Gerät entkoppeln …","Unlink device …")));
    forget->setObjectName("oasisForget");
    note->setObjectName("oasisNote");
    card->addWidget(note);
}
void OasisPanel::State::setupCooling(QVBoxLayout *root) {
    auto *cooling=new QFrame;
    cooling->setObjectName("box");
    auto *layout=new QVBoxLayout(cooling);
    layout->setContentsMargins(14,10,14,12);
    root->addWidget(cooling);
    auto *row=new QHBoxLayout;
    row->addWidget(caption(ui::tr("Kühlkurven","Cooling curves"),"heading"));
    row->addSpacing(8);
    row->addWidget(mode=caption({},"oasisMode"),1);
    startupBox->setObjectName("oasisCurveStartup");
    startupBox->setText(ui::tr("Kurven beim App-Start","Start curves with app"));
    row->addWidget(startupBox);
    row->addWidget(start=new QPushButton);
    row->addWidget(stop=new QPushButton);
    start->setObjectName("oasisStart");
    stop->setObjectName("oasisStop");
    layout->addLayout(row);
    layout->addWidget(profiles=new oasis_curve::ProfileBar(editor));
    layout->addWidget(editor);
    auto *manual=new QPushButton(ui::tr("Manuelle Vorgaben","Manual targets"));
    manual->setObjectName("oasisManual");
    manual->setCheckable(true);
    auto *bottom=new QHBoxLayout;
    bottom->addWidget(manual);
    bottom->addStretch();
    saveState->setObjectName("oasisSaveState");
    saveState->setToolTip(ui::tr("Manuelle Vorgaben und Beleuchtung werden lokal gespeichert.",
                                 "Manual targets and lighting are saved locally."));
    bottom->addWidget(saveState);
    layout->addLayout(bottom);
    auto *controls=new QWidget;
    auto *body=new QVBoxLayout(controls);
    body->setContentsMargins(0,0,0,0);
    auto *dials=new QHBoxLayout;
    dials->addWidget(fan,1);
    dials->addWidget(pump,1);
    body->addLayout(dials);
    auto *sendRow=new QHBoxLayout;
    sendRow->addWidget(caption(ui::tr("Die Übertragung bestätigt keine Drehzahl.",
                                      "A transfer does not verify RPM.")),1);
    sendRow->addWidget(apply=new QPushButton(ui::tr("Werte senden …","Send targets …")));
    body->addLayout(sendRow);
    layout->addWidget(controls);
    controls->hide();
    connect(manual,&QPushButton::toggled,controls,&QWidget::setVisible);
}
void OasisPanel::State::build() {
    auto *root=new QVBoxLayout(panel);
    root->setContentsMargins(4,8,4,0);
    root->setSpacing(10);
    setupDevice(root);
    setupCooling(root);
    auto *light=new QFrame;
    light->setObjectName("box");
    auto *layout=new QVBoxLayout(light);
    layout->addWidget(caption(ui::tr("Beleuchtung","Lighting"),"heading"));
    layout->addWidget(lighting);
    root->addWidget(light);
    root->addStretch();

    journal=new QWidget(panel);
    journal->hide();
    auto *body=new QVBoxLayout(journal);
    body->setContentsMargins(4,8,4,0);
    auto *strip=new QHBoxLayout;
    body->addLayout(strip);
    firmware=tile(strip,ui::tr("Gerät  /  Firmware","Device  /  firmware"),"oasisFirmware");
    transfer=tile(strip,ui::tr("Letzter Stellbefehl","Last command"),"oasisDelivery");
    body->addWidget(log,1);

    connect(manage,&QPushButton::toggled,panel,[this]{refresh();});
    connect(startupBox,&QCheckBox::clicked,panel,[this](bool on){changeStartup(on);});
    connect(editor,&oasis_curve::Editor::draftChanged,panel,[this]{
        if (phase==Phase::Closed) return;
        startupPending=false;
        if (device.bound() && consent && consent->target==device.target && !matchesDraft()) {
            if (revokeStartup())
                mark(Level::Info,ui::tr("Kurve geändert. Autostart erneut freigeben.",
                                        "Curve changed. Approve startup again."));
            refresh();
        }
    });
    connect(autoBox,&QCheckBox::clicked,panel,[this](bool on){autoChanged(on);});
    connect(reload,&QPushButton::clicked,panel,[this]{
        if (reloadable && phase==Phase::Off) request({"oasis","saved"});
    });
    connect(probe,&QPushButton::clicked,panel,[this]{
        connectSaved(false);
    });
    connect(scan,&QPushButton::clicked,panel,[this]{
        if (ready() && loaded && !device.bound()) request({"oasis","scan",QString::number(scanSeconds)});
    });
    connect(devices,&QComboBox::currentIndexChanged,panel,[this]{refresh();});
    connect(remember,&QPushButton::clicked,panel,[this]{select();});
    connect(forget,&QPushButton::clicked,panel,[this]{remove();});
    connect(apply,&QPushButton::clicked,panel,[this]{send(false);});
    connect(lighting->apply,&QPushButton::clicked,panel,[this]{send(true);});
    connect(start,&QPushButton::clicked,panel,[this]{activate();});
    connect(stop,&QPushButton::clicked,panel,[this]{
        halt(Level::Info,ui::tr("Manuell gestoppt.","Stopped manually."));
        refresh();
    });
}

void OasisPanel::State::refresh() {
    const bool bound=device.bound();
    const bool idle=phase==Phase::Off;
    const bool open=ready();
    manage->setEnabled(idle);
    reload->setVisible(manage->isChecked() || !loaded);
    reload->setEnabled(reloadable && idle);
    for (auto *button:{probe,forget}) {
        button->setVisible(bound && (button==probe || manage->isChecked()));
        button->setEnabled(open && bound);
    }
    const bool linked=trusted() && retained;
    const auto command=flight.value(actionIndex);
    const bool connecting=command=="connect" || command=="remember";
    autoBox->setVisible(bound);
    autoBox->setEnabled(bound && idle && (open || autoLink));
    probe->setText(linked?ui::tr("Erneut prüfen","Check again"):ui::tr("Verbinden","Connect"));
    if (!bound)
        linkState->setText(loaded ? ui::tr("OASIS einschalten, suchen und die eigene Gerätekennung auswählen.",
                          "Switch on the OASIS, search and select your own device.")
                          : ui::tr("Gespeichertes Gerät wird geprüft.","Checking saved device."));
    else if (connecting)
        linkState->setText(ui::tr("Bluetooth-Verbindung wird geprüft …","Checking Bluetooth connection …"));
    else if (blockedLink)
        linkState->setText(ui::tr("Bitte am Gerät prüfen und erneut verbinden.","Check the unit and reconnect manually."));
    else if (linked)
        linkState->setText(ui::tr("Bluetooth verbunden","Bluetooth connected"));
    else if (autoLink && retry.delaySeconds())
        linkState->setText(ui::tr("Verbindung ausstehend · Neuer Versuch nach %1 s.",
                                  "Connection pending · Retry after %1 s.").arg(retry.delaySeconds()));
    else
        linkState->setText(ui::tr("Gespeichert · Verbinden prüft Firmware und Durchfluss.",
                                  "Saved · Connect to verify firmware and flow."));
    scan->setVisible(!bound);
    remember->setVisible(!bound);
    devices->setVisible(!bound);
    scan->setEnabled(open && !bound && loaded);
    devices->setEnabled(scan->isEnabled() && selectionExpiry.isActive() && choice.current(choiceLifetime));
    remember->setEnabled(devices->isEnabled() && devices->currentIndex()>=0);
    const bool editable=idle && reloadable;
    fan->editable(editable);
    pump->editable(editable);
    lighting->editable(editable,open && trusted());
    apply->setEnabled(open && trusted());
    editor->setLocked(!idle);
    profiles->setLocked(!idle);
    profiles->setVisible(!modeOwned);
    const bool saved=matchesDraft();
    startupBox->setChecked(saved);
    startupBox->setEnabled(idle && (saved || (consent && !modePriority && open && autoLink && canStart())));
    startupBox->setToolTip(modePriority?ui::tr("Die Modusautomatik hat Vorrang.","Automatic modes take priority."):
        !consent?ui::tr("Freigabe nicht lesbar. Einstellungen prüfen.","Cannot read approval. Check settings."):
        saved?ui::tr("Nur für dieses Gerät und diese Kurven. Zum Ändern zuerst stoppen.",
                     "Only for this device and these curves. Stop before editing."):
        ui::tr("Automatisch verbinden aktivieren. Normaler Durchfluss und frische Temperaturen sind erforderlich.",
               "Enable auto-connect. Normal flow and fresh temperatures are required."));
    start->setVisible(idle);
    start->setText(initialStart()?ui::tr("Pumpe starten und Kurven senden …","Start pump and send curves …"):
                                ui::tr("Kühlkurven senden …","Send cooling curves …"));
    start->setEnabled(open && (canStart() || initialStart()));
    start->setToolTip(!linked?ui::tr("Zuerst die OASIS verbinden.","Connect the OASIS first."):
        !sensor.current(sensorDeadline)?ui::tr("Warte auf aktuelle CPU- und GPU-Temperatur.","Waiting for fresh CPU and GPU temperatures."):
        !start->isEnabled()?ui::tr("Durchfluss am Gerät prüfen.","Check flow on the unit."):
        ui::tr("XMG Thermik steuert beide Kurven, auch im Tray.","XMG Thermik runs both curves, including in the tray."));
    const bool starting=phase==Phase::Starting;
    const bool running=phase==Phase::Running;
    const bool stopping=phase==Phase::Stopping;
    stop->setVisible(starting || running || stopping);
    stop->setEnabled(starting || running);
    stop->setText(starting?ui::tr("Start zurückziehen","Withdraw start"):ui::tr("Kurven stoppen","Stop curves"));
    if (monitoring!=(starting || running)) {
        monitoring=starting || running;
        if (host.monitoring) host.monitoring(monitoring);
    }
    mode->setText(running?(modeOwned?ui::tr("Modus aktiv","Mode active"):ui::tr("Aktiv","Active")):starting?ui::tr("Prüfe Durchfluss","Checking flow"):
                  stopping?ui::tr("Warte auf Antwort","Awaiting reply"):ui::tr("Aus","Off"));
    const auto color=running?ink(Level::Info):"#c2d7e3";
    if (mode->property("color").toString()!=color) {
        mode->setProperty("color",color);
        tone(mode,color);
    }
}

void OasisPanel::State::saveTargets() {
    draftTimer.stop();
    // Incomplete colour entry must not discard a valid simultaneous dial edit.
    const auto rgb=lighting->colorCode();
    const Draft next{fan->value->value(),pump->value->value(),lighting->effectName(),
                     QColor::isValidColorName(rgb) && rgb.size()==persisted.rgb.size()?rgb:persisted.rgb};
    if (next!=persisted && !saveDraft(next)) {
        saveState->setText(ui::tr("Speichern fehlgeschlagen","Save failed"));
        return;
    }
    persisted=next;
    saveState->setText(rgb==next.rgb?ui::tr("Lokal gespeichert","Saved locally"):
                                        ui::tr("Farbe unvollständig","Incomplete colour"));
}
bool OasisPanel::State::matchesDraft() const {
    return autoLink && device.bound() && consent && consent->target==device.target &&
           consent->curve==editor->curve();
}
bool OasisPanel::State::authorized() const {
    // Re-read consent only at handoffs, including immediately before each write.
    return matchesDraft() && !blockedLink && !modePriority &&
           (!awaitingFirstWrite || opened.current(startupWindow)) && oasis_panel::approved(device.target) &&
           oasis_curve::startup()==consent && oasis_curve::savedDraftMatches(consent->curve);
}
bool OasisPanel::State::revokeStartup() {
    startupPending=false;
    if (!device.bound() || !consent || consent->target!=device.target) return true;
    if (!oasis_curve::saveStartup(*consent,{})) {
        consent.reset();
        mark(Level::Error,ui::tr("Kurven-Autostart konnte nicht gelöscht werden. Vor Neustart prüfen.",
                                 "Could not remove curve startup approval. Check before restarting."));
        return false;
    }
    consent=oasis_curve::Startup{};
    return true;
}
void OasisPanel::State::changeStartup(bool enable) {
    startupPending=false;
    if (phase!=Phase::Off) {refresh();return;}
    if (!enable) {
        if (revokeStartup()) mark(Level::Info,ui::tr("Kurven-Autostart aus.","Curve startup disabled."));
        refresh();
        return;
    }
    if (!consent || modePriority || !ready() || !autoLink || !canStart()) {refresh();return;}
    const oasis_curve::Startup next{device.target,editor->curve()};
    const auto previous=*consent;
    phase=Phase::Confirming;
    refresh();
    const auto msg=device.label+"\n\n"+editor->summary()+"\n\n"+
        ui::tr("Diese Kurven künftig beim Start von XMG Thermik automatisch senden? "
               "Nur freigeben, wenn die OASIS angeschlossen, befüllt, entlüftet und dicht bleibt. "
               "Normaler Durchfluss und frische Temperaturen sind erforderlich. "
               "Beim Stoppen bleiben die letzten Vorgaben am Gerät.",
               "Send these curves automatically when XMG Thermik starts? "
               "Only approve if the OASIS will remain connected, filled, bled and leak-free. "
               "Normal flow and fresh temperatures are required. Stopping leaves the last targets on the unit.");
    QMessageBox dialog(QMessageBox::Question,ui::tr("Kurven-Autostart","Curve startup"),msg,
                       QMessageBox::Yes|QMessageBox::Cancel,panel);
    dialog.setDefaultButton(QMessageBox::Cancel);
    dialog.setTextFormat(Qt::PlainText);
    const bool yes=dialog.exec()==QMessageBox::Yes;
    if (phase==Phase::Closed) return;
    if (yes) {
        if (phase==Phase::Confirming && available && canStart() && autoLink && !modePriority &&
            device.target==next.target && editor->curve()==next.curve &&
            oasis_panel::approved(next.target) && oasis_curve::savedDraftMatches(next.curve) &&
            oasis_curve::saveStartup(previous,next)) {
            consent=next;
            mark(Level::Info,ui::tr("Beim nächsten App-Start werden diese Kurven geprüft.",
                                    "These curves will be checked when the app next starts."));
        } else {
            mark(Level::Warning,ui::tr("Keine neue Freigabe. Gerät, Temperaturen und Einstellungen prüfen.",
                                       "No new approval. Check device, temperatures and settings."));
        }
    }
    if (phase==Phase::Confirming) phase=Phase::Off;
    refresh();
}
void OasisPanel::State::autoChanged(bool enable) {
    if (!device.bound() || phase!=Phase::Off || (enable && !ready())) {
        autoBox->setChecked(autoLink);
        return;
    }
    // A withdrawn consent takes immediate effect even if persistence fails.
    const bool cleared=enable || revokeStartup();
    autoLink=false;
    retry.reset();
    if (!approve(device.target,enable)) {
        mark(Level::Error,ui::tr("Automatik aus. Speichern fehlgeschlagen. Vor Neustart prüfen.",
                                 "Auto-connect off. Save failed. Check before restarting."));
    } else {
        autoLink=enable;
        if (!enable) linkRequested=false;
        if (cleared) mark(Level::Info,enable?
            ui::tr("Bluetooth-Suche für diese OASIS aktiv. Keine automatische Pumpenfreigabe.",
                   "Bluetooth discovery enabled for this OASIS. The pump will not start automatically."):
            ui::tr("Weitere Verbindungsversuche aus. Die aktuelle Verbindung kann bestehen bleiben.",
                   "Further attempts disabled. The current connection may remain active."));
    }
    autoBox->setChecked(autoLink);
    refresh();
}
void OasisPanel::State::connectSaved(bool automatic) {
    if (!ready() || !device.bound() || (automatic && (!autoLink || blockedLink))) return;
    const auto target=device;
    if (!host.reserve({"oasis","connect",target.target,"--discover","--apply"})) return;
    if (phase!=Phase::Off || target!=device || (automatic && (!autoLink || blockedLink))) {
        host.release();
        return;
    }
    if (!automatic) {
        startupPending=false;
        blockedLink=false;
        retry.reset();
    }
    linkAttempt=automatic;
    host.dispatch();
}
void OasisPanel::State::maintainLink(bool allowed) {
    if (!allowed || !ready() || !device.bound() || !flight.isEmpty() || blockedLink ||
        (!autoLink && !linkRequested)) return;
    // Routine watches can only read an existing link. A retry resolves the
    // saved identity anew. Neither path can resume a curve or repeat a write.
    if (trusted() && retained) {
        if (!verified.current(monitorPeriod)) request({"oasis","watch",device.target});
    } else if (autoLink && retry.due(sample_clock::bootMs())) {
        connectSaved(true);
    }
}
void OasisPanel::State::mark(Level level,const QString &text,bool record) {
    tone(note,ink(level));
    note->setText(text);
    if (record) log->append(level,text);
}
void OasisPanel::State::expireReading() {
    forgetReading();
    const auto text=ui::tr("Verbindungsprüfung abgelaufen. Bitte erneut prüfen.","Connection check expired. Please check again.");
    if (phase==Phase::Off && flight.isEmpty()) mark(Level::Warning,text,false);
    else halt(Level::Warning,text);
}
void OasisPanel::State::forgetReading() {
    retained=false;
    allowInitial=false;
    retainedKnown=false;
    readingVersion.clear();
    readingExpiry.stop();
    issuedReading=verified={};
    flow.reset();
    firmware->setText(ui::tr("Nicht geprüft","Unchecked"));
    meter->setText(ui::tr("Unbekannt","Unknown"));
    for (auto *item:{firmware,meter}) tone(item,"#b2c9d6");
}
void OasisPanel::State::bind(Identity value,bool known) {
    lastWrite={};
    writeBootMs=-1;
    forgetReading();
    device=std::move(value);
    startupPending=false;
    consent=device.bound()?oasis_curve::startup():std::nullopt;
    retry.reset();
    linkRequested=false;
    blockedLink=false;
    autoLink=device.bound() && oasis_panel::approved(device.target);
    autoBox->setChecked(autoLink);
    loaded=known;
    identity->setText(device.bound()?"OASIS   /   "+device.label:loaded?
        ui::tr("Keine OASIS zugeordnet","No OASIS assigned"):ui::tr("Zuordnung lokal neu laden","Reload device locally"));
    transfer->setText(ui::tr("Keine Angabe","No data"));
    tone(transfer,"#b2c9d6");
    for (auto *item:{fan->last,pump->last,lighting->last})
        item->setText(ui::tr("Keine bestätigte Übertragung","No acknowledged transfer"));
}
void OasisPanel::State::clearSelection() {
    selectionExpiry.stop();
    choice={};
    const QSignalBlocker block(devices);
    devices->clear();
}
void OasisPanel::State::candidates(const QJsonObject &reply) {
    const int seconds=reply["selection_seconds"].toInt();
    const auto found=reply["devices"].toArray();
    choiceLifetime=std::chrono::seconds(seconds);
    if (seconds<=0 || seconds>lct::selectionSeconds || !issued.current(choiceLifetime)) {
        mark(Level::Warning,ui::tr("Keine gültige Auswahl. Suche erneut starten.","No valid selection. Scan again."));
        return;
    }
    QSet<QString> labels,ambiguous;
    for (const auto &v:found) {
        const auto row=v.toObject();
        for (const auto &key:{row["label"].toString(),row["token"].toString()}) {
            if (labels.contains(key)) ambiguous.insert(key);
            labels.insert(key);
        }
    }
    const QSignalBlocker block(devices);
    for (const auto &v:found) {
        const auto row=v.toObject();
        const auto token=row["token"].toString();
        const auto label=row["label"].toString();
        if (!lct::validId(token) || !validLabel(label) || row["saved"]!=false ||
            row["cached_only"]==true || ambiguous.contains(label) || ambiguous.contains(token)) continue;
        devices->addItem(label,token);
    }
    devices->setCurrentIndex(-1);
    if (!devices->count()) {
        mark(Level::Warning,ui::tr("Keine eindeutige eigene OASIS erkannt.","No unambiguous OASIS found."));
        return;
    }
    choice=issued;
    const auto left=choiceLifetime-Ms(sample_clock::bootMs()-issued.boot);
    if (left<=Ms::zero()) {clearSelection();return;}
    selectionExpiry.start(left);
    mark(Level::Info,ui::tr("Treffer %1. Bitte die Kennung der eigenen OASIS vergleichen.",
                           "Found %1. Check your own OASIS identifier.").arg(devices->count()));
}
void OasisPanel::State::request(const QStringList &args) {
    if (host.reserve(args)) host.dispatch();
}
void OasisPanel::State::prompt(const QStringList &args,const QString &title,const QString &text,
                                const std::function<bool()> &unchanged) {
    if (!ready() || !host.reserve(args)) return;
    startupPending=false;
    const auto selected=device;
    QMessageBox dialog(QMessageBox::Question,title,text,QMessageBox::Yes|QMessageBox::Cancel,panel);
    dialog.setDefaultButton(QMessageBox::Cancel);
    dialog.setTextFormat(Qt::PlainText);
    const bool yes=dialog.exec()==QMessageBox::Yes;
    if (phase==Phase::Closed) return;
    if (phase!=Phase::Off || !yes || selected!=device || !unchanged()) {
        if (yes) mark(Level::Warning,ui::tr("Auswahl, Werte oder Verbindung geändert. Nichts gesendet.",
                                           "Selection, values or connection changed. Nothing sent."));
        host.release();
        return;
    }
    host.dispatch();
}
void OasisPanel::State::select() {
    if (!remember->isEnabled()) return;
    const auto token=devices->currentData().toString();
    const auto label=devices->currentText();
    if (!lct::validId(token) || !validLabel(label) || device.bound()) return;
    proposedLabel=label;
    prompt({"oasis","remember",token,"--connect","--apply"},ui::tr("Eigene OASIS bestätigen","Confirm your OASIS"),
           ui::tr("Gehört %1 eindeutig dir?\nDie App verbindet sich und speichert das Gerät nach der Firmwareprüfung.",
                  "Is %1 your own OASIS?\nThe app connects and saves it after a firmware check.").arg(label),
           [&]{return selectionExpiry.isActive() && choice.current(choiceLifetime) &&
                      devices->currentData()==token && devices->currentText()==label;});
}
void OasisPanel::State::remove() {
    if (!device.bound()) return;
    prompt({"oasis","forget",device.target,"--apply"},ui::tr("OASIS entkoppeln","Unlink OASIS"),
           ui::tr("%1 aus XMG Thermik entfernen? Das Gerät läuft weiter. Bluetooth-Kopplungen im System bleiben erhalten.",
                  "Unlink %1 from XMG Thermik? The device keeps running. System Bluetooth pairings are kept.").arg(device.label),
           []{return true;});
}
void OasisPanel::State::send(bool led) {
    if (!ready() || !trusted() || (led && !lighting->valid())) return;
    const auto draft=[&] {
        return led?lighting->arguments():QStringList{QString::number(fan->value->value()),QString::number(pump->value->value())};
    };
    const auto values=draft();
    const auto action=led?ui::tr("Beleuchtung","Lighting"):ui::tr("Kühlung","Cooling");
    const auto details=led?lighting->selection():ui::tr("Lüfter %1 %   ·   Pumpe %2 %","Fan %1 %   ·   Pump %2 %")
        .arg(values.first(),values.last());
    const auto safety=led?ui::tr("Nur die Kopf-LED ändern?","Change only the head LED?"):
        ui::tr("Nur bestätigen, wenn die OASIS angeschlossen, befüllt, entlüftet und dicht ist.",
               "Confirm only if connected, filled, bled and leak-free.");
    if (led) ledChoice=details;
    prompt(QStringList{"oasis",led?"led":"set",device.target}+values+QStringList{"--apply"},
           action,device.label+"\n\n"+details+"\n\n"+safety,
           [&]{return trusted() && (!led || lighting->valid()) && draft()==values;});
}
void OasisPanel::State::activate() {
    startupPending=false;
    const bool manual=initialStart();
    if (!ready() || (!canStart() && !manual)) return;
    const auto target=device;
    const auto fanDraft=QString::number(fan->value->value());
    const auto pumpDraft=QString::number(pump->value->value());
    const auto config=editor->curve();
    if (!oasis_curve::valid(config)) return;
    phase=Phase::Confirming;
    // A stationary unit requires an explicit manual startup with exact values.
    // Code 1 never authorizes a curve command, including after reconnection.
    const QStringList command=manual?QStringList{"oasis","set",target.target,fanDraft,pumpDraft,"--apply"}:
                                     QStringList{"oasis","watch",target.target};
    if (!host.reserve(command)) {phase=Phase::Off;refresh();return;}
    const auto initial=manual?ui::tr(
        "Durchfluss unbestätigt (Code 1). Nur bei stillstehender Pumpe und freiem Kreislauf bestätigen. "
        "Einmal manuell starten mit Lüfter %1 % und Pumpe %2 %? Kurven erst nach bestätigtem Durchfluss.\n\n",
        "Flow unconfirmed (code 1). Confirm only if the pump is stopped and the circuit is clear. "
        "Start manually once with fan %1 % and pump %2 %? Curves start only after flow is confirmed.\n\n")
        .arg(fanDraft,pumpDraft):QString{};
    const auto msg=target.label+"\n\n"+initial+editor->summary()+"\n\n"+
        ui::tr("Höherer Wert von CPU und GPU. Nur bei angeschlossener, befüllter, entlüfteter und dichter OASIS starten. "
               "XMG Thermik berechnet die Kurven auch im Infobereich. Beim Stoppen bleiben die letzten Vorgaben am Gerät.",
               "Uses the hotter of CPU and GPU. Start only if connected, filled, bled and leak-free. "
               "XMG Thermik calculates targets while running in the tray. Stopping leaves the last targets on the device.");
    QMessageBox dialog(QMessageBox::Question,ui::tr("Kühlkurven aktivieren","Start cooling curves"),msg,
                       QMessageBox::Yes|QMessageBox::Cancel,panel);
    dialog.setTextFormat(Qt::PlainText);
    dialog.setDefaultButton(QMessageBox::Cancel);
    const bool yes=dialog.exec()==QMessageBox::Yes;
    if (phase==Phase::Closed) return;
    const bool current=manual?(initialStart() && QString::number(fan->value->value())==fanDraft &&
                              QString::number(pump->value->value())==pumpDraft):canStart();
    if (!yes || phase!=Phase::Confirming || !current || device!=target || config!=editor->curve()) {
        phase=Phase::Off;
        if (yes) mark(Level::Warning,ui::tr("Start verworfen. Verbindung und Sensoren prüfen.",
                                           "Start discarded. Check connection and sensors."));
        host.release();
        return;
    }
    approved=config;
    phase=Phase::Starting;
    controller.reset();
    refresh();
    host.dispatch();
}
void OasisPanel::State::halt(Level level,const QString &why) {
    if (phase!=Phase::Starting && phase!=Phase::Running && phase!=Phase::Confirming) return;
    startupActive=awaitingFirstWrite=false;
    phase=flight.isEmpty()?Phase::Off:Phase::Stopping;
    controller.reset();
    if (modeOwned) {
        modeOwned=false;
        editor->setOverlay({});
    }
    mark(level,why+" "+(phase==Phase::Stopping?
        ui::tr("Der laufende Auftrag kann noch wirken. Keine Folgeaufträge.","The pending command can still take effect. No follow-up requests."):
        ui::tr("Automatik aus. Letzte Vorgaben können aktiv bleiben.","Automation off. Last targets may remain active.")));
}

void OasisPanel::State::dispatched(const QStringList &args) {
    issued=Stamp::now();
    flight=args;
    const auto action=args.value(actionIndex);
    if (action=="scan" || action=="saved" || action=="remember") clearSelection();
    if (action=="curve" || action=="set") {
        lastCooling=issued.boot;
        allowInitial=false;
    }
    if (action=="connect" || action=="remember") refresh();
    if (action=="set" || action=="curve" || action=="led") {
        transfer->setText(ui::tr("Warte auf GATT","Waiting for GATT"));
        tone(transfer,"#b2c9d6");
        const auto text=action=="led"?ui::tr("LED angefordert · ","Lighting requested · ")+ledChoice:
            ui::tr("%1 · Lüfter %2 % · Pumpe %3 %","%1 · fan %2 % · pump %3 %")
                .arg(action=="set"?ui::tr("Manuell","Manual"):ui::tr("Kurve","Curve"),
                     args.value(fanIndex),args.value(pumpIndex));
        log->append(Level::Info,text);
    }
}
void OasisPanel::State::failed(const QJsonObject &reply,const QString &detail) {
    forgetReading();
    const auto reason=reply["message"].toString();
    const auto stage=failureStage(reply["failure_stage"].toString());
    mark(Level::Error,stage.isEmpty()?detail:stage+" · "+detail);
    // Keep diagnostic details in the UI only. Never copy raw helper data to disk.
    if (!reason.isEmpty()) note->setToolTip(reason);
    halt(Level::Error,ui::tr("Gerät vor Ort prüfen.","Check device locally."));
}
void OasisPanel::State::rememberWrite(const QString &action,const QJsonObject &reply,const Feedback &result) {
    writeBootMs=issued.boot;
    lastWrite={{"action",action},{"age_ms",QJsonValue::Null},{"write_state",deliveryKey(result.delivery)},
               {"expected_frames",action=="led"?lightingFrames:coolingFrames},
               {"accepted_frames",QJsonValue::Null},{"ack_fan_pct",QJsonValue::Null},
               {"ack_pump_pct",QJsonValue::Null},{"setpoints_verified",false}};
    if (result.delivery==Delivery::Invalid || result.delivery==Delivery::None) return;
    lastWrite["accepted_frames"]=result.accepted;
    // Only the prefix of the enable, pump, fan sequence was acknowledged.
    // The feedback parser already compared the echoes to the immutable request.
    if (action=="led") return;
    if (result.accepted>=pumpAcknowledged) lastWrite["ack_pump_pct"]=reply["pump_pct"];
    if (result.accepted==coolingFrames) lastWrite["ack_fan_pct"]=reply["fan_pct"];
}
void OasisPanel::State::radio(const QStringList &args,const QJsonObject &reply,const Feedback &result) {
    const auto action=args.value(actionIndex);
    const bool led=action=="led";
    const bool write=action=="curve" || action=="set" || led;
    QString detail;
    if (write) {
        rememberWrite(action,reply,result);
        const auto count=ui::tr("%1/%2 GATT bestätigt","%1/%2 GATT acknowledged").arg(result.accepted).arg(result.expected);
        switch (result.delivery) {
        case Delivery::Accepted:
            detail=count;
            if (led) {
                lighting->last->setText(ui::tr("Zuletzt übertragen · ","Last sent · ")+ledChoice);
            } else {
                const auto sent=ui::tr("Zuletzt übertragen · %1 % um %2","Last sent · %1 % at %2");
                const auto time=timeText();
                fan->last->setText(sent.arg(args.value(fanIndex),time));
                pump->last->setText(sent.arg(args.value(pumpIndex),time));
            }
            break;
        case Delivery::Partial:
            detail=ui::tr("Teilübertragung · ","Partial transfer · ")+count;
            if (result.accepted>=pumpAcknowledged) {
                pump->last->setText(ui::tr("Pumpe übertragen · %1 % um %2","Pump sent · %1 % at %2")
                    .arg(args.value(pumpIndex),timeText()));
                detail+=ui::tr(" · Pumpe bestätigt, Lüfter offen"," · pump acknowledged, fan unresolved");
            }
            break;
        case Delivery::Uncertain:detail=ui::tr("Übertragung ungewiss","Transfer uncertain");break;
        case Delivery::NotSent:detail=ui::tr("Nichts gesendet","Nothing sent");break;
        default:detail=ui::tr("Ergebnis unbekannt","Result unknown");break;
        }
        if (result.delivery!=Delivery::Accepted && result.delivery!=Delivery::NotSent) {
            const auto unclear=ui::tr("Übertragung unbestätigt","Transfer unconfirmed");
            if (led) lighting->last->setText(unclear);
            else {
                if (result.accepted<pumpAcknowledged) pump->last->setText(unclear);
                fan->last->setText(unclear);
            }
        }
        transfer->setText(detail);
        tone(transfer,ink(result.delivery==Delivery::Accepted?Level::Info:Level::Error));
    }
    if (!result.usable() || !issued.current(validFor)) {
        const auto before=reply["pre_flow_code"].toInt(-1);
        if (action=="curve" && before>=0 && before<=maxCode)
            detail+=" · "+ui::tr("Vorprüfung ","Pre-check ")+flowText(before);
        if (detail.isEmpty()) detail=ui::tr("Keine gültige Antwort.","No valid response.");
        failed(reply,detail+" "+ui::tr("Verbindung erneut prüfen. Details im Hinweis.","Check connection again. Hover for details."));
        return;
    }
    const auto left=Ms(validFor)-Ms(sample_clock::bootMs()-issued.boot);
    if (left<=Ms::zero()) {failed(reply,ui::tr("Antwort abgelaufen.","Reply expired."));return;}
    const bool normal=result.flow==lct::flowNormal;
    const bool ok=reply["ok"]==true && (action!="curve" || normal);
    const bool stable=action=="watch" && ok && flow==result.flow &&
                      result.firmware==firmware->text();
    const bool handshake=action=="connect" || action=="remember";
    allowInitial=(handshake || (allowInitial && action=="watch")) &&
                 ok && result.flow==initialFlowCode && reply["connection_retained"]==true;
    flow=result.flow;
    readingVersion=versionNumber(result.firmware);
    retainedKnown=reply["connection_retained"].isBool();
    verified=issuedReading=issued;
    retained=reply["connection_retained"]==true;
    readingExpiry.start(left);
    firmware->setText(result.firmware);
    tone(firmware,ink(Level::Info));
    const auto reading=flowText(flow);
    meter->setText(reading+" · "+timeText());
    tone(meter,ink(normal?Level::Info:Level::Warning));
    if (detail.isEmpty()) detail=action=="remember"?ui::tr("OASIS gespeichert","OASIS saved"):
        ui::tr("Firmware bestätigt","Firmware confirmed");
    const auto level=!ok?Level::Error:normal?Level::Info:Level::Warning;
    if (!write) detail+=" · "+result.firmware;
    detail+=" · "+ui::tr("Durchfluss ","Flow ")+reading;
    if (!normal) detail+=". "+ui::tr("OASIS prüfen.","Check OASIS.");
    if (!ok) detail+=" "+ui::tr("Vor dem nächsten Senden Verbindung prüfen.","Check connection before sending again.");
    else if (!retained) detail+=". "+ui::tr("Für Kurven zuerst verbinden.","Connect before starting curves.");
    if (!stable) log->append(level,detail);
    if (!write) {
        if (ok && normal && retained) detail.clear();
        else detail.remove(" · "+result.firmware);
    }
    mark(level,detail,false);
    if (!reply["meter_error"].toString().isEmpty()) note->setToolTip(reply["meter_error"].toString());
    if (!ok) {
        // Even a complete write can be followed by a failed meter query.
        // Leave the actual reading visible but require a new independent check.
        verified={};
        halt(Level::Error,ui::tr("Durchfluss nach Übertragung nicht bestätigt.","Flow not confirmed after transfer."));
    } else if (!normal) {
        halt(Level::Warning,ui::tr("Normaler Durchfluss fehlt.","Normal flow not confirmed."));
    } else if (phase==Phase::Starting && (action=="watch" || action=="set")) {
        if (startupActive && !authorized()) {
            halt(Level::Warning,ui::tr("Freigabe für diese Kurven fehlt oder Startzeit abgelaufen.",
                                       "Curve approval missing or startup window expired."));
        } else if (!canStart() || editor->curve()!=approved) {
            halt(Level::Warning,ui::tr("Keine aktuelle Temperatur oder Kurve geändert.","Temperature stale or curves changed."));
        } else {
            phase=Phase::Running;
            mark(Level::Info,ui::tr("Kurven aktiv. Die höhere Temperatur bestimmt beide Vorgaben.",
                                    "Curves active. The hotter sensor drives both targets."));
        }
    }
}
void OasisPanel::State::receive(const QStringList &args,const QJsonObject &reply) {
    const auto action=args.value(actionIndex);
    const bool matches=reply["action"]==action;
    const bool ok=matches && reply["ok"]==true;
    if (action=="scan") {
        if (ok) candidates(reply);
        else failed(reply,ui::tr("Bluetooth-Suche fehlgeschlagen.","Bluetooth scan failed."));
        return;
    }
    const auto identityReply=binding(reply);
    if (action=="saved" || action=="forget") {
        const bool opening=std::exchange(firstLookup,false) && action=="saved";
        const bool empty=reply["saved"]==false && !reply.contains("id");
        if (!ok || !(empty || (action=="saved" && identityReply.bound()))) {
            bind({},false);
            failed(reply,ui::tr("Zuordnung konnte nicht geprüft werden. Lokal neu laden.","Could not verify binding. Reload locally."));
            return;
        }
        if (action=="forget") (void)revokeStartup();
        if (action=="forget" && autoLink && !approve(device.target,false))
            log->append(Level::Warning,ui::tr("Einstellung für altes Gerät konnte nicht entfernt werden.",
                                              "Could not clear previous device preference."));
        bind(identityReply,true);
        startupPending=opening && !modePriority && opened.current(startupWindow) && matchesDraft();
        if (action=="forget")
            mark(Level::Info,ui::tr("Gerät aus XMG Thermik entfernt.","Device unlinked from XMG Thermik."));
        else if (modePriority && matchesDraft())
            mark(Level::Info,ui::tr("Die Modusautomatik verwaltet die Kurven.","Automatic modes manage the curves."),false);
        else note->clear();
        return;
    }
    const bool remembering=action=="remember";
    const bool same=identityReply.bound() && (remembering?
        !device.bound() && identityReply.label==proposedLabel:
        identityReply==device && args.value(targetIndex)==device.target);
    proposedLabel.clear();
    auto result=matches?evaluate(args,reply):Feedback{};
    // Lock acquisition and binding checks may reject a command before identity lookup.
    if (!same && (result.delivery!=Delivery::NotSent || identityReply.bound())) result={};
    const bool lostBinding=reply["failure_stage"]=="binding" && !ok;
    if (lostBinding || (remembering && (!ok || !result.usable())) || (!same && (ok || identityReply.bound()))) {
        bind({},false);
        failed(reply,ui::tr("Falsche oder fehlende Zuordnung. Ergebnis unklar. Lokal neu laden.",
                            "Binding changed or missing. Result unknown. Reload locally."));
        return;
    }
    if (remembering) bind(identityReply,true);
    radio(args,reply,result);
}
void OasisPanel::State::finished(const QStringList &args,const QJsonObject &reply) {
    if (phase==Phase::Closed || flight.isEmpty() || args!=flight) return;
    const bool stopping=phase==Phase::Stopping;
    flight.clear();
    note->setToolTip({});
    const auto action=args.value(actionIndex);
    const bool reconnect=linkAttempt;
    linkAttempt=false;
    receive(args,reply);
    if (action=="connect" || action=="remember" || action=="watch") {
        if (!reconnect || !trusted() || !retained || flow!=lct::flowNormal) startupPending=false;
        if (trusted() && retained) {
            retry.reset();
            if (action=="connect" || action=="remember") {
                linkRequested=!reconnect;
                blockedLink=false;
            }
        } else {
            linkRequested=false;
            if (autoLink) retry.failed(sample_clock::bootMs());
        }
    } else if (action=="curve" || action=="set" || action=="led") {
        // With uncertain delivery only a deliberate reconnect may restore
        // access. Never schedule a recovery action on a partially applied set.
        if (!trusted() || !retained || (action!="led" && flow!=lct::flowNormal)) {
            blockedLink=true;
            linkRequested=false;
            verified={};
        }
    }
    if (stopping) {
        phase=Phase::Off;
        log->append(Level::Info,ui::tr("Vorgang beendet. Kurven aus.","Request finished. Curves off."));
    }
}
void OasisPanel::State::update(const QJsonObject &sample,bool allowCommands) {
    if (phase==Phase::Closed) return;
    const auto now=monotonicUs();
    const auto current=Stamp::now();
    bool changed=false;
    if (readingExpiry.isActive() && !issuedReading.current(validFor)) {
        expireReading();
        changed=true;
    }
    if (selectionExpiry.isActive() && !choice.current(choiceLifetime)) {
        clearSelection();
        changed=true;
    }
    auto temperature=oasis_curve::hottest(sample,now);
    Ms age{};
    if (temperature) {
        // Preserve the oldest field time, including source caches, during GUI and BLE handoff.
        const auto meta=sample["quality"].toObject();
        for (const auto *key:{"cpu_c","gpu_c"}) {
            const auto field=meta[key].toObject();
            const auto delta=std::chrono::microseconds(now-field["mono_us"].toInteger());
            age=std::max(age,std::chrono::ceil<Ms>(delta)+Ms(field["cache_ms"].toInteger()));
        }
        if (age>=sensorDeadline || age.count()>=current.boot || age.count()>=current.mono)
            temperature.reset();
    }
    editor->setTemperature(temperature);
    const auto previous=sensor;
    if (temperature) {
        sensor={current.boot-age.count(),current.mono-age.count()};
        sensorExpiry.start(sensorDeadline-age);
    } else {
        sensor={};
        sensorExpiry.stop();
    }
    const bool gap=!previous.current(sensorDeadline);
    if (gap || !temperature) {
        halt(Level::Warning,ui::tr("Temperaturdaten fehlen oder sind veraltet.","Temperature readings missing or stale."));
        changed=changed || (previous.boot>=0 || temperature.has_value());
    }
    if (changed) refresh();
    if (phase!=Phase::Running) {
        if (startupPending && (!opened.current(startupWindow,current) || !matchesDraft() || blockedLink))
            startupPending=false;
        if (startupPending && allowCommands && ready() && flight.isEmpty() && canStart()) {
            startupPending=false;
            const auto request=*consent;
            if (!panel->startChecked(request.target,request.curve,false))
                mark(Level::Warning,ui::tr("Kurven-Autostart verworfen.","Curve startup discarded."));
            return;
        }
        maintainLink(allowCommands);
        return;
    }
    const auto proposed=controller.update(approved,sample,now,current.boot);
    if (controller.failed() || !canStart() || approved!=editor->curve()) {
        halt(Level::Warning,ui::tr("Messreihe, Gerät oder Kurve nicht mehr gültig.","Sample stream, device or curves no longer valid."));
        refresh();
        return;
    }
    if (!allowCommands || !available) return;
    if (!proposed || (lastCooling>=0 && current.boot-lastCooling<oasis_curve::limits::minimumPeriod.count())) {
        if (!verified.current(monitorPeriod)) request({"oasis","watch",device.target});
        return;
    }
    const auto sampled=sensor.boot;
    const QStringList args{"oasis","curve",device.target,QString::number(proposed->fan),
                           QString::number(proposed->pump),QString::number(sampled),"--apply"};
    if (!host.reserve(args)) return;
    if (startupActive && !authorized()) {
        halt(Level::Warning,ui::tr("Freigabe für diese Kurven fehlt oder Startzeit abgelaufen.",
                                   "Curve approval missing or startup window expired."));
        host.release();
        return;
    }
    if (phase!=Phase::Running || !canStart() || device.target!=args[targetIndex]) {
        host.release();
        return;
    }
    awaitingFirstWrite=false;
    controller.sent(*proposed,current.boot);
    host.dispatch();
}
void OasisPanel::State::shutdown() {
    if (phase==Phase::Closed) return;
    const bool active=phase!=Phase::Off;
    startupActive=awaitingFirstWrite=startupPending=false;
    phase=Phase::Closed;
    if (draftTimer.isActive()) saveTargets();
    selectionExpiry.stop();
    readingExpiry.stop();
    sensorExpiry.stop();
    if (active) log->append(Level::Warning,ui::tr("Programm beendet. Keine weiteren Stellbefehle.",
                                                 "Application closing. No further commands."));
    refresh();
}
OasisPanel::OasisPanel(QWidget *parent,Host host):QWidget(parent),d(std::make_unique<State>(this,std::move(host))) {}
OasisPanel::~OasisPanel()=default;
QWidget *OasisPanel::logPage() const {return d->journal;}
void OasisPanel::setModePriority(bool enabled) {
    if (d->modePriority==enabled || d->phase==State::Phase::Closed) return;
    d->modePriority=enabled;
    if (enabled) {
        d->startupPending=false;
        if (d->startupActive)
            d->halt(Level::Info,ui::tr("Die Modusautomatik hat Vorrang.","Automatic modes take priority."));
    }
    d->refresh();
}
void OasisPanel::ready(bool available,bool reloadable) {d->availability(available,reloadable);}
void OasisPanel::dispatched(const QStringList &args) {d->dispatched(args);}
void OasisPanel::finished(const QStringList &args,const QJsonObject &reply) {d->finished(args,reply);}
void OasisPanel::updateSample(const QJsonObject &sample,bool allowCommands) {d->update(sample,allowCommands);}
QString OasisPanel::modeTarget() const {
    return d->loaded && d->device.bound() && d->phase!=State::Phase::Closed ? d->device.target : QString{};
}
oasis_curve::Curve OasisPanel::draft() const {return d->editor->curve();}
bool OasisPanel::modeOwned() const {return d->modeOwned;}
bool OasisPanel::startMode(const QString &target,const oasis_curve::Curve &curve) {
    d->startupPending=false;
    return startChecked(target,curve,true);
}
bool OasisPanel::startChecked(const QString &target,const oasis_curve::Curve &curve,bool forMode) {
    using Phase=State::Phase;
    const auto allowed=[&] {
        return forMode || (d->opened.current(startupWindow) && d->editor->curve()==curve && d->authorized());
    };
    // Never initiate a connection or the code-1 pump startup from an app rule.
    // The existing controller owns flow validation and every subsequent write.
    if (!d->ready() || !d->flight.isEmpty() || !d->canStart() || !oasis_curve::valid(curve) ||
        target.isEmpty() || modeTarget()!=target || !allowed()) return false;
    d->phase=Phase::Confirming;
    if (!d->host.reserve({"oasis","watch",target})) {
        d->phase=Phase::Off;
        d->refresh();
        return false;
    }
    if (d->phase!=Phase::Confirming || !d->canStart() || modeTarget()!=target || !allowed()) {
        if (d->phase==Phase::Confirming) d->phase=Phase::Off;
        d->host.release();
        return false;
    }
    d->approved=curve;
    d->modeOwned=forMode;
    d->startupActive=d->awaitingFirstWrite=!forMode;
    d->phase=Phase::Starting;
    d->controller.reset();
    d->editor->setLocked(true);
    if (forMode) d->editor->setOverlay(curve);
    d->refresh();
    d->host.dispatch();
    return true;
}
void OasisPanel::stopMode() {
    if (!d->modeOwned) return;
    d->halt(Level::Info,ui::tr("Modus beendet.","Mode ended."));
    d->refresh();
}
void OasisPanel::shutdown() {d->shutdown();}
QJsonObject OasisPanel::consoleStatus() const {return d->consoleStatus();}
QLabel *OasisPanel::feedback() const {return d->note;}
}
