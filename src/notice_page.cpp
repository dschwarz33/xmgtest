#include "notice_page.hpp"
#include "center_art.hpp"
#include "language.hpp"
#include "telemetry.hpp"
#include <QCheckBox>
#include <QFrame>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QVBoxLayout>

namespace ktc {
namespace {
QSettings preferences() {
    return QSettings(QSettings::IniFormat,QSettings::UserScope,"KeyTempControl","desktop");
}
thermal_notice::Options read() {
    auto store=preferences();
    store.setFallbacksEnabled(false);
    const auto enabled=[&](const QString &key){return store.value(key).toString()=="true";};
    return {enabled("notices/processor"),enabled("notices/graphics")};
}
}
NoticePage::NoticePage(QWidget *parent):QWidget(parent),saved_(read()) {
    auto *page=new QVBoxLayout(this);
    page->setContentsMargins(0,14,0,0);
    page->setSpacing(14);
    auto *card=new QFrame;
    card->setObjectName("box");
    auto *body=new QVBoxLayout(card);
    body->setContentsMargins(20,18,20,18);
    body->setSpacing(13);
    page->addWidget(card);
    auto *header=new QHBoxLayout;
    header->addWidget(center::symbol(center::Icon::Pulse,QColor("#ffb573")));
    header->addWidget(center::label(ui::tr("Thermische Drosselung","Thermal throttling"),"heading"),1);
    header->addWidget(test_=new QPushButton(ui::tr("Testnachricht","Test notification")));
    test_->setObjectName("testNotification");
    body->addLayout(header);
    const auto hint=[&](const QString &message) {
        auto *label=center::label(message,"sub");
        label->setWordWrap(true);
        body->addWidget(label);
        return label;
    };
    state_=hint({});
    body->addWidget(processor_=new QCheckBox(ui::tr("Prozessor (AMD oder Intel)","Processor (AMD or Intel)")));
    processor_->setObjectName("notifyProcessor");
    processor_->setChecked(saved_.processor);
    hint(ui::tr("Bei einer AMD-Temperaturgrenze oder einem neuen thermischen Ereignis des Intel-Prozessors.",
                "When AMD reports a thermal limit or an Intel processor reports a new thermal event."));
    body->addSpacing(4);
    body->addWidget(graphics_=new QCheckBox(ui::tr("NVIDIA-Grafikkarte","NVIDIA graphics")));
    graphics_->setObjectName("notifyGraphics");
    graphics_->setChecked(saved_.graphics);
    hint(ui::tr("Wenn die GPU eine thermische Drosselung meldet.","When the GPU reports thermal throttling."));
    body->addSpacing(8);
    hint(ui::tr("Ein Hinweis pro Ereignis, höchstens alle fünf Minuten je Quelle. Hohe Temperaturen allein sowie Strom- und Leistungsgrenzen bleiben stumm.",
                "One notification per episode, at most every five minutes per source. Temperature readings alone and current or power limits are silent."));
    feedback_=center::label({},"notice");
    feedback_->setWordWrap(true);
    page->addWidget(feedback_);
    page->addStretch();
    setAvailable(false);
    for (auto *check:{processor_,graphics_}) connect(check,&QCheckBox::clicked,this,[this]{save();});
    connect(test_,&QPushButton::clicked,this,[this]{
        deliver(ui::tr("XMG Thermik · Test","XMG Thermik · Test"),
                ui::tr("So sieht eine Mitteilung aus. Es liegt kein Messereignis zugrunde.",
                       "This is a test notification. No sensor event triggered it."));
    });
}
void NoticePage::save() {
    const thermal_notice::Options next{processor_->isChecked(),graphics_->isChecked()};
    auto store=preferences();
    store.setFallbacksEnabled(false);
    store.setValue("notices/processor",next.processor);
    store.setValue("notices/graphics",next.graphics);
    store.sync();
    if (store.status()==QSettings::NoError && read()==next) {
        saved_=next;
        feedback_->setText(ui::tr("Gespeichert.","Saved."));
        return;
    }
    processor_->setChecked(saved_.processor);
    graphics_->setChecked(saved_.graphics);
    feedback_->setText(ui::tr("Mitteilungen konnten nicht gespeichert werden.","Could not save notification settings."));
}
void NoticePage::setAvailable(bool available) {
    available_=available;
    test_->setEnabled(available);
    state_->setText(available?ui::tr("Aktivierte Hinweise erscheinen auch im Infobereich. KDE kann sie bei „Nicht stören“ zurückhalten.",
                                   "Desktop notifications work in the tray. Do Not Disturb may hide them."):
                             ui::tr("Desktop-Mitteilungen sind zurzeit nicht verfügbar.","Desktop notifications are currently unavailable."));
}
void NoticePage::deliver(const QString &title,const QString &message) {
    if (!available_) return;
    const bool sent=notify && notify(title,message);
    feedback_->setText(sent?ui::tr("An den Desktop übergeben.","Sent to the desktop."):
                             ui::tr("Mitteilung konnte nicht übergeben werden.","Could not send notification."));
}
void NoticePage::observe(const QJsonObject &sample) {
    const auto signalsNow=filter_.observe(sample,saved_,monotonicUs());
    if (!signalsNow.any()) return;
    QStringList lines;
    if (signalsNow.amd) lines<<ui::tr("AMD meldet eine Temperaturgrenze.","AMD reports a thermal limit.");
    if (signalsNow.intel) lines<<ui::tr("Die CPU meldet thermische Drosselung.","The CPU reports thermal throttling.");
    if (signalsNow.nvidia) lines<<ui::tr("Die NVIDIA-GPU meldet thermische Drosselung.","The NVIDIA GPU reports thermal throttling.");
    deliver(ui::tr("XMG Thermik · Temperaturgrenze","XMG Thermik · Thermal limit"),lines.join(" "));
}
}
