#include "oasis_visual.hpp"
#include "oasis_panel_limits.h"
#include "oasis_protocol.hpp"
#include "language.hpp"
#include <QComboBox>
#include <QFrame>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QRegularExpressionValidator>
#include <QSlider>
#include <QSpinBox>
#include <QVBoxLayout>

namespace ktc::oasis_panel {
namespace {
QLabel *caption(const QString &message,const char *role="sub") {
    auto *w=new QLabel(message);
    w->setObjectName(role);
    w->setTextFormat(Qt::PlainText);
    w->setWordWrap(true);
    return w;
}
void rotor(QPainter &p,qreal radius,const QColor &tint) {
    p.save();
    p.scale(radius,radius);
    p.setPen(Qt::NoPen);
    p.setBrush(tint);
    // Construct one swept blade in unit-circle coordinates.
    QPainterPath blade;
    blade.moveTo(.12,-.15);
    blade.cubicTo(.17,-.37,.54,-.74,.22,-.92);
    blade.cubicTo(-.08,-1.02,-.38,-.7,-.12,-.18);
    blade.closeSubpath();
    constexpr int bladeCount=7; // Even angular spacing for this schematic fan symbol.
    for (int i=0;i<bladeCount;++i) {
        p.drawPath(blade);
        p.rotate(360.0/bladeCount);
    }
    p.drawEllipse(QPointF(),.16,.16);
    p.restore();
}
}
class Dial::Ring final : public QWidget {
public:
    explicit Ring(bool water):pump(water) {
        setMinimumSize(dialWidth,dialHeight);
        setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Expanding);
    }
    int duty=0;
private:
    bool pump;
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const auto scale=std::min(qreal(width())/dialWidth,qreal(height())/dialHeight);
        p.translate(width()/2.,height()/2.+6*scale);
        p.scale(scale,scale);
        const QColor accent(pump?"#72bfff":"#5be5c2");
        const QRectF bounds(-60,-60,120,120);
        const auto arc=[&](const QColor &c,int value) {
            p.setPen(QPen(c,9,Qt::SolidLine,Qt::RoundCap));
            // QPainter arcs are measured in sixteenths of a degree.
            constexpr int perDegree=16;
            p.drawArc(bounds,dialStart*perDegree,-dialSpan*perDegree*value/lct::maxDuty);
        };
        arc(QColor("#294554"),lct::maxDuty);
        arc(accent,duty);
        p.save();
        p.rotate(-dialStart);
        for (int i=0;i<dialTicks;++i) {
            p.setPen(QPen(i*lct::maxDuty<=duty*(dialTicks-1)?accent:QColor("#426371"),1.4));
            p.drawLine(69,0,i%5==0?76:72,0);
            p.rotate(double(dialSpan)/(dialTicks-1));
        }
        p.restore();
        p.save();
        p.translate(0,-29);
        if (pump) {
            QPainterPath drop;
            drop.moveTo(0,-12);
            drop.cubicTo(-3,-6,-10,1,-9,5);
            drop.cubicTo(-7,15,7,15,9,5);
            drop.cubicTo(10,1,3,-6,0,-12);
            p.fillPath(drop,accent);
            p.setPen(QPen(QColor("#182c39"),1.5));
            p.drawArc(-6,-1,12,10,180*16,80*16);
        } else rotor(p,12,accent);
        p.restore();
        auto f=font();
        f.setPixelSize(27);
        f.setBold(true);
        p.setFont(f);
        p.setPen(QColor("#f2faff"));
        p.drawText(QRectF(-60,-14,120,42),Qt::AlignCenter,QString::number(duty)+" %");
        f.setPixelSize(12);
        f.setBold(false);
        p.setFont(f);
        p.setPen(QColor("#b0cad6"));
        p.drawText(QRectF(-52,22,104,23),Qt::AlignCenter,ui::tr("Vorgabe","Target"));
    }
};
Dial::Dial(bool pump) {
    auto *root=new QVBoxLayout(this);
    root->setContentsMargins(0,0,0,0);
    auto *card=new QFrame;
    root->addWidget(card);
    card->setObjectName("box");
    auto *layout=new QVBoxLayout(card);
    layout->setContentsMargins(18,12,18,14);
    auto *bar=new QHBoxLayout;
    const auto name=pump?ui::tr("Pumpe","Pump"):ui::tr("OASIS-Lüfter","OASIS fan");
    bar->addWidget(caption(name,"heading"),1);
    value=new QSpinBox;
    value->setObjectName(pump?"oasisPump":"oasisFan");
    value->setAccessibleName(name);
    value->setButtonSymbols(QAbstractSpinBox::NoButtons);
    value->setAlignment(Qt::AlignCenter);
    value->setSuffix(" %");
    value->setRange(pump?lct::minPump:lct::minFan,lct::maxDuty);
    value->setValue(value->minimum());
    bar->addWidget(value);
    layout->addLayout(bar);
    ring=new Ring(pump);
    layout->addWidget(ring,1);
    auto *line=new QHBoxLayout;
    sliderInternal=new QSlider(Qt::Horizontal);
    sliderInternal->setAccessibleName(name);
    sliderInternal->setRange(value->minimum(),value->maximum());
    const QString tint=pump?"#72bfff":"#5be5c2";
    sliderInternal->setStyleSheet(QString("QSlider{background:transparent; min-height:20px}"
        "QSlider::groove:horizontal{height:5px;background:#345160;border-radius:2px}"
        "QSlider::sub-page:horizontal{background:%1;border-radius:2px}"
        "QSlider::handle:horizontal{background:%1;width:15px;margin:-5px 0;border-radius:7px}").arg(tint));
    line->addWidget(caption(QString::number(value->minimum())+" %"));
    line->addWidget(sliderInternal,1);
    line->addWidget(caption("100 %"));
    layout->addLayout(line);
    last=caption(ui::tr("Noch keine Übertragung","No transfer yet"));
    last->setAlignment(Qt::AlignCenter);
    layout->addWidget(last);
    connect(sliderInternal,&QSlider::valueChanged,value,&QSpinBox::setValue);
    const auto updateValue=[this](int number){
        ring->duty=number;
        ring->update();
        sliderInternal->setValue(number);
    };
    connect(value,&QSpinBox::valueChanged,this,updateValue);
    updateValue(value->value());
}
void Dial::editable(bool enabled) {
    value->setEnabled(enabled);
    sliderInternal->setEnabled(enabled);
}

