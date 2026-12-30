#include "energypage.hpp"
#include "tunededitor.hpp"
#include "energyview.hpp"
#include "powermizer.hpp"
#include "language.hpp"
#include "mode_edit.hpp"
#include <QDialog>
#include <QTime>
#include <QScrollArea>
#include <QPushButton>
#include "control.hpp"
#include "limits.hpp"
#include <QVBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QProgressBar>
#include <algorithm>

namespace ktc {
namespace {
constexpr auto orange="#ffb573",mint="#58e0c0",blue="#89bdff",muted="#2b4756";
constexpr int percent=100;
QDialog *popup(QWidget *parent,QWidget *content,const QString &title) {
    auto *dialog=new QDialog(parent);
    dialog->setWindowTitle(title);
    dialog->resize(1020,710);
    auto *body=new QVBoxLayout(dialog);
    auto *scroll=new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidget(content);
    body->addWidget(scroll);
    auto *close=new QPushButton(ui::tr("Schließen","Close"));
    body->addWidget(close,0,Qt::AlignRight);
    QObject::connect(close,&QPushButton::clicked,dialog,&QDialog::accept);
    return dialog;
}
QVBoxLayout *box(QVBoxLayout *column,const QString &title) {
    auto *frame=new QFrame;
    frame->setObjectName("box");
    auto *body=new QVBoxLayout(frame);
    body->setContentsMargins(17,13,17,13);
    body->setSpacing(9);
    if (!title.isEmpty()) body->addWidget(text(title,"heading"));
    column->addWidget(frame);
    return body;
}
QLabel *line(QVBoxLayout *body,const QString &caption) {
    auto *row=new QHBoxLayout;
    row->addWidget(text(caption));
    auto *result=text("…","plain");
    result->setAlignment(Qt::AlignRight|Qt::AlignVCenter);
    row->addWidget(result,1);
    body->addLayout(row);
    return result;
}
QProgressBar *gauge(QVBoxLayout *body,const QString &label,const QString &color) {
    auto *bar=new QProgressBar;
    bar->setAccessibleName(label);
    bar->setTextVisible(false);
    bar->setRange(0,percent);
    bar->setFixedHeight(9);
    bar->setStyleSheet(QString("QProgressBar{border:0;border-radius:4px;background:%1}"
                               "QProgressBar::chunk{border-radius:4px;background:%2}").arg(muted,color));
    body->addWidget(bar);
    return bar;
}
QString reading(const QJsonValue &v,const QString &unit,int digits=0) {
    return v.isDouble() ? QLocale().toString(v.toDouble(),'f',digits)+" "+unit : ui::tr("k. A.","N/A");
}
void signalState(QLabel *label,const QJsonValue &value) {
    const bool active=value.toBool();
    label->setText(value.isBool()?(active?ui::tr("Gemeldet","Reported"):ui::tr("Keine Meldung","No report")):ui::tr("Unbekannt","Unknown"));
    if (active!=label->property("active").toBool()) {
        label->setProperty("active",active);
        label->setStyleSheet(active ? "color:#ffb573" : "");
    }
}
void progress(QProgressBar *bar,const QJsonValue &value,double scale=percent) {
    if (!value.isDouble() || value.toDouble()<0 || !(scale>0)) {bar->reset();return;}
    bar->setValue(qRound(percent*std::clamp(value.toDouble()/scale,0.,1.)));
}
}
EnergyPage::EnergyPage(QWidget *profile,QWidget *parent):QWidget(parent),profile_(profile) {
    tunedDialog_=popup(this,tuned_=new TunedEditor,ui::tr("Fedora-Profile","Fedora profiles"));
    detailsDialog_=popup(this,details_=new EnergyView,ui::tr("Profilprüfung","Profile details"));
    oldDialog_=popup(this,editor_=new EnergyEditor,ui::tr("Bisherige Anwendungsprofile","Legacy application profiles"));
    auto *layout=new QVBoxLayout(this);
    layout->setContentsMargins(0,14,0,0);
    layout->setSpacing(12);
    auto *power=box(layout,{});
    auto *header=new QHBoxLayout;
    cpu_=text("CPU","heading");
    cpu_->setStyleSheet("color:#ffb573;font-size:23px");
    gpu_=text("GPU","heading");
    gpu_->setStyleSheet("color:#58e0c0;font-size:23px");
    for (auto *value:{cpu_,gpu_}) {
        value->setWordWrap(false);
        header->addWidget(value,1,Qt::AlignCenter);
    }
    power->addLayout(header);
    auto *columns=new QHBoxLayout;
    columns->setSpacing(12);
    layout->addLayout(columns);
    auto *left=new QVBoxLayout;
    auto *right=new QVBoxLayout;
    columns->addLayout(left,1);
    columns->addLayout(right,1);
    auto *presets=box(left,ui::tr("XMG-Energieprofile","XMG power profiles"));
    summary_=text({},"plain");
    summary_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    summary_->setWordWrap(true);
    presets->addWidget(summary_);
    auto *edit=new QPushButton(ui::tr("Profil erstellen oder bearbeiten …","Create or edit profile …"));
    edit->setObjectName("editEnergy");
    presets->addWidget(edit);
    connect(edit,&QPushButton::clicked,this,[this]{modes::editPower(this,[this]{updatePresets();});});
    auto *cpu=box(left,"AMD Ryzen");
    cpuClock_=line(cpu,ui::tr("Auslastung und Takt","Utilization and clock"));
    cpuGauge_=gauge(cpu,ui::tr("CPU-Auslastung","CPU load"),orange);
    cpuMode_=line(cpu,ui::tr("Boost und EPP (CPU0)","Boost and EPP (CPU0)"));
    left->addWidget(profile);
    auto *supply=box(left,ui::tr("Stromversorgung","Power supply"));
    source_=line(supply,ui::tr("Versorgung","Source"));
    battery_=line(supply,ui::tr("Akku","Battery"));
    batteryGauge_=gauge(supply,ui::tr("Akkuladung","Battery level"),blue);
    left->addStretch();
    auto *nv=box(right,"NVIDIA GeForce");
    gpuClock_=line(nv,ui::tr("Auslastung und Takt","Utilization and clock"));
    gpuGauge_=gauge(nv,ui::tr("GPU-Auslastung","GPU utilization"),mint);
    gpuLimit_=line(nv,ui::tr("Standard / konfiguriert / effektiv","Default / configured / enforced"));
    powerGauge_=gauge(nv,ui::tr("GPU-Leistung relativ zum aktuellen Limit","GPU power relative to current limit"),mint);
    powerGauge_->setToolTip(ui::tr("Gemessene GPU-Leistung bezogen auf das aktuell gemeldete Wattlimit.","Measured GPU power relative to the reported limit."));
    gpuInstant_=line(nv,ui::tr("Momentanleistung","Instantaneous power"));
    gpuTemp_=line(nv,ui::tr("Temperatur","Temperature"));
    powerd_=line(nv,ui::tr("Dienst nvidia-powerd","nvidia-powerd service"));
    powerd_->setToolTip(ui::tr("Der Dienststatus belegt keine momentane Leistungsverschiebung durch Dynamic Boost.","The service status alone cannot confirm a power shift through Dynamic Boost."));
    nv->addWidget(mizer_=new PowerMizer);
    auto *alerts=box(right,ui::tr("Meldungen","Notifications"));
    message_=line(alerts,"AMD");
    diagnostic_=line(alerts,"NVIDIA");
    auto *open=new QPushButton(ui::tr("In Diagnose ansehen","View in Diagnostics"));
    open->setObjectName("openPowerDiagnostics");
    alerts->addWidget(open);

    diagnostics_=new QWidget(this);
    auto *diagnosticLayout=new QVBoxLayout(diagnostics_);
    diagnosticLayout->setContentsMargins(0,14,0,0);
    auto *signalsBox=box(diagnosticLayout,ui::tr("Aktuelle Meldungen · AMD und NVIDIA","Live signals · AMD and NVIDIA"));
    snapshot_=text({},"notice");
    snapshot_->setHidden(true);
    signalsBox->addWidget(snapshot_);
    amdState_=line(signalsBox,ui::tr("AMD-Status","AMD status"));
    amdState_->setWordWrap(true);
    gpuThermal_=line(signalsBox,ui::tr("Thermische Drosselung","Thermal throttling"));
    gpuPower_=line(signalsBox,ui::tr("Leistungsgrenze","Power limit"));
    gpuBrake_=line(signalsBox,ui::tr("Externes Bremssignal","External power brake"));
    connect(open,&QPushButton::clicked,this,[this]{
        QStringList active;
        if (message_->property("active").toBool()) active<<"AMD · "+amdState_->text();
        if (gpuThermal_->property("active").toBool()) active<<ui::tr("NVIDIA thermisch","NVIDIA thermal");
        if (gpuPower_->property("active").toBool()) active<<ui::tr("NVIDIA Leistungsgrenze","NVIDIA power limit");
        if (gpuBrake_->property("active").toBool()) active<<ui::tr("NVIDIA Bremssignal","NVIDIA power brake");
        snapshot_->setVisible(!active.isEmpty());
        snapshot_->setText(ui::tr("Beim Öffnen um ","When opened at ")+QTime::currentTime().toString("HH:mm:ss")+"   ·   "+active.join("   ·   "));
        if (openDiagnostics) openDiagnostics();
    });
    signalsBox->addWidget(text(ui::tr("Ein aktives Signal allein erklärt keinen Takteinbruch.","One active signal alone cannot explain a clock drop.")));
    right->addStretch();
    layout->addStretch();
}

void EnergyPage::showProfiles() {oldDialog_->open();}
void EnergyPage::showDetails() {detailsDialog_->open();}
void EnergyPage::showTuned() {tunedDialog_->open();}
void EnergyPage::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    updatePresets();
}
void EnergyPage::updatePresets() {
    const auto config=modes::load();
    summary_->setText(config ? ui::tr("%1 Profile   ·   Fedora, AMD und NVIDIA","%1 profiles   ·   Fedora, AMD and NVIDIA").arg(config->powers.size()) :
                      ui::tr("Profildatei nicht lesbar.","Profile file unreadable."));
}
bool EnergyPage::reserveModes(bool reserve) {
    if ((reserve && mizer_->busy()) || !editor_->manageModes(reserve)) return false;
    managed_=reserve;
    mizer_->setEnabled(!reserve && editor_->isEnabled());
    return true;
}
void EnergyPage::benchmarkActive(bool active) {
    profile_->setEnabled(!active);
    mizer_->setEnabled(!active && !managed_);
    editor_->setEnabled(!active || ruleActive());
    details_->benchmarkSample({});
}
void EnergyPage::benchmarkSample(const QJsonObject &row) {details_->benchmarkSample(row);}
void EnergyPage::shutdown() {
    editor_->shutdown();
    mizer_->shutdown();
}

