#include "gaming_page.hpp"
#include "network_strip.hpp"
#include "net_limits.h"
#include <QLocale>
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
#include "center_art.hpp"
#include <QSettings>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace ktc::gaming {
namespace {
using ui::tr;
// Independent, versioned consent. A missing or malformed setting stays off.
constexpr auto consentKey="gaming/consent-v1";
// A prior version must never interpret explicit profile consent as permission
// for its default Gaming-WLAN profile. Never write both keys together.
constexpr auto profileKey="gaming/consent-v2";
// Older clients would interpret monitor-only approval as a switch request.
constexpr auto currentKey="gaming/consent-v3";
// Drafts never confer permission, even when they describe automatic mode.
constexpr auto draftKey="gaming/draft-v1";
// Debounce consecutive edits to avoid writing per keystroke.
constexpr auto draftDelay=std::chrono::milliseconds{500};
// Bound local preferences read before parsing the single approval record.
constexpr qsizetype maxPreferenceBytes=2048;
// Keep the recent event table usable in a small scrollable window, in pixels.
constexpr int minTableHeight=145;
// Minimum logical width for each side of the network settings panel.
constexpr int columnWidthPx=392;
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
    QJsonObject record{{"game",o.executable},{"probe",o.probe},{"guard",o.guard},{"switch",o.allowSwitch}};
    if (!o.profile.isNull()) record.insert("profile",o.profile.toString(QUuid::WithoutBraces));
    if (draft) record.insert("mode",modeKey(o.mode));
    else record.insert("enabled",true);
    return QJsonDocument(record).toJson(QJsonDocument::Compact);
}
std::optional<Options> load(bool draft=false) {
    auto store=preferences();
    store.setFallbacksEnabled(false);
    const bool bound=store.contains(profileKey);
    const bool current=store.contains(currentKey);
    if (!draft && int(current)+int(bound)+int(store.contains(consentKey))>1) return {};
    const auto bytes=store.value(draft?draftKey:current?currentKey:bound?profileKey:consentKey).toByteArray();
    if (store.status()!=QSettings::NoError || bytes.isEmpty() || bytes.size()>maxPreferenceBytes) return {};
    const auto data=QJsonDocument::fromJson(bytes).object();
    const auto game=data.value("game").toString();
    if (!apps::validExecutable(game) || !data.value("probe").isBool() || !data.value("guard").isBool()) return {};
    Options result{game,data.value("probe").toBool(),data.value("guard").toBool()};
    if (draft || current) result.allowSwitch=data.value("switch")==true;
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
               (!current && bound==result.profile.isNull()) || (current && !data.value("switch").isBool())) return {};
    return result;
}
bool saveConsent(const std::optional<Options> &approved) {
    auto store=preferences();
    store.setFallbacksEnabled(false);
    store.remove(consentKey);
    store.remove(profileKey);
    store.remove(currentKey);
    if (approved) {
        const auto &o=*approved;
        store.setValue(currentKey,encode(o,false));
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
    auto *box=new QVBoxLayout(this);
    box->setContentsMargins(0,14,0,0);
    box->setSpacing(13);
    box->addWidget(strip_=new NetworkStrip);
    connect(strip_->diagnostics,&QPushButton::clicked,this,[this]{if (openDiagnostics) openDiagnostics();});
    columns_=new QBoxLayout(QBoxLayout::TopToBottom);
    columns_->setObjectName("networkColumns");
    columns_->setSpacing(12);
    box->addLayout(columns_);
    auto *measurement=new QFrame;
    measurement->setObjectName("box");
    auto *stats=new QVBoxLayout(measurement);
    stats->setContentsMargins(18,14,18,14);
    stats->setSpacing(9);
    auto *header=new QHBoxLayout;
    header->addWidget(center::symbol(center::Icon::Pulse,QColor("#ffb573")));
    header->addWidget(center::label(ui::tr("Router und WLAN","Router and Wi-Fi"),"heading"),1);
    measure_=new QCheckBox(ui::tr("Router live messen","Measure router live"));
    measure_->setObjectName("liveRouter");
    measure_->setToolTip(ui::tr("Bis zu ein Ping pro Sekunde zum lokalen Router, solange dieser Reiter offen ist.",
                                "Up to one ping per second to the local router while this tab is open."));
    header->addWidget(measure_);
    stats->addLayout(header);
    monitor_=label(stats,{});
    const auto stat=[&](center::Icon icon,const QString &caption,const QString &id,const QString &tip) {
        auto *row=new QHBoxLayout;
        row->addWidget(center::symbol(icon,QColor("#89bdff"),16));
        auto *title=center::label(caption,"sub");
        title->setWordWrap(true);
        title->setToolTip(tip);
        row->addWidget(title,1);
        auto *value=center::label("—");
        value->setObjectName(id);
        value->setAccessibleName(caption);
        value->setToolTip(tip);
        row->addWidget(value);
        stats->addLayout(row);
        return value;
    };
    response_=stat(center::Icon::Gauge,ui::tr("Pünktliche Antworten · 60 s","On-time replies · 60 s"),"routerReplies",
        ui::tr("Antworten vor Fristablauf im Verhältnis zu abgeschlossenen Versuchen. Offene Anfragen zählen nicht.",
               "Replies before the deadline out of completed attempts. Pending requests are excluded."));
    quality_=stat(center::Icon::Chart,ui::tr("Median / Schwankung · 60 s","Median / variation · 60 s"),"routerQuality",
        ui::tr("Mittlere absolute Differenz aufeinanderfolgender rechtzeitiger Antworten. Eine einzelne Antwort genügt dafür nicht.",
               "Mean absolute change between consecutive on-time replies. A single reply is insufficient."));
    counts_=stat(center::Icon::Refresh,ui::tr("WLAN-Scans","Wi-Fi scans"),"networkScans",
        ui::tr("Beobachtete Scanenden. Die App startet keine WLAN-Suche.","Observed scan completions. No Wi-Fi scans are requested."));
    spikes_=stat(center::Icon::Pulse,ui::tr("Spitzen über %1 ms","Spikes over %1 ms").arg(limits::spikeMs),"networkSpikes",
        ui::tr("Gezählt werden rechtzeitige Routerantworten.","Only on-time router replies are counted."));
    nearby_=stat(center::Icon::Network,ui::tr("Nahe am Scanende","Near scan end"),"networkNearby",
        ui::tr("Spitzen bis eine Sekunde vor oder nach einem Scanende. Die zeitliche Nähe belegt keine Ursache.",
               "Spikes within one second of scan completion. Proximity does not prove causation."));
    stats->addStretch();
    connect(measure_,&QCheckBox::toggled,this,[this]{
        probeNotice_.clear();
        refresh();
    });
    auto *card=new QFrame;
    card->setObjectName("box");
    auto *inside=new QVBoxLayout(card);
    inside->setContentsMargins(18,14,18,14);
    inside->setSpacing(9);
    columns_->addWidget(measurement,1);
    columns_->addWidget(card,1);
    auto *top=new QHBoxLayout;
    inside->addLayout(top);
    top->addWidget(center::symbol(center::Icon::Network,QColor("#58e0c0")));
    auto *heading=new QLabel(ui::tr("WLAN-Steuerung","Wi-Fi controls"));
    heading->setObjectName("heading");
    top->addWidget(heading);
    top->addStretch();
    button_=new QPushButton;
    button_->setObjectName("gamingToggle");
    top->addWidget(button_);
    phase_=label(inside,{},"notice");
    standalone_=new QWidget;
    auto *form=new QGridLayout(standalone_);
    form->setContentsMargins(0,0,0,0);
    inside->addWidget(standalone_);
    mode_=new QComboBox;
    mode_->setObjectName("gamingMode");
    mode_->addItem(ui::tr("Aus · nur Anzeige","Off · display only"),int(Mode::Standard));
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
    switch_=new QCheckBox(ui::tr("Profil wechseln","Switch profile"));
    switch_->setObjectName("allowWifiSwitch");
    form->addWidget(mode_,0,0,1,2);
    form->addWidget(gameLabel_,1,0,1,2);
    form->addWidget(game_,2,0,1,2);
    form->addWidget(switch_,3,0,1,2);
    form->addWidget(profile_,4,0);
    form->addWidget(reload_,4,1);
    form->setColumnStretch(0,1);
    profileState_=label(inside,ui::tr("Nur gespeicherte Profile mit fester Bindung an den aktuellen Zugangspunkt.",
                                      "Only saved profiles pinned to the current access point."));
    probe_=new QCheckBox(ui::tr("Router-Latenz messen · höchstens ein Ping pro Sekunde","Measure router latency · up to one ping per second"));
    guard_=new QCheckBox(ui::tr("Zusätzliche Scananfragen einschränken · optionale Systemregel","Limit extra scan requests · optional system policy"));
    probe_->setObjectName("gamingProbe");
    guard_->setObjectName("gamingGuard");
    probe_->setChecked(true);
    auto *options=new QVBoxLayout;
    probe_->setToolTip(probe_->text());
    guard_->setToolTip(guard_->text());
    probe_->setText(ui::tr("Router im aktiven Profil messen","Measure router during active profile"));
    guard_->setText(ui::tr("Zusätzliche WLAN-Scans begrenzen","Limit extra Wi-Fi scans"));
    options->addWidget(probe_);
    options->addWidget(guard_);
    inside->addLayout(options);
    guardState_=label(inside,{});
    notice_=label(inside,{},"notice");
    inside->addStretch();
    overview_=new QPushButton(ui::tr("Zur Modusübersicht","Open mode overview"));
    overview_->setObjectName("openNetworkModes");
    connect(overview_,&QPushButton::clicked,this,[this]{if (openModes) openModes();});
    inside->addWidget(overview_);
    auto *monitor=new QFrame;
    monitor->setObjectName("box");
    box->addWidget(monitor,1);
    auto *live=new QVBoxLayout(monitor);
    live->setContentsMargins(18,14,18,14);
    auto *events=new QHBoxLayout;
    events->addWidget(center::label(ui::tr("Ereignisse","Events"),"heading"));
    events->addWidget(eventSource_=center::label({},"sub"),1);
    eventSource_->setAlignment(Qt::AlignRight|Qt::AlignVCenter);
    eventSource_->setWordWrap(true);
    live->addLayout(events);
    empty_=label(live,ui::tr("Noch keine Ereignisse in diesem Zeitraum.","No events in this period yet."));
    empty_->setAlignment(Qt::AlignLeft|Qt::AlignTop);
    live->setStretchFactor(empty_,1);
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
    live->addWidget(table_,1);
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
            switch_->setChecked(initial->allowSwitch);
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
    connect(switch_,&QCheckBox::toggled,this,[this]{edited();});
    refresh();
}
void Page::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    const int minWidth=columns_->itemAt(0)->minimumSize().width()+columns_->itemAt(1)->minimumSize().width();
    const int threshold=std::max(2*columnWidthPx,minWidth)+columns_->spacing();
    columns_->setDirection(width()>threshold?QBoxLayout::LeftToRight:QBoxLayout::TopToBottom);
}
Page::~Page() {shutdown();}
void Page::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    timer_->start();
    refresh();
    loadProfiles();
}
void Page::hideEvent(QHideEvent *event) {
    stopPreview();
    strip_->clear();
    if (!worker_) timer_->stop();
    QWidget::hideEvent(event);
}
void Page::stopPreview() {
    if (ticket_) feed_->stopGateway(std::exchange(ticket_,0));
    const QSignalBlocker block(measure_);
    measure_->setChecked(false);
    probeNotice_.clear();
    preview_={};
    previewEvents_.clear();
    link_={};
}
void Page::loadProfiles() {
    if (!feed_ || reserved_ || listing_ || closing_ || busy_ || stopping_ || worker_ ||
        !switch_->isChecked() || selection().mode==Mode::Standard) return;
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
            static_cast<Mode>(mode_->currentData().toInt()),profile_->currentData().toUuid(),switch_->isChecked()};
}
void Page::edited() {
    if (!feed_ || worker_ || closing_ || stopping_) return;
    if (selection().mode!=Mode::Automatic && !apps::validExecutable(game_->text())) {
        const QSignalBlocker block(game_);
        game_->setText(defaultGame);
    }
    if (!switch_->isChecked() || selection().mode==Mode::Standard) listed_=false;
    else if (!listed_) loadProfiles();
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
    stopPreview();
    approved_=options;
    worker_=std::make_unique<Worker>(options,feed_);
    timer_->start();
}
void Page::toggle() {
    if (closing_ || reserved_ || stopping_ || busy_ || !feed_ || !button_->isEnabled()) return;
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
        if (!draft.allowSwitch) {
            text=automatic?ui::tr("Beim Start von %1 das verbundene WLAN überwachen? Die Freigabe bleibt gespeichert.",
                                  "Monitor the connected Wi-Fi when %1 starts? Approval persists.").arg(draft.executable):
                           ui::tr("Das verbundene WLAN bis zum Ausschalten überwachen?","Monitor the connected Wi-Fi until disabled?");
            text+=ui::tr("\n\nDie Verbindung bleibt bestehen. Ereignisse werden lokal gespeichert.",
                         "\n\nThe connection is left in place. Events are stored locally.");
        } else text+=ui::tr("\n\nEin Wechsel kann die Verbindung kurz unterbrechen. Die App gibt eigene Wechsel anschließend zurück und speichert Ereignisse lokal.",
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
    stopPreview();
    if (worker_) worker_->stop();
    flushDraft();
}
bool Page::reserveModes() {
    if (!feed_ || closing_ || busy_ || stopping_ || reserved_) return false;
    if (worker_) {
        const auto state=worker_->status();
        if (approved_.mode!=Mode::Automatic || state.phase!=Phase::Waiting || state.game) return false;
        resume_=approved_;
        stopping_=true;
        worker_->stop();
    }
    stopPreview();
    reserved_=true;
    refresh();
    return true;
}
bool Page::readyForMode() {
    if (!reserved_ || closing_) return false;
    if (worker_ && worker_->status().finished) refresh();
    return !worker_ && !stopping_ && !uncertain();
}
bool Page::runMode(const Options &options) {
    if (options.mode!=Mode::Manual || !readyForMode()) return false;
    begin(options);
    refresh();
    return true;
}
void Page::stopMode() {
    if (!reserved_) return;
    stopPreview();
    if (worker_ && !stopping_) {
        stopping_=true;
        worker_->stop();
    }
}
void Page::releaseModes() {
    if (!reserved_ || !settled()) return;
    stopPreview();
    refresh();
    reserved_=false;
    if (resume_ && !closing_ && !uncertain()) begin(*resume_);
    resume_.reset();
    refresh();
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

void Page::showMetrics(const Status &snapshot,bool live,bool idle) {
    const bool foreground=feed_ && !closing_ && !stopping_ && isVisible() && !window()->isMinimized();
    const auto link=foreground?feed_->localLink():netdiag::LocalLink{};
    // A profile may reserve the settings without using the network. A
    // separate user-initiated test may still run until a mode takes over.
    const bool preview=foreground && idle;
    const bool changed=link.epoch!=link_.epoch || link.connection!=link_.connection;
    const bool ready=link.epoch && link.gateway && !link.connection.isEmpty();
    measure_->setVisible(idle && bool(feed_));
    measure_->setEnabled(preview && ready);
    const bool lost=ticket_ && changed;
    if (!preview || changed || (ticket_ && !measure_->isChecked())) {
        stopPreview();
        if (lost && preview) probeNotice_=ui::tr("Verbindung geändert. Messung beendet.","Connection changed. Measurement stopped.");
        if (preview && link.epoch) preview_.reset(sample_clock::bootMs(),link.lastScanMs);
    }
    // Entering the preview again needs a new scan baseline, even if a
    // profile used the same route while the tab remained visible.
    if (preview) link_=link;
    netdiag::GatewayBatch batch;
    if (preview && ready && measure_->isChecked()) {
        if (!ticket_) {
            ticket_=feed_->startGateway(link.connection,link.epoch);
            if (ticket_) {
                preview_.reset(sample_clock::bootMs(),link.lastScanMs);
                previewEvents_.clear();
            }
        }
        if (ticket_) batch=feed_->takeGateway(ticket_);
        // Do not queue a request behind Diagnostics or rearm a revoked probe.
        if (!batch.owned) {
            probeNotice_=ticket_?ui::tr("Messung beendet","Measurement stopped"):
                                 ui::tr("Messung belegt oder nicht verfügbar","Probe busy or unavailable");
            ticket_=0;
            const QSignalBlocker block(measure_);
            measure_->setChecked(false);
        }
    }
    // A reply published during the drain must not appear to come from the future.
    const auto now=sample_clock::bootMs();
    const auto utc=QDateTime::currentMSecsSinceEpoch();
    if (preview && link.epoch) {
        if (batch.dropped) previewEvents_.append({Level::Warning,Event::Stale,utc});
        previewEvents_.append(preview_.observe(now,utc,link.lastScanMs,batch.replies));
        while (previewEvents_.size()>log_limits::entries) previewEvents_.removeFirst();
    }
    const auto &m=live?snapshot.metrics:preview_.metrics();
    const auto &window=live?snapshot.window:batch.window;
    const bool valid=live || (preview && link.epoch);
    const bool measured=valid && m.lastReplyMs>=0;
    const bool probing=live?snapshot.probing:batch.running;
    const bool fresh=probing && measured && now>=m.lastReplyMs && now-m.lastReplyMs<=limits::fresh.count();
    const bool scanned=valid && (m.scanKnown || m.scans>0);
    const bool recent=probing && window.sampledMs>=0 && now>=window.sampledMs &&
                      now-window.sampledMs<=limits::fresh.count();
    const bool decided=recent && window.decided>0 && window.decided<=netdiag::limits::windowSeconds &&
                       window.onTime>=0 && window.onTime<=window.decided;
    const QString missing=QStringLiteral("—");
    const auto duration=[&](double value) {
        return value>=0 && std::isfinite(value)?QLocale().toString(value,'f',1)+" ms":missing;
    };
    response_->setText(decided?ui::tr("%1 von %2","%1 of %2").arg(window.onTime).arg(window.decided):missing);
    quality_->setText(decided && window.onTime>0?duration(window.medianMs)+"  /  "+duration(window.stepMs):missing);
    counts_->setText(scanned?QString::number(m.scans):missing);
    spikes_->setText(measured?QString::number(m.spikes):missing);
    nearby_->setText(scanned && measured?QString::number(m.nearby):missing);
    QString reason;
    if (!probeNotice_.isEmpty()) reason=probeNotice_;
    else if (!valid) reason=ui::tr("Keine aktuelle Messung","No current measurement");
    else if (!live && !link.gateway) reason=ui::tr("Kein lokaler Router","No local router");
    else if (!live && link.connection.isEmpty()) reason=ui::tr("Verbindung unbestätigt","Connection unconfirmed");
    else if (live?!approved_.probe:!measure_->isChecked()) reason=ui::tr("Messung aus","Measurement off");
    else if (live && !probing) reason=ui::tr("Messung nicht verfügbar","Measurement unavailable");
    else reason=decided?ui::tr("Keine aktuelle Antwort","No recent reply"):ui::tr("Warte auf Antwort","Waiting for reply");
    strip_->present(link,fresh?m.lastReplyMs:-1,m.latencyMs,reason);
    QStringList hints;
    if (live) hints<<ui::tr("Seit Profilstart","Since profile start");
    else if (ticket_) hints<<ui::tr("Seit Messbeginn · nur in diesem Reiter","Since start · this tab only");
    else if (preview && ready) hints<<ui::tr("Live-Test ohne Profilwechsel","Live test without switching profiles");
    if (valid && !scanned) hints<<(!live && !link.wifi?ui::tr("Kein WLAN","No Wi-Fi"):
        ui::tr("Noch kein Scanende gemeldet","No scan completion reported yet"));
    monitor_->setText(hints.join("  ·  "));
    monitor_->setVisible(!hints.isEmpty());
    const bool showPreview=preview && (ticket_ || !previewEvents_.isEmpty() || snapshot.events.isEmpty());
    showEntries(showPreview?previewEvents_:snapshot.events,showPreview);
}
void Page::refresh() {
    const auto snapshot=worker_?worker_->status():last_;
    const bool running=worker_ && !snapshot.finished;
    // Even an immediate worker exit must not re-arm the toggle during the
    // click that stopped it. Complete the transition on the next UI tick.
    if (snapshot.finished && worker_ && !busy_) {
        worker_.reset();
        stopping_=false;
        if (!isVisible()) timer_->stop();
    }
    const auto draft=worker_?approved_:selection();
    const bool edit=feed_ && !reserved_ && !worker_ && !closing_ && !stopping_;
    const bool automatic=draft.mode==Mode::Automatic;
    const bool standard=draft.mode==Mode::Standard;
    const bool valid=!automatic || apps::validExecutable(draft.executable);
    const auto found=std::find_if(choices_.cbegin(),choices_.cend(),[&](const auto &item){
        return item.id==draft.profile;
    });
    const bool matched=found!=choices_.cend();
    const bool known=!draft.allowSwitch || (automatic && draft.profile.isNull()) || (matched && !listing_);
    button_->setEnabled(feed_ && !reserved_ && !closing_ && !stopping_ &&
                        (running || (!standard && valid && known)));
    button_->setText(stopping_?ui::tr("Wird beendet …","Stopping …"):running?
        ui::tr("Ausschalten","Disable"):ui::tr("Einschalten …","Enable …"));
    button_->setVisible(!reserved_ && (!standard || running));
    standalone_->setVisible(!reserved_);
    switch_->setVisible(!reserved_ && !standard);
    probe_->setVisible(!reserved_ && !standard);
    guard_->setVisible(!reserved_ && !standard);
    overview_->setVisible(reserved_ || standard);
    mode_->setEnabled(edit);
    switch_->setEnabled(edit && !standard);
    profile_->setVisible(!standard && draft.allowSwitch);
    reload_->setVisible(!standard && draft.allowSwitch);
    profile_->setEnabled(edit && !standard && draft.allowSwitch && !listing_);
    reload_->setEnabled(edit && !standard && draft.allowSwitch && !listing_);
    game_->setVisible(automatic);
    gameLabel_->setVisible(automatic);
    game_->setEnabled(edit && automatic);
    probe_->setEnabled(edit && !standard);
    guard_->setEnabled(edit && !standard);
    const auto now=sample_clock::bootMs();
    const bool outdated=running && stale(snapshot,now);
    const bool live=running && !stopping_ && !closing_ && !outdated && snapshot.phase==Phase::Active;
    phase_->setText(!feed_?ui::tr("Nur in der lokalen Hauptsitzung verfügbar","Only available in the local main session"):
        !running && reserved_?ui::tr("Kein aktives Netzwerkprofil","No active network profile"):
        !running && standard?ui::tr("Aktuelles WLAN bleibt verbunden","Keep the current Wi-Fi connection"):
        !running?ui::tr("Entwurf · noch nicht aktiv","Draft · not active"):
        outdated?ui::tr("Keine aktuelle Bestätigung","Awaiting a fresh observation"):phaseName(snapshot,automatic));
    if (reserved_) {
        button_->setText(ui::tr("Über Modi gesteuert","Managed by modes"));
        QStringList actions{ui::tr("Über die Übersicht verwaltet","Managed from the overview")};
        if (running) {
            actions << (draft.allowSwitch ? ui::tr("Profilwechsel erlaubt","Profile switching enabled"):
                                           ui::tr("WLAN beibehalten","Keep Wi-Fi"));
            if (draft.probe) actions << ui::tr("Router-Messung","Router measurement");
            if (draft.guard) actions << ui::tr("Scanregel","Scan policy");
        }
        profileState_->setText(actions.join("   ·   "));
    } else if (standard) {
        profileState_->setText(ui::tr("Wähle für jedes Spiel einen Modus in der Übersicht oder richte hier eine eigene WLAN-Regel ein.",
                                     "Choose a mode for each game in the overview or set a separate Wi-Fi rule here."));
    } else if (!draft.allowSwitch) {
        profileState_->setText(ui::tr("Aktuelles WLAN beibehalten · keine erneute Anmeldung am Zugangspunkt.",
                                     "Keep the current Wi-Fi connection without reconnecting."));
    } else if (!listing_ && listed_) {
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
    const bool idle=!running || (automatic && snapshot.phase==Phase::Waiting && !snapshot.game && !outdated);
    showMetrics(snapshot,live,idle);
    last_=snapshot;
}
void Page::showEntries(const QList<Entry> &entries,bool preview) {
    eventSource_->setText(preview?ui::tr("Vorschau · nur im Arbeitsspeicher","Preview · memory only"):
                                    ui::tr("Profil · lokales Protokoll","Profile · local log"));
    eventSource_->setToolTip(preview?QString{}:Log::path());
    empty_->setVisible(entries.isEmpty());
    table_->setVisible(!entries.isEmpty());
    if (displayed_!=entries) {
        // Reuse the visible tail of the bounded journal. An unseen batch
        // or a new worker may replace the whole history.
        const auto count=entries.size();
        auto retained=std::min(count,displayed_.size());
        while (retained && !std::equal(displayed_.cend()-retained,displayed_.cend(),
                                       entries.cbegin())) --retained;
        table_->setRowCount(int(retained));
        for (auto it=entries.cbegin()+retained;it!=entries.cend();++it) {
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
    displayed_=entries;
}
}