class Lighting::Preview final : public QWidget {
public:
    QColor led;
    QString effect;
    Preview() {
        setMinimumSize(minimumPreviewWidth,previewHeight);
        setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);
    }
private:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const auto scale=std::min(qreal(width())/previewWidth,qreal(height())/previewHeight);
        p.translate(width()/2.,height()/2.);
        p.scale(scale,scale);
        const bool multi=effect=="colorful" || effect=="breathe-color";
        QColor light=(effect=="off" || !led.isValid())?QColor("#344955"):led;
        if (multi) light=QColor("#65dccf");
        // Draw a static preview only. Nothing here observes or controls the device.
        QRadialGradient halo(0,0,140);
        QColor glow=light;
        glow.setAlpha(63);
        halo.setColorAt(0,glow);
        glow.setAlpha(0);
        halo.setColorAt(1,glow);
        p.setPen(Qt::NoPen);
        p.setBrush(halo);
        p.drawEllipse(QPointF(),140,140);
        QLinearGradient bevel(-75,-97,75,97);
        bevel.setColorAt(0,QColor("#5a707d"));
        bevel.setColorAt(.28,QColor("#253b4c"));
        bevel.setColorAt(1,QColor("#0c161f"));
        p.setBrush(bevel);
        p.drawRoundedRect(QRectF(-78,-104,156,208),15,15);
        p.setBrush(QColor("#09141d"));
        p.drawRoundedRect(QRectF(-74,-100,148,200),12,12);
        QLinearGradient band(-60,0,60,0);
        if (multi) {
            band.setColorAt(0,QColor("#f870aa"));
            band.setColorAt(.35,QColor("#a574fa"));
            band.setColorAt(.65,QColor("#58b8ff"));
            band.setColorAt(1,QColor("#56e6ac"));
        } else {
            band.setColorAt(0,light.darker(126));
            band.setColorAt(.5,light);
            band.setColorAt(1,light.darker(126));
        }
        p.setBrush(band);
        p.drawRoundedRect(QRectF(-61,-80,122,6),3,3);
        p.setBrush(QColor("#142937"));
        p.drawEllipse(QPointF(),62,62);
        rotor(p,51,QColor("#355160"));
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor("#0a1720"),2));
        for (int r=18;r<=59;r+=7) p.drawEllipse(QPointF(),r,r);
        p.setPen(QColor("#cddeea"));
        auto f=font();
        f.setBold(true);
        f.setPixelSize(12);
        f.setLetterSpacing(QFont::AbsoluteSpacing,4);
        p.setFont(f);
        p.drawText(QRectF(-70,68,140,21),Qt::AlignCenter,"OASIS");
    }
};

