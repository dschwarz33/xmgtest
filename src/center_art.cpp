#include "center_art.hpp"
#include "language.hpp"
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <cmath>

namespace ktc::center {
namespace {
// All glyphs share a 24-unit view box and round stroke caps.
QByteArray glyph(Icon i) {
    switch (i) {
    case Icon::Dashboard:return "M3 3h7v7H3z M14 3h7v7h-7z M3 14h7v7H3z M14 14h7v7h-7z";
    case Icon::Game:return "M9 6h6C19 4 21 9 22 16Q22 21 18 18L15 15H9L6 18Q2 21 2 16C3 9 5 4 9 6Z M6 11h4m-2 -2v4 M15 12h.2 M18 10h.2";
    case Icon::Pulse:return "M2 12h5l3 -9 4 18 3 -9h5";
    case Icon::Gauge:return "M4 19a10 10 0 1 1 16 0H4Z M12 4v2 M5 7l1.5 1.5 M2 13h2 M20 13h2 M12 14l5-6 M13 14a1 1 0 1 1-2 0 1 1 0 1 1 2 0";
    case Icon::Water:return "M12 2C10 6 5 10 5 14a7 7 0 0 0 14 0C19 10 14 6 12 2Z M9 15q0 2 2 2";
    case Icon::Settings:return "M10 2h4l.7 2.7 2.1 1.2 2.7-.7 2 3.5-2 2v2.6l2 2-2 3.5-2.7-.7-2.1 1.2L14 22h-4l-.7-2.7-2.1-1.2-2.7.7-2-3.5 2-2v-2.6l-2-2 2-3.5 2.7.7 2.1-1.2Z M15.5 12a3.5 3.5 0 1 1 -7 0 3.5 3.5 0 1 1 7 0";
    case Icon::Cpu:return "M5 5h14v14H5Z M9 9h6v6H9Z M9 2v3m6 -3v3M9 19v3m6 -3v3M2 9h3m-3 6h3M19 9h3m-3 6h3";
    case Icon::Gpu:return "M2 4v15M2 6h19v11H2M6 17v2h9v-2 M12 11.5a3 3 0 1 1-6 0 3 3 0 1 1 6 0 M16 10h2m-2 3h2";
    case Icon::Memory:return "M2 6h20v11H2v-4q2-1 0-2Z M6 10v3m4-3v3m4-3v3m4-3v3 M5 17v2m4-2v2m6-2v2m4-2v2";
    case Icon::Network:return "M3 8a14 14 0 0 1 18 0 M6 12a9 9 0 0 1 12 0 M9 16a5 5 0 0 1 6 0 M12 20h.1";
    case Icon::Drive:return "M2 14l3-9h14l3 9v5H2Z M2 13h20M6 16h.1M10 16h.1";
    case Icon::Usb:return "M12 19V3m-2 2 2-3 2 3M12 16l-5-3v-3m5 3 5-3V8 M14 20a2 2 0 1 1-4 0 2 2 0 1 1 4 0 M8 9a1 1 0 1 1-2 0 1 1 0 1 1 2 0 M16 6h2v2h-2Z";
    case Icon::Arrow:return "M4 12h16m-6-6 6 6-6 6";
    case Icon::Mount:return "M12 3v11m-5-5 5 5 5-5 M3 14v5a2 2 0 0 0 2 2h14a2 2 0 0 0 2-2v-5";
    case Icon::Eject:return "M12 4 3 14h18Z M3 18h18v2H3Z";
    case Icon::Refresh:return "M20 11a8 8 0 1 0-2 7M20 5v6h-6";
    case Icon::App:return "M3 4h18v16H3Z M3 9h18M7 6.5h.2";
    case Icon::Programs:return "M3 4h18v16H3Z M7 15v-3m5 3V8m5 7v-5";
    case Icon::Search:return "M17 10a7 7 0 1 1-14 0 7 7 0 1 1 14 0 M15 15l6 6";
    case Icon::Download:return "M12 3v12M7 10l5 5 5-5M4 16v4h16v-4";
    case Icon::Upload:return "M12 15V3M7 8l5-5 5 5M4 16v4h16v-4";
    case Icon::Laptop:return "M4 17V5h16v12M2 17h20l-1 2H3Z";
    case Icon::Power:return "M14 2 4 14h7l-1 8 10-12h-7Z";
    case Icon::Fan:return "M14 12a2 2 0 1 1-4 0 2 2 0 1 1 4 0 M10 10Q5 1 13 2q6 1 0 8M14 11Q24 10 20 17q-4 5-7-3M11 14Q6 24 3 16q-2-6 7-4";
    case Icon::Record:return "M21 12a9 9 0 1 1-18 0 9 9 0 1 1 18 0M15 12a3 3 0 1 1-6 0 3 3 0 1 1 6 0";
    case Icon::Folder:return "M2 5h8l2 2h10v12H2Z M3 11h18";
    case Icon::Chart:return "M3 4v16h18 M6 14l5-6 4 5 5-7";
    }
    return {};
}
}
QIcon icon(Icon shape,const QColor &color) {
    const auto svg=QByteArray("<svg xmlns='http://www.w3.org/2000/svg' width='72' height='72' viewBox='0 0 24 24'>"
        "<path fill='none' stroke-linecap='round' stroke-linejoin='round' stroke-width='1.8' stroke='")+
        color.name().toLatin1()+"' d='"+glyph(shape)+"'/></svg>";
    QPixmap pix;
    pix.loadFromData(svg,"SVG");
    return QIcon(pix);
}
QLabel *label(const QString &text,const char *role) {
    auto *field=new QLabel;
    field->setObjectName(role);
    field->setTextFormat(Qt::PlainText);
    field->setText(text);
    return field;
}
QLabel *symbol(Icon shape,const QColor &color,int size) {
    auto *field=label({});
    field->setFixedSize(size,size);
    field->setPixmap(icon(shape,color).pixmap(QSize(size,size),field->devicePixelRatioF()));
    return field;
}

Banner::Banner(QWidget *parent):QWidget(parent),controller_(":/assets/gamepad.svg") {
    setFixedHeight(110);
    auto *line=new QHBoxLayout(this);
    line->setContentsMargins(23,14,24,14);
    auto *copy=new QVBoxLayout;
    copy->setSpacing(6);
    auto *top=new QHBoxLayout;
    top->setSpacing(12);
    top->addWidget(label(ui::tr("Gamer Modus","Gamer Mode"),"hero"));
    top->addWidget(badge_=label({},"badge"));
    top->addStretch();
    copy->addLayout(top);
    detail_=label({},"heroDetail");
    detail_->setWordWrap(true);
    copy->addWidget(detail_);
    copy->setAlignment(Qt::AlignVCenter);
    line->addLayout(copy,1);
    line->addSpacing(174);
    auto *go=new QPushButton(ui::tr("Einrichten  ","Configure  "));
    go->setObjectName("configure");
    go->setLayoutDirection(Qt::RightToLeft);
    go->setIcon(icon(Icon::Arrow,QColor("#09231e")));
    go->setCursor(Qt::PointingHandCursor);
    line->addWidget(go);
    connect(go,&QPushButton::clicked,this,[this]{if (open) open();});
    status(ui::tr("Aus","Off"),ui::tr("Kühlung, Energie und Netzwerk","Cooling, power and network"),false);
}
void Banner::status(const QString &status,const QString &detail,bool active) {
    if (badge_->text()!=status || badge_->property("lit").toBool()!=active) {
        badge_->setProperty("lit",active);
        badge_->setText(status);
        badge_->setStyleSheet(active?"background:#66f3bd; color:#0a2b23":"background:#28433f;color:#c5e0d9");
    }
    detail_->setText(detail);
}
void Banner::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    QPainterPath frame;
    frame.addRoundedRect(QRectF(rect()).adjusted(.5,.5,-.5,-.5),15,15);
    QLinearGradient base(0,0,width(),height());
    base.setColorAt(0,QColor("#142d2b"));base.setColorAt(.42,QColor("#132825"));
    base.setColorAt(.74,QColor("#165044"));base.setColorAt(1,QColor("#13352f"));
    p.fillPath(frame,base);
    p.setClipPath(frame);
    const double center=width()-256;
    QRadialGradient glow(center,40,161);
    glow.setColorAt(0,QColor(75,255,177,106));glow.setColorAt(1,QColor(75,255,177,0));
    p.fillPath(frame,glow);
    QLinearGradient lines(center-405,0,width(),0);
    lines.setColorAt(0,QColor(91,255,200,0));lines.setColorAt(.52,QColor(105,255,197,105));
    lines.setColorAt(.77,QColor(99,250,176,49));lines.setColorAt(1,QColor(85,255,176,12));
    p.setPen(QPen(QBrush(lines),.85));
    for (int i=0;i<24;++i) {
        QPainterPath wave;
        wave.moveTo(center-420,85+i*3);
        wave.cubicTo(center-225,-70+i*5,center-175,175+i*3,center-48,57+i*2);
        wave.cubicTo(center+65,-43+i*2,center+157,132-i*3,width()+20,45-i*4);
        p.drawPath(wave);
    }
    if (width()>600) {
        p.save();
        p.translate(center,54);
        p.drawPixmap(QRect(-82,-48,164,97),controller_);
        p.restore();
    }
    p.setPen(QPen(QColor("#295348"),1));
    p.drawPath(frame);
}
}
