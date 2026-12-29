#include "gaming_page.hpp"
#include "appprofiles.hpp"
#include "language.hpp"
#include "sampleclock.hpp"
#include "gaming_nm_limits.h"
#include <QComboBox>
#include <QCheckBox>
#include <QFutureWatcher>
#include <QGridLayout>
#include <QSignalBlocker>
#include <QtConcurrentRun>
#include <QDateTime>
#include <QFrame>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QScrollArea>
#include <QSettings>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>

namespace ktc::gaming {
namespace {
using ui::tr;
// Independent, versioned consent. A missing or malformed setting stays off.
constexpr auto consentKey="gaming/consent-v1";
// A prior version must never interpret explicit profile consent as permission
// for its default Gaming-WLAN profile. Never write both keys together.
constexpr auto profileKey="gaming/consent-v2";
// Drafts never confer permission, even when they describe automatic mode.
constexpr auto draftKey="gaming/draft-v1";
// Debounce consecutive edits to avoid writing per keystroke.
constexpr auto draftDelay=std::chrono::milliseconds{500};
// Bound local preferences read before parsing the single approval record.
constexpr qsizetype maxPreferenceBytes=2048;
// Keep the recent event table usable in a small scrollable window, in pixels.
constexpr int minTableHeight=170;
constexpr int timeColumn=94,levelColumn=116;
constexpr int timeIndex=0,levelIndex=1,eventIndex=2,columns=3;
// Refresh the visible page at the network observation cadence.
constexpr auto refreshPeriod=limits::heartbeat;
const QString defaultGame="PathOfExileSteam.exe";

QSettings preferences() {
    return QSettings(QSettings::IniFormat,QSettings::UserScope,"KeyTempControl","desktop");
}
QString modeKey(Mode mode) {
    switch(mode) {
    case Mode::Automatic:return "automatic";
    case Mode::Manual:return "manual";
    case Mode::Standard:return "off";
    }
    return {};
}
QByteArray encode(const Options &o,bool draft) {
    QJsonObject record{{"game",o.executable},{"probe",o.probe},{"guard",o.guard}};
    if (!o.profile.isNull()) record.insert("profile",o.profile.toString(QUuid::WithoutBraces));
    if (draft) record.insert("mode",modeKey(o.mode));
    else record.insert("enabled",true);
    return QJsonDocument(record).toJson(QJsonDocument::Compact);
}
std::optional<Options> load(bool draft=false) {
    auto store=preferences();
    store.setFallbacksEnabled(false);
    const bool bound=store.contains(profileKey);
    if (!draft && bound && store.contains(consentKey)) return {};
    const auto bytes=store.value(draft?draftKey:bound?profileKey:consentKey).toByteArray();
    if (store.status()!=QSettings::NoError || bytes.isEmpty() || bytes.size()>maxPreferenceBytes) return {};
    const auto data=QJsonDocument::fromJson(bytes).object();
    const auto game=data.value("game").toString();
    if (!apps::validExecutable(game) || !data.value("probe").isBool() || !data.value("guard").isBool()) return {};
    Options result{game,data.value("probe").toBool(),data.value("guard").toBool()};
    if (data.contains("profile")) {
        const auto id=data.value("profile").toString();
        result.profile=QUuid(id);
        if (result.profile.isNull() || result.profile.toString(QUuid::WithoutBraces)!=id) return {};
    }
    if (draft) {
        const auto mode=data.value("mode").toString();
        if (mode=="off") result.mode=Mode::Standard;
        else if (mode=="manual") result.mode=Mode::Manual;
        else if (mode!="automatic") return {};
    } else if (data.value("enabled")!=true || data.contains("mode") ||
               bound==result.profile.isNull()) return {};
    return result;
}
bool saveConsent(const std::optional<Options> &approved) {
    auto store=preferences();
    store.setFallbacksEnabled(false);
    store.remove(consentKey);
    store.remove(profileKey);
    if (approved) {
        const auto &o=*approved;
        store.setValue(o.profile.isNull()?consentKey:profileKey,encode(o,false));
    }
    store.sync();
    return store.status()==QSettings::NoError && load()==approved;
}
bool stale(const Status &s,qint64 now) {
    const auto expiry=s.phase==Phase::Waiting?apps::scanPeriod+limits::heartbeat:limits::fresh;
    return s.updatedMs<0 || now<s.updatedMs || now-s.updatedMs>expiry.count();
}
bool freshRouter(const Status &s,qint64 now) {
    return s.probing && s.metrics.lastReplyMs>=0 && now>=s.metrics.lastReplyMs &&
        now-s.metrics.lastReplyMs<=limits::fresh.count();
}
QString phaseKey(Phase phase) {
    switch(phase) {
    case Phase::Waiting:return "waiting";
    case Phase::Starting:return "starting";
    case Phase::Active:return "active";
    case Phase::Returning:return "returning";
    case Phase::Blocked:return "blocked";
    }
    return {};
}
QLabel *label(QVBoxLayout *box,const QString &s,const char *style="sub") {
    auto *l=new QLabel(s);
    l->setTextFormat(Qt::PlainText);
    l->setObjectName(style);
    l->setWordWrap(true);
    box->addWidget(l);
    return l;
}
QString describe(const Entry &e) {
    const auto value=QString::number(e.valueMs);
    switch (e.event) {
    case Event::Enabled:return tr("Gaming-Modus gestartet","Gaming mode started");
    case Event::Disabled:return tr("Gaming-Modus beendet","Gaming mode stopped");
    case Event::GameStart:return tr("Spiel erkannt","Game detected");
    case Event::GameStop:return tr("Spiel beendet oder Erkennung unterbrochen","Game ended or detection interrupted");
    case Event::AlreadyActive:return tr("Profil war bereits aktiv und bleibt bestehen","Profile was already active and will be left unchanged");
    case Event::Activate:return tr("Wechsel angefordert","Switch requested");
    case Event::Active:return tr("WLAN-Profil bestätigt","Wi-Fi profile confirmed");
    case Event::Unavailable:return tr("Kein passendes Profil am aktuellen Zugangspunkt","No matching profile at the current access point");
    case Event::Conflict:return tr("Fremde Änderung erkannt. Keine weitere Umschaltung.","External change detected. No further switch.");
    case Event::Lost:return tr("Verbindung oder Dienst nicht mehr bestätigt","Connection or service no longer confirmed");
    case Event::Restore:return tr("Rückgabe angefordert","Restoration requested");
    case Event::Restored:return tr("Vorheriges Profil bestätigt","Previous profile confirmed");
    case Event::Failed:return tr("Wechsel unbestätigt. WLAN-Profil prüfen.","Switch unconfirmed. Check Wi-Fi profile.");
    case Event::GuardReady:return tr("Lokale Scansperre angefordert. Wirkung ungeprüft.","Local scan limit requested. Effect unverified.");
    case Event::GuardUnavailable:return tr("Optionale Scanregel fehlt oder ist nicht verfügbar","Optional scan policy missing or unavailable");
    case Event::GuardReleased:return tr("Scansperre freigegeben","Scan limit released");
    case Event::Scan:return tr("NetworkManager meldet ein Scanende","NetworkManager reported scan completion");
    case Event::Spike:return tr("Router-Latenz %1 ms","Router latency %1 ms").arg(value);
    case Event::Overlap:return tr("Scanende nahe einer Router-Spitze von %1 ms","Scan completion near a %1 ms router spike").arg(value);
    case Event::ProbeUnavailable:return tr("Router-Test belegt, beendet oder nicht verfügbar","Router test busy, stopped or unavailable");
    case Event::Stale:return tr("Messlücke oder veralteter Zustand","Measurement gap or stale state");
    }
    return {};
}
QString level(Level l) {
    switch (l) {
    case Level::Error:return tr("Fehler","Error");
    case Level::Warning:return tr("Warnung","Warning");
    case Level::Info:return "Info";
    }
    return {};
}
QString phaseName(const Status &s,bool automatic) {
    switch (s.phase) {
    case Phase::Waiting:return automatic?tr("Warte auf das Spiel","Waiting for the game"):tr("Profil wird geprüft","Checking profile");
    case Phase::Starting:return tr("WLAN-Wechsel läuft","Switching Wi-Fi profile");
    case Phase::Returning:return tr("Vorheriges Profil wird geprüft","Verifying previous profile");
    case Phase::Blocked:return automatic?
        tr("Pausiert bis zum Spielende. Siehe Protokoll.","Paused until the game ends. See log."):
        tr("Pausiert. Verbindung prüfen und Modus neu starten.","Paused. Check your connection and restart the mode.");
    case Phase::Active:return s.owned?
        (automatic?tr("Profil aktiv · Rückgabe nach Spielende","Profile active · restore on game exit"):
                   tr("Profil aktiv · Rückgabe beim Ausschalten","Profile active · restore when disabled")):
        tr("Profil war bereits aktiv · kein Rückwechsel","Profile was already active · no switch back");
    }
    return {};
}
}
Page::Page(std::shared_ptr<netdiag::Feed> feed,QWidget *parent)
    :QWidget(parent),feed_(std::move(feed)) {
    auto *layout=new QVBoxLayout(this);
    layout->setContentsMargins(0,0,0,0);
    auto *area=new QScrollArea;
    area->setFrameShape(QFrame::NoFrame);
    area->setWidgetResizable(true);
    layout->addWidget(area);
    auto *body=new QWidget;
    auto *box=new QVBoxLayout(body);
    area->setWidget(body);
    auto *card=new QFrame;
    card->setObjectName("box");
    auto *inside=new QVBoxLayout(card);
    box->addWidget(card);
    auto *top=new QHBoxLayout;
    inside->addLayout(top);
    auto *heading=new QLabel(ui::tr("Gaming-Modus","Gaming mode"));
    heading->setObjectName("title");
    top->addWidget(heading);
    top->addStretch();
    button_=new QPushButton;
    button_->setObjectName("gamingToggle");
    top->addWidget(button_);
    phase_=label(inside,{},"notice");
    auto *form=new QGridLayout;
    inside->addLayout(form);
    mode_=new QComboBox;
    mode_->setObjectName("gamingMode");
    mode_->addItem(ui::tr("Standard · WLAN unverändert","Standard · leave Wi-Fi unchanged"),int(Mode::Standard));
    mode_->addItem(ui::tr("Automatisch bei Spielstart","Automatically on game launch"),int(Mode::Automatic));
    mode_->addItem(ui::tr("Jetzt bis zum Ausschalten","Now until disabled"),int(Mode::Manual));
    profile_=new QComboBox;
    profile_->setObjectName("gamingProfile");
    profile_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    profile_->addItem(nm_limits::gamingName,QUuid{});
    reload_=new QPushButton(ui::tr("Profile prüfen","Check profiles"));
    reload_->setObjectName("gamingProfiles");
    reload_->setToolTip(ui::tr("Liest passende gespeicherte Profile ohne WLAN-Suche.",
                              "Reads matching saved profiles without a Wi-Fi scan."));
    gameLabel_=new QLabel(ui::tr("Spiel · Dateiname","Game executable"));
    game_=new QLineEdit(defaultGame);
    game_->setObjectName("gamingExecutable");
    game_->setMaxLength(apps::maxExecutable);
    form->addWidget(new QLabel(ui::tr("WLAN-Modus","Wi-Fi mode")),0,0);
    form->addWidget(mode_,0,1,1,2);
    form->addWidget(new QLabel(ui::tr("WLAN-Profil","Wi-Fi profile")),1,0);
    form->addWidget(profile_,1,1);
    form->addWidget(reload_,1,2);
    form->addWidget(gameLabel_,2,0);
    form->addWidget(game_,2,1,1,2);
    form->setColumnStretch(1,1);
    profileState_=label(inside,ui::tr("Nur gespeicherte Profile mit fester Bindung an den aktuellen Zugangspunkt.",
                                      "Only saved profiles pinned to the current access point."));
    probe_=new QCheckBox(ui::tr("Router-Latenz messen · höchstens ein Ping pro Sekunde","Measure router latency · up to one ping per second"));
    guard_=new QCheckBox(ui::tr("Zusätzliche Scananfragen einschränken · optionale Systemregel","Limit extra scan requests · optional system policy"));
    probe_->setObjectName("gamingProbe");
    guard_->setObjectName("gamingGuard");
    probe_->setChecked(true);
    inside->addWidget(probe_);
    inside->addWidget(guard_);
    guardState_=label(inside,{});
    notice_=label(inside,{},"notice");
    latency_=label(box,{},"heading");
    counts_=label(box,{});
    label(box,ui::tr("Paketverlust und Verlauf findest du in der Netzwerkdiagnose.",
                     "See network diagnostics for packet loss and history."));
    label(box,ui::tr("Ereignisse · neueste zuerst","Events · newest first"),"heading");
    table_=new QTableWidget(0,columns);
    table_->setObjectName("gamingEvents");
    table_->setMinimumHeight(minTableHeight);
    table_->setHorizontalHeaderLabels({ui::tr("Zeit","Time"),ui::tr("Stufe","Level"),ui::tr("Ereignis","Event")});
    table_->verticalHeader()->hide();
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setColumnWidth(timeIndex,timeColumn);
    table_->setColumnWidth(levelIndex,levelColumn);
    table_->horizontalHeader()->setStretchLastSection(true);
    box->addWidget(table_,1);
    auto *path=label(box,ui::tr("Lokales Protokoll · maximal 2 × 1 MiB\n%1","Local log · up to 2 × 1 MiB\n%1").arg(Log::path()));
    path->setTextInteractionFlags(Qt::TextSelectableByMouse);
    timer_=new QTimer(this);
    timer_->setInterval(refreshPeriod);
    connect(timer_,&QTimer::timeout,this,[this]{
        if (stopping_ || isVisible()) refresh();
    });
    draftTimer_=new QTimer(this);
    draftTimer_->setSingleShot(true);
    draftTimer_->setInterval(draftDelay);
    connect(draftTimer_,&QTimer::timeout,this,[this]{flushDraft();refresh();});
    connect(button_,&QPushButton::clicked,this,[this]{toggle();});
    connect(reload_,&QPushButton::clicked,this,[this]{loadProfiles();});
    if (feed_) {
        const auto consent=load();
        const auto initial=consent?consent:load(true);
        if (initial) {
            mode_->setCurrentIndex(mode_->findData(int(initial->mode)));
            if (!initial->profile.isNull()) {
                profile_->addItem(ui::tr("Gespeichertes Profil","Saved profile"),initial->profile);
                profile_->setCurrentIndex(profile_->findData(initial->profile));
            }
            game_->setText(initial->executable);
            probe_->setChecked(initial->probe);
            guard_->setChecked(initial->guard);
        }
        if (consent) begin(*consent);
    }
    connect(mode_,&QComboBox::currentIndexChanged,this,[this]{edited();});
    connect(profile_,&QComboBox::currentIndexChanged,this,[this]{edited();});
    connect(game_,&QLineEdit::textChanged,this,[this]{edited();});
    connect(probe_,&QCheckBox::toggled,this,[this]{edited();});
    connect(guard_,&QCheckBox::toggled,this,[this]{edited();});
    refresh();
}
Page::~Page() {shutdown();}
void Page::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    refresh();
    loadProfiles();
}
void Page::loadProfiles() {
    if (!feed_ || listing_ || closing_ || busy_ || stopping_) return;
    listing_=true;
    reload_->setEnabled(false);
    profile_->setEnabled(false);
    profileState_->setText(ui::tr("Gespeicherte Profile werden geprüft …","Checking saved profiles …"));
    // Exactly one outstanding, read-only snapshot. The background work
    // captures no GUI objects and cannot outlive a permission it never has.
    auto *watcher=new QFutureWatcher<QList<ProfileChoice>>(this);
    connect(watcher,&QFutureWatcherBase::finished,this,[this,watcher]{
        watcher->deleteLater();
        listing_=false;
        if (closing_ || stopping_) return;
        if (busy_) {
            // A confirmation dialog owns a frozen profile choice.
            profileState_->setText(ui::tr("Profilprüfung unterbrochen.","Profile check interrupted."));
            refresh();
            return;
        }
        listed_=true;
        choices_=watcher->result();
        const auto selected=profile_->currentData().toUuid();
        const QSignalBlocker block(profile_);
        profile_->clear();
        profile_->addItem(nm_limits::gamingName,QUuid{});
        for (const auto &item:choices_) {
            if (item.id.isNull()) continue;
            profile_->addItem(item.name,item.id);
        }
        if (profile_->findData(selected)<0)
            profile_->addItem(ui::tr("Gespeichertes Profil · derzeit nicht verfügbar",
                                     "Saved profile · currently unavailable"),selected);
        profile_->setCurrentIndex(profile_->findData(selected));
        refresh();
    });
    watcher->setFuture(QtConcurrent::run([]{return Network::choices();}));
}
Options Page::selection() const {
    return {game_->text(),probe_->isChecked(),guard_->isChecked(),
            static_cast<Mode>(mode_->currentData().toInt()),profile_->currentData().toUuid()};
}
void Page::edited() {
    if (!feed_ || worker_ || closing_ || stopping_) return;
    if (selection().mode!=Mode::Automatic && !apps::validExecutable(game_->text())) {
        const QSignalBlocker block(game_);
        game_->setText(defaultGame);
    }
    dirty_=true;
    draftTimer_->start();
    refresh();
}
void Page::flushDraft() {
    draftTimer_->stop();
    if (!dirty_ || !feed_) return;
    dirty_=false;
    const auto draft=selection();
    if (!apps::validExecutable(draft.executable)) return;
    auto store=preferences();
    store.setFallbacksEnabled(false);
    const auto bytes=encode(draft,true);
    if (store.value(draftKey).toByteArray()!=bytes) store.setValue(draftKey,bytes);
    store.sync();
    draftFailed_=store.status()!=QSettings::NoError || load(true)!=draft;
}
void Page::begin(const Options &options) {
    approved_=options;
    worker_=std::make_unique<Worker>(options,feed_);
    timer_->start();
}
void Page::toggle() {
    if (closing_ || stopping_ || busy_ || !feed_ || !button_->isEnabled()) return;
    QScopedValueRollback reserve(busy_,true);
    if (worker_) {
        stopping_=true;
        worker_->stop();
        saveFailed_=!saveConsent(std::nullopt);
        // 0.22 stored only the approval. Keep the user's options as a draft
        // after withdrawal, without persisting an active manual session.
        dirty_=true;
        flushDraft();
    } else {
        const auto draft=selection();
        if (draft.mode==Mode::Standard || !apps::validExecutable(draft.executable) ||
            profile_->currentIndex()<0) return;
        const bool automatic=draft.mode==Mode::Automatic;
        const auto label=profile_->currentText();
        auto text=automatic?
            ui::tr("Bei jedem Start von %1 darf XMG Thermik zum Profil „%2“ wechseln. Die Freigabe bleibt beim nächsten App-Start erhalten.",
                   "Whenever %1 starts, XMG Thermik may switch to the “%2” profile. Approval persists across app launches.").arg(draft.executable,label):
            ui::tr("XMG Thermik darf jetzt zum Profil „%1“ wechseln. Der Modus endet beim Ausschalten oder Beenden der App.",
                   "XMG Thermik may now switch to “%1”. The mode ends when disabled or when the app quits.").arg(label);
        text+=ui::tr("\n\nEin Wechsel kann die Verbindung kurz unterbrechen. Die App gibt eigene Wechsel anschließend zurück und speichert Ereignisse lokal.",
                     "\n\nA switch can briefly disconnect you. The app restores only its own changes and logs events locally.");
        if (draft.probe) text+=ui::tr("\n\nDer Test sendet nur Pings an den jeweiligen lokalen Router.","\n\nThe test sends pings only to the current local router.");
        if (draft.guard) text+=ui::tr("\n\nDie optionale Regel betrifft WLAN-Suchanfragen deines lokalen Kontos auf allen Adaptern. Funkmessungen des Routers bleiben möglich.",
                                      "\n\nThe optional rule covers Wi-Fi searches by this local account on all adapters. Router measurements remain possible.");
        QMessageBox confirm(QMessageBox::Question,ui::tr("Gaming-Modus einschalten?","Enable gaming mode?"),text,
                            QMessageBox::Yes|QMessageBox::Cancel,this);
        confirm.setTextFormat(Qt::PlainText);
        confirm.setDefaultButton(QMessageBox::Cancel);
        if (confirm.exec()!=QMessageBox::Yes || closing_ || worker_ ||
            draft!=selection() || label!=profile_->currentText()) return;
        flushDraft();
        saveFailed_=!saveConsent(automatic?std::optional<Options>(draft):std::nullopt);
        if (!saveFailed_ && !closing_) begin(draft);
    }
    refresh();
}
void Page::shutdown() {
    if (closing_) return;
    closing_=true;
    if (worker_) worker_->stop();
    flushDraft();
}
bool Page::settled() const { return !worker_ || worker_->status().finished; }
bool Page::uncertain() const { return (worker_?worker_->status():last_).uncertain; }