bool EnergyPage::changing() const {return mizer_->busy() || ruleActive();}
void EnergyPage::push(const QJsonObject &s) {
    details_->push(s);
    const auto state=s["energy"]["powerd"].toString();
    powerd_->setText(state=="active"?ui::tr("Aktiv","Active"):state=="inactive"?ui::tr("Inaktiv","Inactive"):
                     state.isEmpty()?ui::tr("Unbekannt","Unknown"):state);
    const auto quality=s["quality"].toObject();
    const auto value=[&](const QString &key) {
        return quality.value(key).toObject().value("state")=="valid" ? s.value(key) : QJsonValue();
    };
    tuned_->setProfile(value("profile").toString());
    cpu_->setText(ui::tr("CPU-Paket   ","CPU package   ")+reading(value("cpu_w"),"W",1));
    gpu_->setText("GPU   "+reading(value("gpu_w"),"W",1));
    cpuClock_->setText(reading(value("cpu_pct"),"%")+"   ·   "+reading(value("cpu_mhz"),"MHz"));
    progress(cpuGauge_,value("cpu_pct"));
    source_->setText(value("ac_online").isBool()?(value("ac_online").toBool()?ui::tr("Netzbetrieb","AC power"):ui::tr("Netz getrennt","Disconnected")):ui::tr("Unbekannt","Unknown"));
    const auto status=value("battery_status").toString();
    const auto label=status=="Full"?ui::tr("Voll","Full"):status=="Charging"?ui::tr("Wird geladen","Charging"):status=="Discharging"?ui::tr("Entlädt","Discharging"):
                     status=="Not charging"?ui::tr("Lädt nicht","Not charging"):ui::tr("Status unbekannt","Status unknown");
    battery_->setText(reading(value("battery_pct"),"%")+"   ·   "+label);
    progress(batteryGauge_,value("battery_pct"));
    const auto boost=value("cpu_boost");
    const QString boostText=boost.isBool()?(boost.toBool()?ui::tr("Erlaubt","Allowed"):ui::tr("Aus","Off")):ui::tr("Unbekannt","Unknown");
    cpuMode_->setText(boostText+"   ·   "+value("cpu_epp").toString(ui::tr("k. A.","N/A")));
    const auto raw=value("amd_status").toInteger(-1);
    const auto flags=raw>=0 ? amdFlags(static_cast<quint32>(raw)) : QStringList{};
    amdState_->setText(raw<0?QString(ui::tr("Unbekannt","Unknown")):raw==0?QString(ui::tr("Keine Meldung","No report")):
        flags.isEmpty()?"0x"+QString::number(raw,16):flags.join(", "));
    gpuClock_->setText(reading(value("gpu_pct"),"%")+"   ·   "+reading(value("gpu_mhz"),"MHz"));
    progress(gpuGauge_,value("gpu_pct"));
    gpuLimit_->setText(reading(value("gpu_default_limit_w"),"W")+" / "+reading(value("gpu_configured_limit_w"),"W")+" / "+reading(value("gpu_enforced_limit_w"),"W"));
    progress(powerGauge_,value("gpu_w"),value("gpu_enforced_limit_w").toDouble());
    gpuInstant_->setText(reading(value("gpu_instant_w"),"W",1));
    gpuTemp_->setText(reading(value("gpu_c"),"°C",1));
    signalState(gpuThermal_,value("gpu_thermal"));
    signalState(gpuPower_,value("gpu_power_cap"));
    signalState(gpuBrake_,value("gpu_power_brake"));
    signalState(message_,raw<0?QJsonValue{}:QJsonValue(raw>0));
    const auto thermal=value("gpu_thermal"),power=value("gpu_power_cap"),brake=value("gpu_power_brake");
    const bool report=thermal.toBool() || power.toBool() || brake.toBool();
    const bool complete=thermal.isBool() && power.isBool() && brake.isBool();
    signalState(diagnostic_,report || complete ? QJsonValue(report) : QJsonValue{});
}
}
