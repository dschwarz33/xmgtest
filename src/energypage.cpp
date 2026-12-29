#include "energypage.hpp"
#include "tunededitor.hpp"
#include "energyview.hpp"
#include "powermizer.hpp"
#include "language.hpp"
#include <QTabWidget>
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
    auto *outer=new QVBoxLayout(this);
    outer->setContentsMargins(0,0,0,0);
    tabs_=new QTabWidget;
    outer->addWidget(tabs_);
    auto *overview=new QWidget;
    tabs_->addTab(overview,ui::tr("Übersicht","Overview"));
    tabs_->addTab(tuned_=new TunedEditor,ui::tr("Fedora-Profile","Fedora profiles"));
    tabs_->addTab(details_=new EnergyView,ui::tr("Profilprüfung","Profile details"));
    tabs_->addTab(editor_=new EnergyEditor,ui::tr("Anwendungsprofile","Application profiles"));
    auto *layout=new QVBoxLayout(overview);
    layout->setContentsMargins(0,14,0,0);
    layout->setSpacing(12);
    auto *power=box(layout,{});
    auto *header=new QHBoxLayout;
    cpu_=text(ui::tr("CPU-Paket","CPU package"),"heading");
    cpu_->setStyleSheet("color:#ffb573");
    gpu_=text("GPU","heading");
    gpu_->setStyleSheet("color:#58e0c0");
    sum_=text("…","heading");
    for (auto *value:{cpu_,sum_,gpu_}) value->setWordWrap(false);
    header->addWidget(cpu_);
    header->addStretch();
    header->addWidget(sum_);
    header->addStretch();
    header->addWidget(gpu_);
    power->addLayout(header);
    split_=gauge(power,ui::tr("Anteil des CPU-Pakets an der Summe von CPU und GPU","CPU package share of combined CPU and GPU power"),orange);
    split_->setToolTip(ui::tr("Orange zeigt den CPU-Anteil, Grün den GPU-Anteil. Die Summe enthält nur diese beiden Messwerte. Sie entspricht nicht dem Verbrauch des gesamten Notebooks.","Orange shows CPU power and green shows GPU power. The total only covers these two components."));
    power->addWidget(mizer_=new PowerMizer);
    auto *columns=new QHBoxLayout;
    columns->setSpacing(12);
    layout->addLayout(columns);
    auto *left=new QVBoxLayout;
    auto *right=new QVBoxLayout;
    columns->addLayout(left,1);
    columns->addLayout(right,1);
    left->addWidget(profile);
    auto *supply=box(left,ui::tr("Stromversorgung","Power supply"));
    source_=line(supply,ui::tr("Versorgung","Source"));
    battery_=line(supply,ui::tr("Akku","Battery"));
    batteryGauge_=gauge(supply,ui::tr("Akkuladung","Battery level"),blue);
    auto *cpu=box(left,"AMD Ryzen");
    cpuMode_=line(cpu,ui::tr("Boost und EPP (CPU0)","Boost and EPP (CPU0)"));
    amdState_=line(cpu,ui::tr("AMD-Status","AMD status"));
    amdState_->setToolTip(ui::tr("Momentane AMD-Signale. Einzelne Meldungen erklären einen Takteinbruch nicht automatisch.","Current AMD signals. A single report may be unrelated to a clock drop."));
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
    nv->addWidget(text(ui::tr("Der Dienststatus allein zeigt keinen aktiven Boost an.","Service status alone cannot confirm an active boost.")));
    auto *signalsBox=box(right,ui::tr("NVIDIA-Meldungen","NVIDIA signals"));
    gpuThermal_=line(signalsBox,ui::tr("Thermische Drosselung","Thermal throttling"));
    gpuPower_=line(signalsBox,ui::tr("Leistungsgrenze","Power limit"));
    gpuBrake_=line(signalsBox,ui::tr("Externes Bremssignal","External power brake"));
    right->addStretch();
    layout->addStretch();
}

void EnergyPage::showProfiles() {
    tabs_->setCurrentWidget(editor_);
}
void EnergyPage::benchmarkActive(bool active) {
    profile_->setEnabled(!active);
    mizer_->setEnabled(!active);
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
    const auto cpu=value("cpu_w").toDouble(-1),gpu=value("gpu_w").toDouble(-1);
    const bool known=cpu>=0 && gpu>=0 && cpu+gpu>0;
    sum_->setText(ui::tr("Summe   ","Total   ")+(known?reading(cpu+gpu,"W",1):QString(ui::tr("k. A.","N/A"))));
    if (known!=split_->property("known").toBool()) {
        split_->setProperty("known",known);
        split_->setStyleSheet(QString("QProgressBar{border:0;border-radius:4px;background:%1}"
                                      "QProgressBar::chunk{border-radius:4px;background:%2}").arg(known?mint:muted,orange));
    }
    progress(split_,cpu,known?cpu+gpu:0.);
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
}
}