QJsonObject Page::consoleStatus() const {
    const auto s=worker_?worker_->status():last_;
    const bool running=worker_ && !s.finished;
    const auto now=sample_clock::bootMs();
    const bool fresh=running && !stopping_ && !closing_ && !stale(s,now);
    const bool live=fresh && s.phase==Phase::Active;
    const auto mode=running?approved_.mode:Mode::Standard;
    const bool automatic=mode==Mode::Automatic;
    const bool scanned=live && (s.metrics.scanKnown || s.metrics.scans>0);
    const bool measured=live && s.metrics.lastReplyMs>=0;
    const auto phase=!running?QString("off"):(stopping_ || closing_)?QString("stopping"):phaseKey(s.phase);
    const QJsonValue unavailable=QJsonValue::Null;
    return {{"available",bool(feed_)},{"mode",modeKey(mode)},{"phase",phase},{"fresh",fresh},
            {"game_detected",fresh && automatic?QJsonValue(s.game):unavailable},
            {"profile_confirmed",live},{"profile_owned",live?QJsonValue(s.owned):unavailable},
            {"guard_requested",running && approved_.guard},{"guard_ready",live && s.guardReady},
            {"probe_requested",running && approved_.probe},{"probing",live && s.probing},
            {"router_ms",live && freshRouter(s,now)?QJsonValue(s.metrics.latencyMs):unavailable},
            {"scans",scanned?QJsonValue(s.metrics.scans):unavailable},
            {"spikes",measured?QJsonValue(s.metrics.spikes):unavailable},
            {"nearby",scanned && measured?QJsonValue(s.metrics.nearby):unavailable},
            {"uncertain",s.uncertain},{"log_error",s.logError}};
}