Lighting::Lighting() {
    auto *layout=new QHBoxLayout(this);
    layout->setContentsMargins(0,8,0,0);
    auto *visual=new QFrame;
    visual->setObjectName("box");
    auto *left=new QVBoxLayout(visual);
    preview=new Preview;
    left->addWidget(preview,1);
    auto *info=caption(ui::tr("Farbvorschau · schematisch","Color preview · schematic"));
    info->setAlignment(Qt::AlignCenter);
    left->addWidget(info);
    layout->addWidget(visual,2);
    auto *card=new QFrame;
    card->setObjectName("box");
    auto *panel=new QVBoxLayout(card);
    panel->setContentsMargins(20,18,20,18);
    panel->setSpacing(12);
    panel->addWidget(caption(ui::tr("Gehäusebeleuchtung","Case lighting"),"heading"));
    mode=new QComboBox;
    mode->setObjectName("oasisEffect");
    mode->setAccessibleName(ui::tr("Lichteffekt","Lighting effect"));
    mode->addItem(ui::tr("Statisch","Static"),"static");
    mode->addItem(ui::tr("Pulsieren","Breathe"),"breathe");
    mode->addItem(ui::tr("Farbwechsel","Color cycle"),"colorful");
    mode->addItem(ui::tr("Pulsierender Farbwechsel","Breathing colors"),"breathe-color");
    mode->addItem(ui::tr("Aus","Off"),"off");
    panel->addWidget(mode);
    options=new QWidget;
    auto *colorsLayout=new QVBoxLayout(options);
    colorsLayout->setContentsMargins(0,0,0,0);
    auto *swatchBar=new QHBoxLayout;
    for (const auto *code:colors) {
        auto *choice=new QPushButton;
        const QString swatch=QString::fromLatin1(code);
        choice->setFixedSize(32,32);
        choice->setAccessibleName(swatch);
        choice->setToolTip(swatch);
        choice->setStyleSheet("QPushButton{border:2px solid #26424f;border-radius:15px;padding:0;background:"+swatch+
                              "}QPushButton:hover,QPushButton:focus{border-color:white}");
        connect(choice,&QPushButton::clicked,this,[this,swatch]{hex->setText(swatch.toUpper());});
        swatchBar->addWidget(choice);
    }
    swatchBar->addStretch();
    colorsLayout->addLayout(swatchBar);
    auto *row=new QHBoxLayout;
    row->addWidget(caption(ui::tr("RGB-Farbe","RGB color"),"plain"));
    hex=new QLineEdit(QString::fromLatin1(colors.front()).toUpper());
    hex->setObjectName("oasisRgb");
    hex->setAccessibleName(ui::tr("RGB-Farbe","RGB color"));
    hex->setValidator(new QRegularExpressionValidator(QRegularExpression("#[0-9A-Fa-f]{6}"),hex));
    hex->setStyleSheet("QLineEdit{padding:7px 12px;border:1px solid #426373;border-radius:7px;font-weight:600}");
    row->addWidget(hex,1);
    colorsLayout->addLayout(row);
    panel->addWidget(options);
    panel->addWidget(caption(ui::tr("Nur die LED wird angesprochen. Die Farbe ist am Gerät zu prüfen.",
                                    "Only lighting is addressed. Check the actual color on the unit.")));
    panel->addStretch();
    last=caption(ui::tr("Noch keine LED-Vorgabe übertragen","No lighting request sent yet"));
    panel->addWidget(last);
    apply=new QPushButton(ui::tr("LED übernehmen …","Apply lighting …"));
    apply->setObjectName("oasisLedApply");
    panel->addWidget(apply);
    layout->addWidget(card,3);
    connect(mode,&QComboBox::currentIndexChanged,this,&Lighting::refresh);
    connect(hex,&QLineEdit::textChanged,this,&Lighting::refresh);
    refresh();
}
void Lighting::refresh() {
    const auto effect=mode->currentData().toString();
    const bool usesColor=effect=="static" || effect=="breathe";
    options->setEnabled(usesColor && unlocked);
    preview->effect=effect;
    preview->led=hex->hasAcceptableInput()?QColor(hex->text()):QColor{};
    preview->update();
    apply->setEnabled(unlocked && maySend && valid());
}
bool Lighting::valid() const {
    const auto effect=mode->currentData().toString();
    return effect=="off" || effect=="colorful" || effect=="breathe-color" ||
        ((effect=="static" || effect=="breathe") && hex->hasAcceptableInput());
}
void Lighting::editable(bool enabled,bool authorized) {
    if (unlocked==enabled && maySend==authorized && mode->isEnabled()==enabled) return;
    unlocked=enabled;
    maySend=authorized;
    mode->setEnabled(enabled);
    refresh();
}
QString Lighting::effectName() const {return mode->currentData().toString();}
QString Lighting::colorCode() const {return hex->text().toUpper();}
void Lighting::restore(const QString &effect,const QString &color) {
    const auto index=mode->findData(effect);
    if (index>=0) mode->setCurrentIndex(index);
    hex->setText(color);
}
void Lighting::onEdit(const std::function<void()> &changed) {
    connect(mode,&QComboBox::currentIndexChanged,this,changed);
    connect(hex,&QLineEdit::textChanged,this,changed);
}
QStringList Lighting::arguments() const {
    const auto effect=mode->currentData().toString();
    const QColor rgb=effect=="static" || effect=="breathe" ?
        QColor(hex->text()):QColor(Qt::black);
    return {effect,QString::number(rgb.red()),QString::number(rgb.green()),QString::number(rgb.blue())};
}
QString Lighting::selection() const {
    const auto effect=mode->currentData().toString();
    return mode->currentText()+((effect=="static" || effect=="breathe")?"  "+hex->text().toUpper():QString{});
}
}
