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
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QScopedValueRollback>
#include <algorithm>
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
// A button can be populated before layout or resized as the sidebar collapses.
// Keep its original filenames available to accessibility and for later expansion.
class ModePanel::RuleButton final:public QPushButton {
public:
    void setApps(const QStringList &names,int mode,bool all) {
        join_=all?ui::tr(" und "," and "):ui::tr(" oder "," or ");
        apps_=names;
        const auto title=names.isEmpty()?ui::tr("App auswählen …","Choose app …"):names.join(join_);
        setAccessibleName(ui::tr("Regel für ","Rule for ")+modes::name(mode)+" · "+title);
        setToolTip(names.isEmpty()?ui::tr("Apps und Rückkehr auswählen","Choose apps and return mode"):
            title.toHtmlEscaped());
        fit();
    }
private:
    void resizeEvent(QResizeEvent *event) override {
        QPushButton::resizeEvent(event);
        fit();
    }
    void fit() {
        // Logical pixels for both insets, the frame and the icon/text gap.
        constexpr int paddingPx=38;
        const auto font=fontMetrics();
        const int room=std::max(0,width()-iconSize().width()-paddingPx);
        auto caption=apps_.isEmpty()?ui::tr("App auswählen …","Choose app …"):apps_.join(join_);
        if (font.horizontalAdvance(caption)>room) {
            const auto more=apps_.size()>1?join_+QString("+%1").arg(apps_.size()-1):QString{};
            caption=font.elidedText(apps_.isEmpty()?caption:apps_.first(),Qt::ElideMiddle,
                                    std::max(0,room-font.horizontalAdvance(more)))+more;
        }
        // Filenames can contain literal ampersands, never menu accelerators.
        setText(caption.replace("&","&&"));
    }
    QStringList apps_;
    QString join_;
};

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
        tile.state=center::label({},"notice");
        title->addWidget(tile.state);
        body->addLayout(title);
        body->addSpacing(4);
        tile.energy=field(body,Icon::Power,ui::tr("Energieprofil","Power profile"));
        tile.fans=field(body,Icon::Fan,ui::tr("Kühlprofil","Cooling profile"));
        tile.external=field(body,Icon::Water,ui::tr("OASIS-Kühlprofil","OASIS cooling"));
        tile.wifi=field(body,Icon::Network,ui::tr("Netzwerk-Gaming","Network gaming"));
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
    automatic_=new QPushButton;
    automatic_->setObjectName("modeAutomatic");
    automatic_->setCheckable(true);
    bar->addWidget(automatic_);
    automation->addLayout(bar);
    fallback_=new QComboBox;
    fallback_->setObjectName("modeFallback");
    fallback_->setAccessibleName(ui::tr("Rückkehrmodus für Gamer","Return mode for Gamer"));
    fallback_->setPlaceholderText(ui::tr("Bitte wählen","Select mode"));
    for (int i:{modes::Balanced,modes::Saving}) fallback_->addItem(modes::name(i),i);
    for (int i:modes::order) {
        auto &tile=tiles_[i];
        tile.rule=new QWidget;
        auto *rules=new QGridLayout(tile.rule);
        rules->setContentsMargins(0,0,0,0);
        rules->setHorizontalSpacing(12);
        rules->setVerticalSpacing(6);
        rules->setColumnStretch(0,6);
        rules->setColumnStretch(2,3);
        rules->setColumnStretch(4,4);
        const int row=i==modes::Gamer?1:0;
        if (row) {
            rules->addWidget(text(ui::tr("Wenn diese Apps laufen","When these apps run")),0,0);
            rules->addWidget(text(ui::tr("Dann","Then")),0,2);
            rules->addWidget(text(ui::tr("Sonst","Otherwise")),0,4);
        }
        tile.apps=new RuleButton;
        tile.apps->setObjectName(QString("editRule%1").arg(i));
        tile.apps->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
        tile.apps->setStyleSheet("text-align:left;padding-left:12px");
        tile.apps->setIcon(center::icon(Icon::Programs,colors[i]));
        rules->addWidget(tile.apps,row,0);
        rules->addWidget(center::symbol(Icon::Arrow,QColor("#8999ad"),16),row,1);
        auto *mode=new QHBoxLayout;
        mode->addWidget(center::symbol(icons[i],colors[i],18));
        mode->setSpacing(5);
        auto *label=center::label(modes::name(i));
        label->setStyleSheet("font-weight:600;color:"+colors[i].name());
        mode->addWidget(label,1);
        rules->addLayout(mode,row,2);
        rules->addWidget(center::symbol(Icon::Arrow,QColor("#8999ad"),16),row,3);
        if (i==modes::Gamer) rules->addWidget(fallback_,row,4);
        else {
            tile.after=center::label({});
            tile.after->setObjectName(QString("ruleAfter%1").arg(i));
            rules->addWidget(tile.after,row,4);
        }
        automation->addWidget(tile.rule);
        connect(tile.apps,&QPushButton::clicked,this,[this,i]{
            if (reserved_ || closing_ || confirming_ || !valid_ || config_.automatic) return;
            modes::editRule(this,config_,i,[this]{reload();});
        });
    }
    auto *actions=new QHBoxLayout;
    extra_=new QPushButton;
    extra_->setObjectName("moreRules");
    extra_->setCheckable(true);
    connect(extra_,&QPushButton::toggled,this,[this]{render();});
    actions->addWidget(priority_=text({}),1);
    actions->addWidget(extra_);
    automation->addLayout(actions);
    automation->addWidget(trigger_=text({},"plain"));
    trigger_->setObjectName("modeTrigger");
    trigger_->setTextFormat(Qt::PlainText);
    automation->addWidget(status_=text({},"notice"));
    page->addStretch(5);
    connect(fallback_,&QComboBox::activated,this,[this](int index){
        clearPreview();
        auto next=config_;
        if (index<0 || index>=fallback_->count()) {render();return;}
        next.fallback=fallback_->itemData(index).toInt();
        next.modes[modes::Gamer].after=modes::useDefault;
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
    if (!local_ || !valid_ || !config_.automatic) return;
    if (reserve()) scan();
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
    else if (!failed_ && !config_.automatic)
        status_->setText(ui::tr("Automatik aus · Klicke auf eine App-Zeile, um die Regel zu ändern.",
                                "Automatic switching off · Select an app row to edit its rule."));
    render();
}
QString ModePanel::activeName() const {
    return state_==State::Running ? modes::name(desired_) : QString{};
}
void ModePanel::render() {
    if (oasis_ && local_) {
        const bool usesOasis=std::any_of(config_.modes.begin(),config_.modes.end(),
                                       [](const modes::Mode &mode){return mode.oasis.has_value();});
        oasis_->setModePriority(valid_ && config_.automatic && usesOasis);
    }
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
        t.rule->setVisible(i==modes::Gamer || !m.programs.isEmpty() || (canEdit && extra_->isChecked()));
        t.apps->setApps(m.programs,i,m.requireAll);
        t.apps->setEnabled(canEdit);
        if (t.after) t.after->setText(m.programs.isEmpty()?QStringLiteral("—"):modes::name(modes::returnMode(config_,i)));
        t.state->setText(current?(state_==State::Running?ui::tr("Aktiv","Active"):ui::tr("Wechsel …","Switching …")):QString{});
        t.use->setChecked(current);
        t.use->setText(current?(config_.automatic?(state_==State::Running?ui::tr("Automatisch aktiv","Automatic"):ui::tr("Wechsel läuft …","Switching …")):
                        ui::tr("Modus beenden","Stop mode")):ui::tr("Aktivieren","Activate"));
        t.edit->setEnabled(canEdit);
        t.use->setEnabled(live && !config_.automatic && (!reserved_ || desired_!=none));
    }
    legacy_->setEnabled(canEdit);
    trigger_->setVisible(!closing_ && !trigger_->text().isEmpty() && (automatic() || !reserved_));
    preview_->setEnabled(live && canEdit && !previewing_);
    const auto target=modes::returnMode(config_,modes::Gamer);
    fallback_->setCurrentIndex(fallback_->findData(target));
    const bool other=!config_.modes[modes::Balanced].programs.isEmpty() || !config_.modes[modes::Saving].programs.isEmpty();
    const bool empty=config_.modes[modes::Balanced].programs.isEmpty() || config_.modes[modes::Saving].programs.isEmpty();
    extra_->setVisible(empty && canEdit);
    extra_->setText(extra_->isChecked()?ui::tr("Leere Regeln ausblenden","Hide empty rules"):
                                        ui::tr("+ Regel hinzufügen","+ Add rule"));
    QString hint=other?ui::tr("Die erste passende Regel gilt. Rückkehr nach zwei Prüfungen ohne Treffer.",
                               "The first match wins. Return after two checks without a match."):
        ui::tr("Rückkehr nach zwei Prüfungen ohne Treffer.","Return after two checks without a match.");
    if (config_.fallback!=target)
        hint+=ui::tr(" Beim Start ohne App gilt bisher "," Current default at startup is ")+modes::name(config_.fallback)+".";
    if (config_.fallback==modes::Gamer)
        hint=ui::tr("Gamer war der Standard. Wähle unter „Sonst“ Ausgeglichen oder Energiesparen.",
                    "Gamer was the default. Pick Balanced or Power saver under Otherwise.");
    priority_->setText(hint);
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
    for (int i:modes::order) {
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
        if (index==none && !m.programs.isEmpty()) {
            lines<<m.programs.join(m.requireAll?ui::tr(" und "," and "):ui::tr(" oder "," or "))+ui::tr("   →   Danach ","   →   Afterwards ")+modes::name(modes::returnMode(config_,i));
        }
        switched|=m.switchWifi;
        control|=!m.fan.isEmpty();
        guard|=m.network && m.guard;
    }
    if (index==none) lines<<ui::tr("Standard beim Start ohne Treffer · ","Default on startup without a match · ")+modes::name(config_.fallback)
        <<ui::tr("Die erste passende Regel hat Vorrang. Die Rückkehr gilt erst, wenn keine App mehr passt.",
                 "The first matching rule wins. Return only applies once no apps match.")
        <<ui::tr("Die Freigabe gilt auch nach dem nächsten Programmstart.","This approval persists across application restarts.");
    if (control) lines<<ui::tr("Die Lüftersteuerung kann automatisch starten.","Fan control can start automatically.");
    if (external && index==none)
        lines<<ui::tr("Die Modusautomatik hat Vorrang vor dem separaten OASIS-Kurvenstart.",
                      "Automatic modes take priority over separate OASIS curve startup.");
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
        if (config_.fallback==modes::Gamer) {
            status_->setText(ui::tr("Welcher Modus soll ohne laufende App gelten? Bitte unter „Sonst“ auswählen.",
                                    "Which mode should apply when no app runs? Choose under Otherwise."));
            fallback_->setFocus();
            return;
        }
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
    rules_={};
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
    auto title=match.hits.isEmpty()?
        (match.returningFrom==modes::useDefault?ui::tr("Keine passende App · Standard","No matching app · default"):
          ui::tr("Nach ","After ")+modes::name(match.returningFrom)):match.hits.join(", ");
    title+="   →   "+modes::name(match.selected);
    if (!match.hits.isEmpty())
        title+=ui::tr("   ·   Danach ","   ·   Afterwards ")+modes::name(modes::returnMode(config_,match.selected));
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
        const auto match=rules_.observe(config_,result.found);
        if (match.waiting) {
            trigger_->setText(ui::tr("Keine passende App mehr. Nächste Prüfung vor Wechsel zu ",
                                     "No matching app left. One more check before switching to ")+modes::name(match.selected));
            trigger_->show();
            return;
        }
        showMatch(match,false);
        const auto chosen=match.selected;
        if (chosen==desired_) return;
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
