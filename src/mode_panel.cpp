#include "mode_panel.hpp"
#include "mode_edit.hpp"
#include "energyeditor.hpp"
#include "energypage.hpp"
#include "curvepage.hpp"
#include "gaming_page.hpp"
#include "center_art.hpp"
#include "control.hpp"
#include "language.hpp"
#include "sampleclock.hpp"
#include "tunedconfig.hpp"
#include <QComboBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QScopedValueRollback>
#include <utility>
#include <QVBoxLayout>
#include <QtConcurrentRun>

namespace ktc {
namespace {
using center::Icon;
using ui::tr;
// Check worker completion without blocking the GUI. No polling while idle.
constexpr auto tickPeriod=std::chrono::milliseconds(250);
// Allow one chained handback and startup before giving up a pending request.
constexpr auto transitionLimit=std::chrono::milliseconds(20000);
// Sentinel outside the persisted mode indices. No unit.
constexpr int none=-1;
QVBoxLayout *card(QBoxLayout *parent) {
    auto *frame=new QFrame;
    frame->setObjectName("box");
    auto *layout=new QVBoxLayout(frame);
    layout->setContentsMargins(19,18,19,18);
    layout->setSpacing(10);
    parent->addWidget(frame,1);
    return layout;
}
QLabel *field(QVBoxLayout *body,Icon icon,const QString &label) {
    auto *row=new QHBoxLayout;
    row->addWidget(center::symbol(icon,QColor("#91a4bc"),17));
    row->addWidget(text(label),1);
    body->addLayout(row);
    auto *value=text({},"plain");
    value->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    body->addWidget(value);
    return value;
}
powermizer::Applied preparePower(const modes::Power &power,const std::shared_ptr<std::atomic<powermizer::Phase>> &phase) {
    if (!power.amdAc.isEmpty()) {
        const auto mapping=tuned::inspect();
        if (mapping.ac.value(power.fedora)!=power.amdAc || mapping.battery.value(power.fedora)!=power.amdBattery)
            return {-1,-1,tr("AMD-Zuordnung geändert. Bitte Energieprofil prüfen.","AMD mapping changed. Review the power profile.")};
    }
    if (!powermizer::supported(power.nvidia)) return {};
    return powermizer::apply(power.nvidia,phase);
}
}
ModePanel::ModePanel(EnergyPage *energy,CurvePage *cooling,gaming::Page *network,bool local,OasisPanel *oasis)
    :energy_(energy),cooling_(cooling),network_(network),oasis_(oasis),local_(local) {
    auto *page=new QVBoxLayout(this);
    page->setContentsMargins(0,14,0,0);
    page->setSpacing(15);
    auto *header=new QHBoxLayout;
    header->addWidget(text(ui::tr("Modus wählen","Select mode"),"heading"));
    header->addStretch();
    legacy_=new QPushButton(ui::tr("Bisherige Profile …","Legacy profiles …"));
    legacy_->setVisible(energy->rules()->legacyRules());
    connect(legacy_,&QPushButton::clicked,energy,&EnergyPage::showProfiles);
    header->addWidget(legacy_);
    page->addLayout(header);
    auto *cards=new QHBoxLayout;
    cards->setSpacing(13);
    page->addLayout(cards);
    const std::array<Icon,modes::Count> icons{Icon::Laptop,Icon::Power,Icon::Game};
    const std::array<QColor,modes::Count> colors{QColor("#89bdff"),QColor("#ffb573"),QColor("#6ce9b8")};
    for (const int i:modes::order) {
        auto &tile=tiles_[i];
        auto *body=card(cards);
        auto *title=new QHBoxLayout;
        title->addWidget(center::symbol(icons[i],colors[i],28));
        auto *heading=text(modes::name(i),"heading");
        heading->setStyleSheet("color:"+colors[i].name());
        title->addWidget(heading,1);
        body->addLayout(title);
        body->addSpacing(4);
        tile.energy=field(body,Icon::Power,ui::tr("Energieprofil","Power profile"));
        tile.fans=field(body,Icon::Fan,ui::tr("Kühlprofil","Cooling profile"));
        tile.external=field(body,Icon::Water,ui::tr("OASIS-Kühlprofil","OASIS cooling"));
        tile.wifi=field(body,Icon::Network,ui::tr("Netzwerk-Gaming","Network gaming"));
        tile.apps=field(body,Icon::Programs,ui::tr("Anwendungen","Applications"));
        body->addStretch();
        tile.edit=new QPushButton(ui::tr("Einrichten …","Configure …"));
        tile.edit->setObjectName(QString("editMode%1").arg(i));
        tile.use=new QPushButton;
        tile.use->setCheckable(true);
        tile.use->setObjectName(QString("selectMode%1").arg(i));
        body->addWidget(tile.edit);
        body->addWidget(tile.use);
        connect(tile.edit,&QPushButton::clicked,this,[this,i]{
            if (!reserved_ && !closing_ && valid_ && !config_.automatic)
                modes::editMode(this,config_,i,[this]{reload();},oasis_);
        });
        connect(tile.use,&QPushButton::clicked,this,[this,i]{select(i);});
    }
    auto *automation=card(page);
    auto *bar=new QHBoxLayout;
    bar->addWidget(center::symbol(Icon::App,QColor("#6ce9b8")));
    auto *title=text(ui::tr("Automatisch wechseln","Automatic switching"),"heading");
    title->setWordWrap(false);
    bar->addWidget(title);
    bar->addStretch();
    preview_=new QPushButton(center::icon(Icon::Search,QColor("#89bdff")),
        ui::tr("Regeln testen","Test rules"));
    preview_->setObjectName("modePreview");
    preview_->setToolTip(ui::tr("Zeigt einmalig, welcher Modus zu den laufenden Apps passt. Deine Einstellungen bleiben unverändert.",
                                "Check which mode matches running apps once. Your settings stay unchanged."));
    bar->addWidget(preview_);
    automation->addLayout(bar);
    auto *actions=new QHBoxLayout;
    actions->addWidget(text(ui::tr("Ohne Treffer","No match")));
    fallback_=new QComboBox;
    fallback_->setObjectName("modeFallback");
    for (int i:modes::order) fallback_->addItem(modes::name(i),i);
    actions->addWidget(fallback_);
    actions->addStretch();
    automatic_=new QPushButton;
    automatic_->setObjectName("modeAutomatic");
    automatic_->setCheckable(true);
    actions->addWidget(automatic_);
    automation->addLayout(actions);
    automation->addWidget(text(ui::tr(
        "Alle 3 Sekunden werden die ausgewählten Apps geprüft. Nach zwei Prüfungen ohne Treffer gilt der Standard. "
        "Vorrang haben Gamer, dann Ausgeglichen, dann Energiesparen.",
        "Selected apps are checked every 3 seconds. Two misses restore the default. "
        "Priority is Gamer, then Balanced, then Power saver.")));
    automation->addWidget(trigger_=text({},"plain"));
    trigger_->setObjectName("modeTrigger");
    trigger_->setTextFormat(Qt::PlainText);
    automation->addWidget(status_=text({},"notice"));
    page->addStretch(5);
    connect(fallback_,&QComboBox::activated,this,[this](int index){
        clearPreview();
        auto next=config_;
        next.fallback=fallback_->itemData(index).toInt();
        if (!reserved_ && !closing_ && !config_.automatic && modes::save(config_,next)) config_=next;
        else status_->setText(ui::tr("Auswahl nicht gespeichert.","Selection not saved."));
        render();
    });
    connect(preview_,&QPushButton::clicked,this,&ModePanel::previewRules);
    connect(automatic_,&QPushButton::clicked,this,&ModePanel::toggleAutomatic);
    connect(cooling_,&CurvePage::manualHandback,this,[this]{
        if (reserved_ && !closing_ && desired_!=none && !config_.modes[desired_].fan.isEmpty())
            fail(ui::tr("Manuelle Rückgabe an das Mainboard.","Manual return to firmware."));
    });
    tick_.setInterval(tickPeriod);
    connect(&tick_,&QTimer::timeout,this,&ModePanel::advance);
    reload();
}
void ModePanel::start() {
    if (local_ && valid_ && config_.automatic && reserve()) scan();
}
void ModePanel::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    if (!reserved_ && !closing_) reload();
}
void ModePanel::reload() {
    clearPreview();
    const auto loaded=modes::load();
    valid_=bool(loaded);
    config_=loaded.value_or(modes::defaults());
    if (!valid_) status_->setText(ui::tr("Die Profildatei ist nicht lesbar.","The profile file is unreadable."));
    else if (!local_) status_->setText(ui::tr("Nur die lokale Hauptsitzung kann Profile aktivieren.","Profiles can only be activated by the local main session."));
    else if (!failed_ && !config_.automatic) status_->setText(ui::tr("Manuelle Auswahl · Änderungen werden erst beim Aktivieren angewendet.",
                                                                    "Manual selection · Changes apply only on activation."));
    render();
}
QString ModePanel::activeName() const {
    return state_==State::Running ? modes::name(desired_) : QString{};
}
void ModePanel::render() {
    const bool canEdit=valid_ && !reserved_ && !config_.automatic && !closing_;
    const bool live=local_ && valid_ && !closing_;
    for (int i=0;i<modes::Count;++i) {
        const auto &m=config_.modes[i];
        auto &t=tiles_[i];
        const bool current=reserved_ && desired_==i;
        t.energy->setText(m.power);
        t.fans->setText(m.fan.isEmpty()?ui::tr("Unverändert","Unchanged"):m.fan);
        t.external->setText(modes::externalLabel(m.oasis?m.oasis->preset:QString{}));
        t.wifi->setText(modes::networkLabel(m));
        t.apps->setText(m.programs.isEmpty()?ui::tr("Keine","None"):m.programs.size()==1?m.programs.first():
                       m.programs.first()+"   +"+QString::number(m.programs.size()-1));
        t.apps->setToolTip(m.programs.join("\n").toHtmlEscaped());
        t.use->setChecked(current);
        t.use->setText(current?(config_.automatic?(state_==State::Running?ui::tr("Automatisch aktiv","Automatic"):ui::tr("Wechsel läuft …","Switching …")):
                        ui::tr("Modus beenden","Stop mode")):ui::tr("Aktivieren","Activate"));
        t.edit->setEnabled(canEdit);
        t.use->setEnabled(live && !config_.automatic && (!reserved_ || desired_!=none));
    }
    legacy_->setEnabled(canEdit);
    trigger_->setVisible(!closing_ && !trigger_->text().isEmpty() && (automatic() || !reserved_));
    preview_->setEnabled(live && canEdit && !previewing_);
    fallback_->setCurrentIndex(fallback_->findData(config_.fallback));
    fallback_->setEnabled(canEdit);
    automatic_->setChecked(config_.automatic);
    automatic_->setText(config_.automatic?ui::tr("Automatik ausschalten","Disable automation"):ui::tr("Automatik einschalten","Enable automation"));
    automatic_->setEnabled(live && (config_.automatic || !reserved_));
}
bool ModePanel::confirm(int index) {
    if (confirming_) return false;
    QScopedValueRollback guardDialog(confirming_,true);
    const auto frozen=config_;
    const auto previous=desired_;
    QStringList lines;
    bool switched=false,control=false,guard=false,external=false;
    for (int i=0;i<modes::Count;++i) {
        if (index!=none && i!=index) continue;
        const auto &m=config_.modes[i];
        const auto power=config_.powers.value(m.power);
        lines<<modes::name(i)+"  ·  "+m.power+" ("+power.fedora+")  ·  NVIDIA "+modes::gpuLabel(power.nvidia);
        if (!m.fan.isEmpty()) lines<<ui::tr("Programm übernimmt die Lüfter mit ","Application controls fans with ")+m.fan;
        if (m.oasis) {
            external=true;
            const auto &o=*m.oasis;
            if (!oasis_ || oasis_->modeTarget()!=o.target) {
                status_->setText(ui::tr("OASIS-Zuordnung für %1 prüfen.","Check OASIS binding for %1.").arg(modes::name(i)));
                return false;
            }
            QStringList points;
            for (size_t j=0;j<o.curve.fan.size();++j)
                points<<QString("%1° %2/%3").arg(oasis_curve::limits::temperatures[j]).arg(o.curve.fan[j]).arg(o.curve.pump[j]);
            lines<<"OASIS · "+modes::externalLabel(o.preset)+" · "+o.target
                 <<ui::tr("Lüfter/Pumpe in % · ","Fan/pump in % · ")+points.join("   ");
        }
        if (m.network) {
            lines<<ui::tr("Netzwerk-Gaming · ","Network gaming · ")+modes::networkLabel(m)+
                (m.probe?ui::tr(" · Router-Ping"," · router ping"):"");
            if (m.switchWifi) lines<<m.wifi.toString(QUuid::WithoutBraces);
        }
        if (index==none && !m.programs.isEmpty()) lines<<m.programs.join(", ");
        switched|=m.switchWifi;
        control|=!m.fan.isEmpty();
        guard|=m.network && m.guard;
    }
    if (index==none) lines<<ui::tr("Ohne Treffer · ","No match · ")+modes::name(config_.fallback)
        <<ui::tr("Die Freigabe gilt auch nach dem nächsten Programmstart.","This approval persists across application restarts.");
    if (control) lines<<ui::tr("Die Lüftersteuerung kann automatisch starten.","Fan control can start automatically.");
    if (external)
        lines<<ui::tr("OASIS nur gefüllt, entlüftet und dicht betreiben. Kurven werden bei normalem Durchfluss auch im Tray gesendet. "
                      "Beim Stoppen bleiben die letzten Vorgaben am Gerät.",
                      "Use only a filled, bled, leak-free OASIS. Curves run with normal flow, including in the tray. "
                      "Stopping leaves the last targets on the unit.");
    if (switched) lines<<ui::tr("Ein WLAN-Profilwechsel kann die Verbindung unterbrechen.","Switching Wi-Fi profiles may interrupt the connection.");
    if (guard) lines<<ui::tr("Die Scanregel betrifft das lokale Konto auf allen WLAN-Adaptern.","The scan policy covers every wireless adapter for this account.");
    QMessageBox box(QMessageBox::Question,index==none?ui::tr("Automatik freigeben?","Allow automatic switching?"):
                    ui::tr("Modus aktivieren?","Activate mode?"),lines.join("\n"),QMessageBox::Yes|QMessageBox::Cancel,this);
    box.setTextFormat(Qt::PlainText);
    box.setDefaultButton(QMessageBox::Cancel);
    if (box.exec()!=QMessageBox::Yes || closing_) return false;
    if (previous!=desired_ || config_!=frozen || modes::load()!=frozen) {
        status_->setText(ui::tr("Auswahl inzwischen geändert. Bitte erneut prüfen.","Selection changed. Review it again."));
        return false;
    }
    return true;
}
void ModePanel::toggleAutomatic() {
    render();
    if (closing_ || confirming_ || !local_ || !valid_) return;
    auto next=config_;
    next.automatic=!config_.automatic;
    if (next.automatic) {
        if (reserved_) return;
        if (modes::wanted(config_).isEmpty()) {
            status_->setText(ui::tr("Bitte zuerst Anwendungen auswählen.","Select applications first."));
            return;
        }
        if (!confirm(none) || !reserve()) return;
    }
    ++generation_;
    if (!modes::save(config_,next)) {
        fail(ui::tr("Freigabe nicht gespeichert. Profildatei prüfen.","Approval not saved. Check the profile file."));
        return;
    }
    config_=next;
    failed_=false;
    if (config_.automatic) scan();
    else if (reserved_) change(none);
    else reload();
    render();
}
bool ModePanel::reserve() {
    if (reserved_) return true;
    restoreError_.clear();
    if (!energy_->reserveModes(true)) {
        status_->setText(ui::tr("Energieprofil ist belegt. Laufendes Profil zuerst beenden.","Power profile busy. Stop the active profile first."));
        return false;
    }
    if (!network_->reserveModes()) {
        energy_->reserveModes(false);
        status_->setText(ui::tr("Netzwerk-Gaming ist belegt. Bitte zuerst beenden.","Network gaming busy. Stop it first."));
        return false;
    }
    failed_=false;
    reserved_=true;
    clearPreview();
    previous_=none;
    misses_=0;
    lastScan_=-1;
    nextScan_=0;
    status_->setText(ui::tr("Warte auf aktuelle Daten …","Waiting for current readings …"));
    tick_.start();
    render();
    return true;
}
void ModePanel::select(int index) {
    render();
    if (closing_ || confirming_ || config_.automatic || !local_ || !valid_) return;
    if (reserved_ && desired_==index) {change(none);return;}
    if (confirm(index) && reserve()) change(index);
}
void ModePanel::clearPreview() {
    ++generation_;
    trigger_->clear();
    trigger_->hide();
}
void ModePanel::showMatch(const modes::Match &match,bool preview) {
    auto title=match.hits.isEmpty()?ui::tr("Keine passende App · Standard","No matching app · default"):
                                   match.hits.join(", ");
    title+="   →   "+modes::name(match.selected);
    if (!match.otherModes.isEmpty())
        title+=ui::tr("   ·   Vorrang vor ","   ·   Priority over ")+match.otherModes.join(", ");
    if (preview) title=ui::tr("Vorschau · ","Preview · ")+title+
        ui::tr("   ·   Kein Wechsel","   ·   No changes applied");
    trigger_->setText(title);
    trigger_->show();
}
void ModePanel::previewRules() {
    // Read-only, single-shot scan. The result can never enter change() or
    // grant consent, even when a real activation overtakes the worker.
    if (!local_ || !valid_ || closing_ || reserved_ || confirming_ || config_.automatic || previewing_) return;
    previewing_=true;
    trigger_->setText(ui::tr("Prüfe laufende Anwendungen …","Checking running apps …"));
    render();
    auto *job=new QFutureWatcher<apps::Scan>(this);
    connect(job,&QFutureWatcherBase::finished,this,[this,job,generation=generation_]{
        const auto result=job->result();
        job->deleteLater();
        previewing_=false;
        if (closing_) return;
        if (generation==generation_ && !reserved_ && !config_.automatic) {
            if (modes::load()!=config_)
                trigger_->setText(ui::tr("Profile geändert. Übersicht erneut öffnen.","Profiles changed. Reopen the overview."));
            else if (!result.current(sample_clock::bootMs()))
                trigger_->setText(ui::tr("Keine aktuelle Prozessliste. Erneut testen.","No current process list. Try again."));
            else showMatch(modes::resolve(config_,result.found),true);
        }
        render();
    });
    job->setFuture(QtConcurrent::run(apps::scan,modes::wanted(config_)));
}
void ModePanel::scan() {
    if (scanning_ || !automatic() || closing_) return;
    scanning_=true;
    nextScan_=sample_clock::bootMs()+apps::scanPeriod.count();
    auto *job=new QFutureWatcher<apps::Scan>(this);
    connect(job,&QFutureWatcherBase::finished,this,[this,job,generation=generation_]{
        const auto result=job->result();
        job->deleteLater();
        scanning_=false;
        if (generation!=generation_ || closing_ || !automatic()) return;
        if (!result.current(sample_clock::bootMs())) {
            fail(ui::tr("Prozessliste veraltet. Automatik pausiert.","Process list stale. Automatic switching paused."));
            return;
        }
        lastScan_=result.startedMs;
        const auto match=modes::resolve(config_,result.found);
        const auto chosen=match.selected;
        showMatch(match,false);
        if (chosen==desired_) {misses_=0;return;}
        if (previous_!=chosen) {previous_=chosen;misses_=0;}
        if (desired_!=none && match.hits.isEmpty() && ++misses_<apps::missesToRelease) {
            trigger_->setText(ui::tr("Kein Treffer · warte auf zweite Prüfung","No match · waiting for a second check"));
            return;
        }
        misses_=0;
        change(chosen);
    });
    job->setFuture(QtConcurrent::run(apps::scan,modes::wanted(config_)));
}
void ModePanel::cancelGpu() {
    if (phase_) {
        auto checking=powermizer::Phase::Checking;
        phase_->compare_exchange_strong(checking,powermizer::Phase::Closing);
    }
}
void ModePanel::change(int index) {
    desired_=index;
    energy_->showActivePower({},{});
    cancelGpu();
    if (oasis_) oasis_->stopMode();
    network_->stopMode();
    energy_->rules()->stopMode();
    state_=State::Releasing;
    deadline_=sample_clock::bootMs()+transitionLimit.count();
    if (!failed_) status_->setText(index==none?ui::tr("Profile werden freigegeben …","Releasing profiles …"):
        ui::tr("Wechsel zu ","Switching to ")+modes::name(index)+" …");
    render();
}
void ModePanel::fail(const QString &reason) {
    failed_=true;
    if (reserved_) change(none);
    status_->setText(reason+(config_.automatic?ui::tr(" Automatik pausiert."," Automatic switching paused."):QString{}));
}
void ModePanel::prepare() {
    const auto &m=config_.modes[desired_];
    phase_=std::make_shared<std::atomic<powermizer::Phase>>(powermizer::Phase::Checking);
    preparing_=QtConcurrent::run(preparePower,config_.powers.value(m.power),phase_);
    state_=State::Preparing;
}
bool ModePanel::drainGpu(bool wait) {
    if (phase_) {
        if (!wait && !preparing_.isFinished()) return false;
        gpu_=preparing_.result();
        const bool committed=phase_->load()==powermizer::Phase::Committed;
        phase_.reset();
        if (!gpu_.error.isEmpty() && committed) restoreError_=gpu_.error;
    }
    if (gpu_.changed()) {
        const auto previous=std::exchange(gpu_,{});
        restoring_=QtConcurrent::run([previous]{return powermizer::restore(previous);});
    }
    if (restoring_) {
        if (!wait && !restoring_->isFinished()) return false;
        restoreError_=restoring_->result();
        restoring_.reset();
    }
    return true;
}
void ModePanel::advance() {
    if (closing_ || !reserved_) return;
    const auto now=sample_clock::bootMs();
    if (automatic()) {
        if (lastScan_>=0 && (now<lastScan_ || now-lastScan_>=apps::scanPeriod.count()*apps::missesToRelease)) {
            fail(ui::tr("Keine aktuelle Prozessliste.","No current process list."));
            return;
        }
        if (now>=nextScan_) scan();
    }
    if (state_==State::Idle) return;
    if (desired_!=none && state_!=State::Running && now>=deadline_) {
        fail(ui::tr("Wechsel nicht bestätigt. Bitte Energie und Kühlung prüfen.","Switch unconfirmed. Check power and cooling."));
        return;
    }
    auto *rules=energy_->rules();
    if (state_==State::Releasing) {
        if (energy_->ruleActive() || !network_->settled()) return;
        if (desired_!=none && config_.modes[desired_].oasis && oasis_ &&
            oasis_->consoleStatus()["phase"]=="stopping") return;
        if (cooling_->transitioning() && (desired_!=none || gpu_.changed() || phase_)) return;
        if (!drainGpu(false)) return;
        if (desired_==none) {
            network_->releaseModes();
            energy_->reserveModes(false);
            reserved_=false;
            state_=State::Idle;
            tick_.stop();
            if (!restoreError_.isEmpty()) {failed_=true;status_->setText(restoreError_);}
            reload();
            return;
        }
        if (network_->uncertain() || !restoreError_.isEmpty()) {
            fail(!restoreError_.isEmpty()?restoreError_:ui::tr("WLAN-Rückgabe nicht bestätigt.","Wi-Fi release unconfirmed."));
            return;
        }
        if (!rules->readyForMode() || !network_->readyForMode()) return;
        if (automatic() && (lastScan_<0 || now-lastScan_>=apps::scanPeriod.count())) return;
        prepare();
        return;
    }
    const auto &m=config_.modes[desired_];
    if (state_==State::Preparing) {
        if (!preparing_.isFinished()) return;
        gpu_=preparing_.result();
        phase_.reset();
        if (!gpu_.error.isEmpty()) {fail(gpu_.error);return;}
        if (automatic() && (lastScan_<0 || now-lastScan_>=apps::scanPeriod.count())) {
            change(desired_);
            return;
        }
        const auto curve=m.fan.isEmpty()?std::nullopt:std::optional(config_.curves.value(m.fan));
        const auto profile=config_.powers.value(m.power).fedora;
        if (!rules->startMode(modes::name(desired_),profile,curve)) {
            fail(rules->feedback().isEmpty()?ui::tr("Energieprofil nicht verfügbar.","Power profile unavailable."):rules->feedback());
            return;
        }
        state_=State::Starting;
    }
    if (!energy_->ruleActive()) {
        fail(rules->feedback());
        return;
    }
    if (state_==State::Starting) {
        if (energy_->activeName().isEmpty() || (!m.fan.isEmpty() && !cooling_->applicationConfirmed())) return;
        if (m.network && !network_->runMode({{},m.probe,m.guard,gaming::Mode::Manual,m.wifi,m.switchWifi})) {
            fail(ui::tr("Netzwerk-Gaming nicht verfügbar.","Network gaming unavailable."));
            return;
        }
        if (m.oasis && oasis_) (void)oasis_->startMode(m.oasis->target,m.oasis->curve);
        state_=State::Running;
        energy_->showActivePower(modes::name(desired_),m.power);
        render();
    }
    if (state_==State::Running) {
        const auto network=m.network && network_->consoleStatus()["profile_confirmed"]!=true ?
            ui::tr(" · WLAN noch unbestätigt"," · Wi-Fi unconfirmed"):QString{};
        QString external;
        if (m.oasis) {
            external=(!oasis_ || !oasis_->modeOwned())?ui::tr(" · OASIS-Kurve inaktiv. Verbindung und Durchfluss prüfen.",
                " · OASIS curve inactive. Check connection and flow."):
                oasis_->consoleStatus()["phase"]=="running"?ui::tr(" · OASIS aktiv"," · OASIS active"):
                ui::tr(" · Prüfe OASIS"," · Checking OASIS");
        }
        status_->setText(modes::name(desired_)+ui::tr(" aktiv"," active")+network+external);
    }
}
void ModePanel::shutdown() {
    closing_=true;
    tick_.stop();
    ++generation_;
    cancelGpu();
    if (reserved_) {
        if (oasis_) oasis_->stopMode();
        network_->stopMode();
        energy_->rules()->stopMode();
    }
}
bool ModePanel::finish(bool wait) {
    return closing_ && drainGpu(wait);
}
}