void Page::refresh() {
    const auto snapshot=worker_?worker_->status():last_;
    const bool running=worker_ && !snapshot.finished;
    // Even an immediate worker exit must not re-arm the toggle during the
    // click that stopped it. Complete the transition on the next UI tick.
    if (snapshot.finished && worker_ && !busy_) {
        worker_.reset();
        stopping_=false;
        timer_->stop();
    }
    const auto draft=worker_?approved_:selection();
    const bool edit=feed_ && !worker_ && !closing_ && !stopping_;
    const bool automatic=draft.mode==Mode::Automatic;
    const bool standard=draft.mode==Mode::Standard;
    const bool valid=apps::validExecutable(draft.executable);
    const auto found=std::find_if(choices_.cbegin(),choices_.cend(),[&](const auto &item){
        return item.id==draft.profile;
    });
    const bool matched=found!=choices_.cend();
    const bool known=(automatic && draft.profile.isNull()) || (matched && !listing_);
    button_->setEnabled(feed_ && !closing_ && !stopping_ &&
                        (running || (!standard && valid && known)));
    button_->setText(stopping_?ui::tr("Wird beendet …","Stopping …"):running?
        ui::tr("Ausschalten","Disable"):ui::tr("Einschalten …","Enable …"));
    mode_->setEnabled(edit);
    profile_->setEnabled(edit && !standard && !listing_);
    reload_->setEnabled(edit && !standard && !listing_);
    game_->setVisible(automatic);
    gameLabel_->setVisible(automatic);
    game_->setEnabled(edit && automatic);
    probe_->setEnabled(edit && !standard);
    guard_->setEnabled(edit && !standard);
    const auto now=sample_clock::bootMs();
    const bool outdated=running && stale(snapshot,now);
    const bool live=running && !stopping_ && !closing_ && !outdated && snapshot.phase==Phase::Active;
    phase_->setText(!feed_?ui::tr("Nur in der lokalen Hauptsitzung verfügbar","Only available in the local main session"):
        !running?ui::tr("Aus · Einstellungen werden lokal gespeichert","Off · settings saved locally"):
        outdated?ui::tr("Keine aktuelle Bestätigung","Awaiting a fresh observation"):phaseName(snapshot,automatic));
    if (!listing_ && listed_) {
        profileState_->setText(live?ui::tr("Ausgewähltes Profil bestätigt.","Selected profile confirmed."):
            choices_.isEmpty()?ui::tr("Kein passendes Profil. In NetworkManager ein WLAN-Profil an den aktuellen Zugangspunkt binden.",
                                     "No matching profile. Pin a saved Wi-Fi profile to the current access point in NetworkManager."):
            !matched?ui::tr("Gewähltes Profil hier nicht verfügbar. Bitte ein passendes Profil auswählen.",
                           "Selected profile unavailable here. Choose a matching profile."):
            found->active?ui::tr("Bei der letzten Prüfung bereits aktiv.","Already active at the last check."):
                          ui::tr("Bei der letzten Prüfung passend zum Zugangspunkt.","Matched the access point at the last check."));
    }
    guardState_->setVisible(!standard && draft.guard);
    guardState_->setText(live && snapshot.guardReady?
        ui::tr("Scanregel angefordert · Wirkung am System ungeprüft","Scan policy requested · enforcement unverified"):
        live?ui::tr("Scanregel nicht verfügbar. Einrichtung siehe docs/SCAN_GUARD.md.","Scan policy unavailable. See docs/SCAN_GUARD.md for setup."):
             ui::tr("Die optionale Regel gilt erst bei bestätigtem Profil.","The optional policy requires a confirmed profile."));
    QStringList warnings;
    if (!valid) warnings<<ui::tr("Bitte nur den exakten Dateinamen eintragen.","Enter only the exact executable filename.");
    if (draftFailed_) warnings<<ui::tr("Lokaler Entwurf nicht gespeichert.","Local draft was not saved.");
    if (saveFailed_) warnings<<ui::tr("Einstellung nicht gespeichert. Freigabe vor dem nächsten Start prüfen.","Setting not saved. Check approval before restarting.");
    if (snapshot.logError) warnings<<ui::tr("Dateiprotokoll unvollständig. RAM-Verlauf beachten.","File log incomplete. Check memory history.");
    if (snapshot.uncertain) warnings<<ui::tr("Profilwechsel unbestätigt. WLAN prüfen.","Profile switch unconfirmed. Check Wi-Fi.");
    notice_->setText(warnings.join(" "));
    notice_->setVisible(!warnings.isEmpty());
    const auto &m=snapshot.metrics;
    const bool fresh=live && freshRouter(snapshot,now);
    latency_->setText(ui::tr("Router · %1","Router · %1").arg(fresh?QString::number(m.latencyMs,'f',1)+" ms":ui::tr("k. A.","n/a")));
    const auto unavailable=ui::tr("k. A.","n/a");
    const bool scanned=live && (m.scanKnown || m.scans>0);
    const bool measured=live && m.lastReplyMs>=0;
    counts_->setText(ui::tr("Scanenden %1    ·    Spitzen über %2 ms    %3    ·    Davon nahe einem Scanende (±1 s)    %4",
                           "Scan completions %1    ·    Spikes over %2 ms    %3    ·    Near a scan completion (±1 s)    %4")
        .arg(scanned?QString::number(m.scans):unavailable).arg(limits::spikeMs)
        .arg(measured?QString::number(m.spikes):unavailable)
        .arg(scanned && measured?QString::number(m.nearby):unavailable));
    if (last_.events!=snapshot.events) {
        // Reuse the visible tail of the bounded journal. An unseen batch
        // or a new worker may replace the whole history.
        const auto count=snapshot.events.size();
        auto retained=std::min(count,last_.events.size());
        while (retained && !std::equal(last_.events.cend()-retained,last_.events.cend(),
                                       snapshot.events.cbegin())) --retained;
        table_->setRowCount(int(retained));
        for (auto it=snapshot.events.cbegin()+retained;it!=snapshot.events.cend();++it) {
            constexpr int row=0; // Prepend newest arrivals.
            table_->insertRow(row);
            table_->setItem(row,timeIndex,new QTableWidgetItem(QDateTime::fromMSecsSinceEpoch(it->utcMs).toString("HH:mm:ss")));
            table_->setItem(row,levelIndex,new QTableWidgetItem(level(it->level)));
            const auto description=describe(*it);
            auto *item=new QTableWidgetItem(description);
            item->setToolTip(description);
            table_->setItem(row,eventIndex,item);
        }
    }
    last_=snapshot;
}
}
