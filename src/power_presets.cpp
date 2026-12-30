#include "power_presets.hpp"
#include "center_art.hpp"
#include "language.hpp"
#include "mode_edit.hpp"
#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace ktc {
namespace {
using ui::tr;
QLabel *field(QVBoxLayout *body,const QString &caption) {
    auto *row=new QHBoxLayout;
    row->addWidget(center::label(caption,"sub"));
    auto *value=center::label({});
    value->setWordWrap(true);
    value->setAlignment(Qt::AlignRight|Qt::AlignVCenter);
    row->addWidget(value,1);
    body->addLayout(row);
    return value;
}
QString fedoraLabel(const QString &key) {
    if (key=="balanced") return tr("Ausgeglichen","Balanced");
    if (key=="power-saver") return tr("Energiesparen","Power saver");
    if (key=="performance") return tr("Leistung","Performance");
    return QStringLiteral("—");
}
QStringList assigned(const modes::Config &config,const QString &key) {
    QStringList names;
    for (const int index:modes::order)
        if (config.modes[index].power==key) names<<modes::name(index);
    return names;
}
}
PowerPresets::PowerPresets(QWidget *parent):QFrame(parent) {
    setObjectName("box");
    auto *body=new QVBoxLayout(this);
    body->setContentsMargins(17,13,17,13);
    body->setSpacing(9);
    auto *heading=new QHBoxLayout;
    heading->addWidget(center::symbol(center::Icon::Power,QColor("#89bdff")));
    heading->addWidget(center::label(ui::tr("XMG-Energieprofile","XMG power profiles"),"heading"),1);
    body->addLayout(heading);
    auto *row=new QHBoxLayout;
    choice_=new QComboBox;
    choice_->setObjectName("powerPreview");
    choice_->setAccessibleName(ui::tr("Gespeichertes Energieprofil ansehen","Inspect saved power profile"));
    choice_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    choice_->setMinimumContentsLength(12);
    row->addWidget(choice_,1);
    edit_=new QPushButton(ui::tr("Bearbeiten …","Edit …"));
    edit_->setObjectName("editEnergy");
    row->addWidget(edit_);
    body->addLayout(row);
    fedora_=field(body,"Fedora");
    fedora_->setObjectName("previewFedora");
    amd_=field(body,"AMD · TuneD");
    nvidia_=field(body,"NVIDIA");
    nvidia_->setObjectName("previewNvidia");
    usage_=field(body,ui::tr("Zugeordnet","Used by"));
    usage_->setObjectName("previewUsage");
    status_=center::label({},"notice");
    status_->setWordWrap(true);
    body->addWidget(status_);
    auto *buttons=new QHBoxLayout;
    create_=new QPushButton(ui::tr("Neu …","New …"));
    create_->setObjectName("newPower");
    copy_=new QPushButton(ui::tr("Kopieren …","Copy …"));
    copy_->setObjectName("copyPower");
    remove_=new QPushButton(ui::tr("Löschen …","Delete …"));
    remove_->setObjectName("deletePower");
    for (auto *button:{create_,copy_,remove_}) buttons->addWidget(button,1);
    body->addLayout(buttons);
    connect(choice_,&QComboBox::currentIndexChanged,this,[this]{render();});
    connect(create_,&QPushButton::clicked,this,[this]{edit({},false);});
    connect(edit_,&QPushButton::clicked,this,[this]{edit(choice_->currentText(),false);});
    connect(copy_,&QPushButton::clicked,this,[this]{edit(choice_->currentText(),true);});
    connect(remove_,&QPushButton::clicked,this,&PowerPresets::remove);
    render();
}
void PowerPresets::showEvent(QShowEvent *event) {
    QFrame::showEvent(event);
    reload(active_);
}
void PowerPresets::setLocked(bool locked) {
    if (locked_==locked) return;
    locked_=locked;
    if (locked && editor_) editor_->reject();
    if (!locked && isVisible()) reload();
    else render();
}
void PowerPresets::showActive(const QString &mode,const QString &preset) {
    if (active_==preset && activeMode_==mode) return;
    active_=preset;
    activeMode_=mode;
    if (isVisible() && !preset.isEmpty()) choice_->setCurrentText(preset);
    render();
}
void PowerPresets::reload(const QString &select) {
    const auto key=select.isEmpty()?choice_->currentText():select;
    config_=modes::load();
    const QSignalBlocker block(choice_);
    choice_->clear();
    if (config_) {
        choice_->addItems(config_->powers.keys());
        choice_->setCurrentText(key);
    }
    render();
}
void PowerPresets::render() {
    const auto key=choice_->currentText();
    const bool exists=config_ && config_->powers.contains(key);
    const auto p=exists?config_->powers.value(key):modes::Power{};
    const auto users=exists?assigned(*config_,key):QStringList{};
    const bool editable=exists && !locked_ && !config_->automatic && !confirming_;
    const bool room=editable && config_->powers.size()<apps::maxRules;
    const bool builtin=exists && modes::defaults().powers.contains(key);
    const auto missing=QStringLiteral("—");
    fedora_->setText(fedoraLabel(p.fedora));
    nvidia_->setText(exists?modes::gpuLabel(p.nvidia):missing);
    amd_->setText(!exists?missing:p.amdAc.isEmpty()?ui::tr("Folgt Fedora","Follow Fedora"):
        p.amdAc==p.amdBattery?p.amdAc:ui::tr("Netz %1 · Akku %2","AC %1 · battery %2").arg(p.amdAc,p.amdBattery));
    usage_->setText(!exists?missing:users.isEmpty()?ui::tr("Keinem Modus","No modes"):users.join(" · "));
    choice_->setToolTip(key.toHtmlEscaped());
    choice_->setEnabled(exists && !confirming_);
    create_->setEnabled(room);
    copy_->setEnabled(room);
    edit_->setEnabled(editable);
    remove_->setEnabled(editable && users.isEmpty() && !builtin);
    remove_->setToolTip(builtin?ui::tr("Standardprofil bleibt erhalten.","Built-in profiles are retained."):
        !users.isEmpty()?ui::tr("Zuerst in der Übersicht ein anderes Profil zuordnen.","Assign another profile in the overview first."):QString{});
    status_->setText(!exists?ui::tr("Profildatei nicht lesbar.","Cannot read profile file."):
        !active_.isEmpty()?ui::tr("Aktiv · %1 mit %2","Active · %1 using %2").arg(activeMode_,active_):
        locked_ || config_->automatic?ui::tr("Zum Bearbeiten zuerst Modus, Automatik oder Messlauf beenden.",
                                             "Stop the mode, automatic switching or benchmark before editing."):
        !room?ui::tr("Profilgrenze erreicht.","Profile limit reached."):
        ui::tr("Vorschau · Aktivierung über die Modusübersicht","Preview · Activate from the mode overview"));
}
void PowerPresets::edit(const QString &key,bool copy) {
    if (!config_ || (editor_ && editor_->isVisible()) || !edit_->isEnabled() || ((copy || key.isEmpty()) && !create_->isEnabled())) return;
    const auto before=*config_;
    if (modes::load()!=before) {
        reload();
        status_->setText(ui::tr("Profile neu geladen. Auswahl prüfen.","Profiles reloaded. Check your selection."));
        return;
    }
    const QPointer<PowerPresets> owner(this);
    editor_=modes::editPower(this,before,key,copy,[owner](const QString &saved){if (owner) owner->reload(saved);});
}
void PowerPresets::remove() {
    if (!config_ || (editor_ && editor_->isVisible()) || confirming_ || !remove_->isEnabled()) return;
    const auto before=*config_;
    const auto key=choice_->currentText();
    confirming_=true;
    render();
    auto *question=new QMessageBox(QMessageBox::Question,ui::tr("Energieprofil löschen","Delete power profile"),
        ui::tr("Das lokale Energieprofil „%1“ löschen?","Delete the local power profile “%1”?").arg(key),
        QMessageBox::Yes|QMessageBox::Cancel,this);
    question->setTextFormat(Qt::PlainText);
    question->setDefaultButton(QMessageBox::Cancel);
    question->setAttribute(Qt::WA_DeleteOnClose);
    connect(question,&QMessageBox::finished,this,[this,before,key](int result){
        confirming_=false;
        const bool current=config_==before && choice_->currentText()==key && !locked_;
        render();
        if (result!=QMessageBox::Yes) return;
        auto next=before;
        const bool saved=current && remove_->isEnabled() && next.powers.remove(key)==1 && modes::save(before,next);
        reload();
        if (!saved) status_->setText(ui::tr("Profil unverändert. Auswahl und Zuordnungen prüfen.",
                                           "Profile unchanged. Check selection and assignments."));
    });
    question->open();
}
}
