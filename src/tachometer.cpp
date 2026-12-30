#include "language.hpp"
#include "quality.hpp"
#include "tachometer.hpp"
#include "records.hpp"
#include "telemetry.hpp"
#include "monitor_gate.hpp"
#include "../driver/xne16a25.h"
#include <QPainter>
#include <QPainterPath>
#include <algorithm>

namespace ktc {
namespace {
constexpr qint64 durationMs=120*millisecondsPerSecond;
constexpr qint64 staleMs=3*defaultIntervalMs;
constexpr int missing=-1;
constexpr int cardHeight=100;
}
Tachometer::Tachometer(int channel,QWidget *parent)
    : QWidget(parent),key(QStringLiteral(KTC_DRIVER " fan%1").arg(channel)),
      title(QString(ui::tr("Lüfter %1","Fan %1")).arg(channel)),accent(channel==1?"#58e0c0":"#89bdff") {
    expiry.setSingleShot(true);
    expiry.setTimerType(Qt::PreciseTimer);
    connect(&expiry,&QTimer::timeout,this,&Tachometer::refresh);
    setMinimumWidth(252);
    setFixedHeight(cardHeight);
    setToolTip(ui::tr("Drehzahl der letzten zwei Minuten. Fehlende Messungen bleiben als Lücken sichtbar.","Fan speed over the last two minutes. Gaps indicate missing readings."));
}
void Tachometer::push(const QJsonObject &sample) {
    const auto now=sample.value("elapsed_ms").toInteger();
    const int value=sample.value("fans").toObject().value(key).toInt(missing);
    const int lifetime=std::min(curve::maxAgeMs,quality::remainingMs(sample,"fans."+key));
    const auto rpm=lifetime>0 && value>=0 && value<=KTC_MAX_RPM ? value : missing;
    const auto boot=detail::MonitorGate::bootMs();
    const auto nowUs=monotonicUs();
    const auto stamp=sample.value("mono_us").toInteger(sample.contains("schema") ? -1 : nowUs);
    untilMs=0;
    if (boot>=0 && stamp>=0 && nowUs>=stamp && rpm!=missing)
        untilMs=boot+lifetime-(nowUs-stamp)/usPerMs;
    if (!readings.empty() && now<=readings.back().time) readings.clear();
    while (!readings.empty() && now-readings.front().time>durationMs) readings.pop_front();
    readings.push_back({now,rpm});
    if (isVisible() && !window()->isMinimized()) refresh();
    else expiry.stop();
}
void Tachometer::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    if (!window()->isMinimized()) refresh();
}
int Tachometer::currentRpm() const {
    const auto boot=detail::MonitorGate::bootMs();
    return !readings.empty() && boot>=0 && boot<untilMs ? readings.back().rpm : missing;
}
void Tachometer::refresh() {
    const auto rpm=currentRpm();
    if (rpm!=missing) expiry.start(int(std::max<qint64>(1,untilMs-detail::MonitorGate::bootMs())));
    else expiry.stop();
    setAccessibleName(title+(rpm==missing ? ui::tr(" ohne Messwert"," no reading") : QString(" %1 U/min").arg(rpm)));
    update();
}
void Tachometer::paintEvent(QPaintEvent *) {
    constexpr int pad=13, labelHeight=24, baseline=35, graphTop=66, graphBottom=cardHeight-10;
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    QLinearGradient background(0,0,width(),height());
    auto tint=accent;
    tint.setAlpha(21);
    background.setColorAt(0,tint);
    background.setColorAt(1,QColor("#131b25"));
    p.setBrush(background);
    p.drawRoundedRect(rect(),9,9);
    const auto current=currentRpm();
    // Draw the two channels in their respective curve colours.
    p.save();
    p.translate(pad+10,labelHeight-5);
    p.setPen(QPen(accent,1.4));
    p.drawEllipse(QPointF{},10,10);
    p.setBrush(accent);
    p.setPen(Qt::NoPen);
    for (int blade=0;blade<5;++blade) {
        p.drawEllipse(QRectF(-1,-8,4,6));
        p.rotate(72);
    }
    p.drawEllipse(QPointF{},2,2);
    p.restore();
    p.setPen(accent);
    p.drawText(pad+30, labelHeight,title);
    const QRect heading(pad,6,width()-pad*2,labelHeight);
    auto f=font();
    f.setBold(true);
    f.setPixelSize(17);
    p.setFont(f);
    p.setPen(current==missing ? QColor("#aac2cf") : accent);
    p.drawText(heading, Qt::AlignVCenter|Qt::AlignRight,
               current==missing ? ui::tr("Kein Messwert","No reading") : QString("%1 U/min").arg(current));
    int lo=KTC_MAX_RPM, hi=missing;
    for (const auto &r:readings) if (r.rpm!=missing) {
        lo=std::min(lo,r.rpm);
        hi=std::max(hi,r.rpm);
    }
    f.setBold(false);
    f.setPixelSize(12);
    p.setFont(f);
    p.setPen(QColor("#aac2cf"));
    p.drawText(pad,baseline+14,hi==missing ? ui::tr("Warte auf Drehzahlsensor","Waiting for fan speed") :
               QString(ui::tr("Min. %1   ·   Max. %2 U/min","Min. %1   ·   Max. %2 rpm")).arg(lo).arg(hi));
    p.setPen(QColor("#355260"));
    p.drawLine(pad,graphBottom,width()-pad,graphBottom);
    if (hi==missing) return;
    // Use a common baseline and expand for higher speeds.
    constexpr int referenceRpm=6000;
    const int top=std::max(referenceRpm,hi);
    const auto last=readings.back().time;
    QPainterPath curve;
    qint64 previous=-staleMs;
    bool visible=false;
    for (const auto &r:readings) {
        if (r.rpm==missing) {visible=false; continue;}
        const auto x=width()-pad-(width()-2.*pad)*double(last-r.time)/durationMs;
        const auto y=graphBottom-double(graphBottom-graphTop)*r.rpm/top;
        if (visible && r.time-previous<=staleMs) curve.lineTo(x,y);
        else curve.moveTo(x,y);
        previous=r.time;
        visible=true;
    }
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(accent,2.0));
    p.drawPath(curve);
    if (visible && current!=missing) p.drawEllipse(curve.currentPosition(),2.,2.);
}
}
