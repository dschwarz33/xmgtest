#include "mode_edit.hpp"
#include "mode_rules.hpp"
#include "oasis_panel.hpp"
#include "oasis_profiles.hpp"
#include "center_art.hpp"
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QSignalBlocker>
#include <QScreen>
#include <QTabWidget>
#include "gaming_worker.hpp"
#include "language.hpp"
#include "tunedconfig.hpp"
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>
#include <QtConcurrentRun>

namespace ktc::modes {
using ui::tr;
namespace {
struct Form {
    QDialog *dialog;
    QVBoxLayout *column;
    QFormLayout *rows;
    QVBoxLayout *applications=nullptr;
    QTabWidget *tabs=nullptr;
    QLabel *notice;
    QPushButton *save;
    Form(QWidget *parent,const QString &title,bool withApps=false):dialog(new QDialog(parent)),column(new QVBoxLayout(dialog)),
            rows(new QFormLayout),notice(new QLabel) {
        dialog->setWindowTitle(title);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        // Qt normally caps a new dialog at two thirds of the screen width.
        // Reserve room for translated labels as well as both sets of controls.
        constexpr int pairedWidth=940,compactWidth=560,frameAllowance=40; // Logical pixels.
        const bool compact=withApps && parent->screen()->availableGeometry().width()<pairedWidth+frameAllowance;
        column->setSizeConstraint(QLayout::SetMinimumSize);
        column->setContentsMargins(23,20,23,20);
        column->setSpacing(13);
        rows->setSpacing(11);
        rows->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        auto *heading=new QLabel(title);
        heading->setObjectName("heading");
        column->addWidget(heading);
        if (withApps) applications=new QVBoxLayout;
        if (compact) {
            tabs=new QTabWidget;
            tabs->setObjectName("modeSections");
            auto *profiles=new QWidget;
            profiles->setLayout(rows);
            auto *appsPage=new QWidget;
            appsPage->setLayout(applications);
            tabs->addTab(profiles,tr("Profile","Profiles"));
            tabs->addTab(appsPage,tr("Anwendungen","Applications"));
            column->addWidget(tabs);
        } else {
            auto *content=new QHBoxLayout;
            content->setSpacing(24);
            content->addLayout(rows);
            if (withApps) {
                rows->addRow(center::label(tr("Profile","Profiles"),"heading"));
                content->addLayout(applications,1);
            }
            column->addLayout(content);
        }
        // Keep the window resizable to its layout minimum on high-DPI screens.
        if (withApps) dialog->resize(compact?compactWidth:pairedWidth,560);
        else dialog->setMinimumWidth(490);
        notice->setTextFormat(Qt::PlainText);
        notice->setWordWrap(true);
        notice->setObjectName("notice");
        column->addWidget(notice);
        auto *buttons=new QDialogButtonBox(QDialogButtonBox::Save|QDialogButtonBox::Cancel);
        column->addWidget(buttons);
        save=buttons->button(QDialogButtonBox::Save);
        save->setText(tr("Speichern","Save"));
        save->setAutoDefault(false);
        buttons->button(QDialogButtonBox::Cancel)->setText(tr("Abbrechen","Cancel"));
        QObject::connect(buttons,&QDialogButtonBox::rejected,dialog,&QDialog::reject);
    }
    void commit(const Config &before,const Config &next,const std::function<void()> &changed) const {
        if (before.automatic || !modes::save(before,next)) {
            notice->setText(tr("Speichern fehlgeschlagen. Automatik ausschalten und Auswahl erneut prüfen.",
                               "Could not save. Disable automatic switching and review the selection."));
            return;
        }
        save->setEnabled(false);
        dialog->accept();
        changed();
    }
};
QString copyName(const Config &before,const QString &preset) {
    const auto suffix=tr(" – Kopie"," – Copy");
    // Reserve room for the suffix even for a maximum-length original.
    for (int n=1;n<=apps::maxRules+1;++n) {
        const auto ending=n==1?suffix:suffix+" "+QString::number(n);
        const auto candidate=preset.left(apps::maxTitle-ending.size()).trimmed()+ending;
        if (!before.powers.contains(candidate)) return candidate;
    }
    return {};
}
QComboBox *selection(const QString &id) {
    auto *box=new QComboBox;
    box->setObjectName(id);
    box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    box->setMinimumContentsLength(18);
    return box;
}
}
QString gpuLabel(int value) {
    switch (value) {
    case 0:return tr("Adaptiv","Adaptive");
    case 1:return tr("Maximale Leistung","Maximum performance");
    case 2:return tr("Automatisch","Automatic");
    default:return tr("Unverändert","Unchanged");
    }
}
QString networkLabel(const Mode &mode) {
    if (!mode.network) return tr("Aus","Off");
    return mode.switchWifi ? tr("Profilwechsel","Switch profile") : tr("Aktuelles WLAN","Current Wi-Fi");
}
QDialog *editPower(QWidget *parent,const Config &before,const QString &preset,bool duplicate,
                   std::function<void(const QString &)> changed) {
    if (before.automatic || (!preset.isEmpty() && !before.powers.contains(preset))) return nullptr;
    const Form f(parent,duplicate?tr("Energieprofil kopieren","Copy power profile"):
        preset.isEmpty()?tr("Energieprofil erstellen","Create power profile"):tr("Energieprofil bearbeiten","Edit power profile"));
    auto *nameEdit=new QLineEdit;
    nameEdit->setObjectName("energyName");
    nameEdit->setMaxLength(apps::maxTitle);
    auto *fedora=selection("modeFedora");
    fedora->addItem(tr("Ausgeglichen","Balanced"),"balanced");
    fedora->addItem(tr("Leistung","Performance"),"performance");
    fedora->addItem(tr("Energiesparen","Power saver"),"power-saver");
    auto *gpu=selection("modeGpu");
    for (int i=-1;i<=2;++i) gpu->addItem(gpuLabel(i),i);
    auto *amd=selection("modeAmd");
    amd->addItem(tr("Fedora folgen","Follow Fedora"),QString{});
    // Bind editing to the exact selection shown in the overview.
    const auto selected=before.powers.value(preset);
    nameEdit->setText(duplicate?copyName(before,preset):preset);
    if (duplicate) nameEdit->selectAll();
    if (!preset.isEmpty()) {
        fedora->setCurrentIndex(fedora->findData(selected.fedora));
        gpu->setCurrentIndex(gpu->findData(selected.nvidia));
    }
    nameEdit->setReadOnly(!duplicate && !preset.isEmpty());
    f.rows->addRow(tr("Name","Name"),nameEdit);
    f.rows->addRow("Fedora",fedora);
    f.rows->addRow("AMD · TuneD",amd);
    f.rows->addRow("NVIDIA · PowerMizer",gpu);
    f.notice->setText(tr("AMD folgt dem Fedora-Profil. Eine feste Zuordnung prüft das TuneD-Profil für Netz und Akku vor jedem Start.",
                         "AMD follows Fedora. A pinned choice checks the AC and battery TuneD profiles before each start."));
    auto *map=new QFutureWatcher<tuned::Snapshot>(f.dialog);
    amd->setEnabled(false);
    fedora->setEnabled(false);
    f.save->setEnabled(false);
    QObject::connect(map,&QFutureWatcherBase::finished,f.dialog,[=]{
        const auto profiles=map->result();
        for (auto it=profiles.ac.cbegin();it!=profiles.ac.cend();++it) {
            const auto battery=profiles.battery.value(it.key());
            if (!battery.isEmpty()) amd->addItem(it.value()+(it.value()!=battery?" / "+battery:QString{}),it.key());
        }
        const bool pinned=!selected.amdAc.isEmpty();
        const bool stale=pinned && (profiles.ac.value(selected.fedora)!=selected.amdAc ||
                                     profiles.battery.value(selected.fedora)!=selected.amdBattery);
        amd->setCurrentIndex(stale?-1:pinned?amd->findData(selected.fedora):0);
        if (stale) f.notice->setText(tr("TuneD-Zuordnung geändert. Bitte AMD erneut auswählen.","TuneD mapping changed. Select AMD again."));
        amd->setEnabled(true);
        fedora->setEnabled(true);
        f.save->setEnabled(true);
    });
    QObject::connect(fedora,&QComboBox::activated,f.dialog,[=]{amd->setCurrentIndex(0);});
    QObject::connect(amd,&QComboBox::activated,f.dialog,[=](int i){
        if (i>0) fedora->setCurrentIndex(fedora->findData(amd->currentData()));
    });
    QObject::connect(f.save,&QPushButton::clicked,f.dialog,[=]{
        const auto key=nameEdit->text().trimmed();
        if (!validName(key) || amd->currentIndex()<0) {
            f.notice->setText(tr("Bitte Profilnamen und AMD-Zuordnung prüfen.","Check the name and AMD mapping."));
            return;
        }
        if ((duplicate || preset.isEmpty()) && before.powers.contains(key)) {
            f.notice->setText(tr("Name bereits vergeben. Bitte einen anderen Namen wählen.","Name in use. Choose another name."));
            return;
        }
        const auto profiles=map->result();
        const auto pin=amd->currentData().toString();
        auto next=before;
        if (fedora->currentIndex()<0 || gpu->currentIndex()<0 ||
            (!duplicate && !preset.isEmpty() && key!=preset)) return;
        next.powers[key]={fedora->currentData().toString(),profiles.ac.value(pin),profiles.battery.value(pin),gpu->currentData().toInt()};
        f.commit(before,next,[changed,key]{changed(key);});
    });
    map->setFuture(QtConcurrent::run([]{return tuned::inspect();}));
    f.dialog->open();
    return f.dialog;
}

void editRule(QWidget *parent,const Config &before,int index,std::function<void()> changed) {
    if (before.automatic || index<0 || index>=Count) return;
    const Form f(parent,tr("Automatik für ","Automation for ")+name(index));
    auto *picker=new RulePicker(before,index);
    f.rows->addRow(picker);
    f.notice->setText(tr("Die Rückkehr gilt, wenn keine andere Regel mehr passt.",
                         "The return applies when no other rule matches."));
    f.dialog->resize(540,590);
    QObject::connect(f.save,&QPushButton::clicked,f.dialog,[=]{
        auto next=before;
        if (!picker->apply(next)) {
            f.notice->setText(tr("Anzahl der Apps und Rückkehrmodus prüfen.","Check the app count and return mode."));
            return;
        }
        f.commit(before,next,changed);
    });
    f.dialog->open();
}

void editMode(QWidget *parent,const Config &before,int index,std::function<void()> changed,OasisPanel *oasis) {
    const Form f(parent,name(index)+tr(" einrichten"," settings"),true);
    const auto current=before.modes[index];
    // The device identity and both curves are captured at dialog creation.
    const auto target=oasis?oasis->modeTarget():QString{};
    const auto draft=oasis?oasis->draft():oasis_curve::Curve{};
    const auto library=oasis_curve::profiles().value_or(oasis_curve::Profiles{});
    auto *external=selection("modeOasis");
    external->addItem(tr("Unverändert","Unchanged"),QString{});
    if (current.oasis) {
        external->addItem(externalLabel(current.oasis->preset)+tr(" · gespeichert"," · saved"),"saved");
        external->setCurrentIndex(1);
    }
    if (!target.isEmpty()) {
        for (const auto *key:{"balanced","quiet","early"}) external->addItem(externalLabel(key),key);
        for (const auto &profile:library.keys())
            external->addItem(tr("Eigenes Profil · ","My profile · ")+profile,oasis_curve::namedPrefix+profile);
        external->addItem(tr("Eigene Kurve übernehmen","Copy current curve"),"custom");
    }
    external->setEnabled(external->count()>1);
    auto *power=selection("modePower");
    power->addItems(before.powers.keys());
    power->setCurrentText(current.power);
    auto *cooling=selection("modeCooling");
    cooling->addItem(tr("Steuerung beibehalten","Keep fan control"),QString{});
    for (const auto &key:before.curves.keys()) cooling->addItem(key,key);
    cooling->setCurrentIndex(cooling->findData(current.fan));
    f.rows->addRow(tr("Energieprofil","Power profile"),power);
    f.rows->addRow(tr("Kühlprofil","Cooling profile"),cooling);
    f.rows->addRow(tr("OASIS-Kühlprofil","OASIS cooling"),external);
    auto *oasisHint=center::label(target.isEmpty()?tr("Zuerst unter OASIS ein Gerät zuordnen.","Pair a device under OASIS first.") :
        tr("Nur bei verbundenem Gerät und normalem Durchfluss.","Requires a connected unit and normal flow."),"sub");
    oasisHint->setWordWrap(true);
    f.rows->addRow(oasisHint);
    auto *enabled=new QCheckBox(tr("Netzwerk-Gaming einschalten","Enable network gaming"));
    enabled->setObjectName("modeNetwork");
    auto *wifi=selection("modeWifi");
    wifi->addItem(tr("Aktuelles WLAN beibehalten","Keep current Wi-Fi"));
    auto *probe=new QCheckBox(tr("Router-Latenz messen","Measure router latency"));
    auto *guard=new QCheckBox(tr("WLAN-Suchanfragen begrenzen","Limit Wi-Fi scans"));
    enabled->setChecked(current.network);
    probe->setChecked(current.probe);
    guard->setChecked(current.guard);
    f.rows->addRow(enabled);
    f.rows->addRow(tr("WLAN-Profil","Wi-Fi profile"),wifi);
    f.rows->addRow(probe);
    f.rows->addRow(guard);
    auto *profiles=new QFutureWatcher<QList<gaming::ProfileChoice>>(f.dialog);
    const auto toggle=[=]{
        const bool on=enabled->isChecked();
        wifi->setEnabled(on && profiles->isFinished());
        guard->setEnabled(on);
        probe->setEnabled(on);
        f.save->setEnabled(!on || !current.switchWifi || profiles->isFinished());
    };
    QObject::connect(enabled,&QCheckBox::toggled,f.dialog,toggle);
    QObject::connect(profiles,&QFutureWatcherBase::finished,f.dialog,[=]{
        for (const auto &p:profiles->result()) {
            if (p.savedId.isNull()) continue;
            wifi->addItem(p.name+(p.active?tr(" · verbunden"," · connected"):QString{}),p.savedId);
        }
        if (current.switchWifi) {
            wifi->setCurrentIndex(wifi->findData(current.wifi));
            if (wifi->currentIndex()<0)
                f.notice->setText(tr("Gespeichertes WLAN fehlt. Bitte eine neue Auswahl treffen.","Saved Wi-Fi missing. Please select again."));
        }
        toggle();
    });
    profiles->setFuture(QtConcurrent::run([]{return gaming::Network::choices();}));
    toggle();
    auto *picker=new RulePicker(before,index);
    f.applications->addWidget(picker);
    f.notice->setText(tr("Die Regel prüft laufende Apps, auch im Hintergrund.",
                         "Rules also match applications running in the background."));
    QObject::connect(f.save,&QPushButton::clicked,f.dialog,[=]{
        auto next=before;
        auto &m=next.modes[index];
        m.power=power->currentText();
        m.fan=cooling->currentData().toString();
        const auto key=external->currentData().toString();
        if (key.isEmpty()) m.oasis.reset();
        else if (key!="saved") {
            if (!oasis || target.isEmpty() || target!=oasis->modeTarget() ||
                (key=="custom" && draft!=oasis->draft())) {
                f.notice->setText(tr("Gerät oder OASIS-Kurve geändert. Bitte erneut öffnen.",
                                     "OASIS device or curve changed. Reopen this dialog."));
                return;
            }
            if (key.startsWith(oasis_curve::namedPrefix)) {
                const auto profile=key.mid(oasis_curve::namedPrefix.size());
                if (!library.contains(profile) || oasis_curve::profiles()!=library) {
                    f.notice->setText(tr("OASIS-Profile geändert. Bitte erneut öffnen.","OASIS profiles changed. Reopen this dialog."));
                    return;
                }
                m.oasis=External{target,key,library.value(profile)};
            } else m.oasis=External{target,key,preset(key).value_or(draft)};
        }
        m.network=enabled->isChecked();
        if (m.network && wifi->currentIndex()<0) return;
        m.switchWifi=m.network && wifi->currentIndex()>0;
        m.wifi=m.switchWifi ? wifi->currentData().toUuid() : QUuid{};
        m.probe=probe->isChecked();
        m.guard=guard->isChecked();
        if (!picker->apply(next)) {
            f.notice->setText(tr("Anzahl der Apps und Rückkehrmodus prüfen.","Check the app count and return mode."));
            return;
        }
        f.commit(before,next,changed);
    });
    f.dialog->open();
}
}
