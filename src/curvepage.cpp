#include "quality.hpp"
#include "curvepage.hpp"
#include "../driver/xne16a25.h"
#include "center_art.hpp"
#include "curve_autosave.h"
#include "language.hpp"
#include "powercurve_limits.h"
#include <QPointer>
#include "autostart.hpp"
#include <QButtonGroup>
#include <QCheckBox>
#include <QFrame>
#include <QComboBox>
#include "modes.hpp"
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <algorithm>
#include <functional>
#include <utility>

namespace ktc {
namespace {
constexpr int firstChannel=0,secondChannel=1;
QString quietDriverHint() {return ui::tr("„Leise“ ist als Vorschau verfügbar. Zur Steuerung ist Treiber ab 0.3.5 mit Rückgabesicherung erforderlich.","Quiet preview only. Control requires driver 0.3.5 or later with handback protection.");}
constexpr size_t undoLimit=32;
const QColor primary("#58e0c0"),secondary("#89bdff"),muted("#aac2cf");
const QColor accent("#ffb573"),grid("#2b434f");
constexpr auto ownerStyle=
    "QPushButton:checked {background:#58e0c0;color:#10252c;border-color:#58e0c0;}"
    "QPushButton:disabled:checked {background:#365059;color:#e7f0f4;}";
QLabel *label(const QString &content,const char *role="sub") {
    auto *result=new QLabel(content);
    result->setTextFormat(Qt::PlainText);
    result->setObjectName(role);
    return result;
}
QVBoxLayout *panel(QVBoxLayout *parent,int stretch=0) {
    auto *frame=new QFrame;
    frame->setObjectName("box");
    auto *column=new QVBoxLayout(frame);
    column->setContentsMargins(16,12,16,12);
    column->setSpacing(8);
    parent->addWidget(frame,stretch);
    return column;
}
QString powerNotice(const curve::Curve &config) {
    return config.predictive ? ui::tr("Bei hoher CPU- und GPU-Leistung dürfen die Lüfter früher hochdrehen. ","High combined CPU and GPU power may speed up the fans earlier. ") : QString{};
}
QString fanState(const std::optional<curve::Duty> &target,int row,const QJsonObject &reading,bool running) {
    // The preview does not include spin-up, hysteresis, slew limits or power
    // assist. Never substitute it for confirmed PWM or infer RPM from it.
    const auto channel=QString::number(row+1);
    const auto key=QStringLiteral(KTC_DRIVER " fan")+channel;
    const auto rpm=reading["fans"].toObject().value(key).toInt(-1);
    QString speed;
    if (rpm>=0 && rpm<=KTC_MAX_RPM) speed=QString::number(rpm)+ui::tr(" U/min"," rpm");
    else {
        const auto state=reading["quality"]["fans."+key]["state"];
        if (state=="stale") speed=ui::tr("Drehzahl veraltet","Speed outdated");
        else if (state=="error" || rpm>KTC_MAX_RPM) speed=ui::tr("Drehzahl ungültig","Invalid speed");
        else speed=ui::tr("Drehzahl fehlt","Speed unavailable");
    }
    QString duty;
    if (running) {
        const auto applied=reading["fan_readback"+channel+"_pct"].toInt(-1);
        const bool valid=reading["fan_mode"]=="program" && reading["fan_errno"]==0 &&
                         applied>=0 && applied<=curve::maxDuty;
        duty=valid?ui::tr("Bestätigt %1 %","Confirmed %1 %").arg(applied):
                   ui::tr("Vorgabe unbestätigt","Target unconfirmed");
    } else if (target) {
        duty=ui::tr("Kurve %1 %","Curve %1 %").arg(row==firstChannel?target->fan1:target->fan2);
    }
    const auto line=ui::tr("Lüfter %1   %2","Fan %1   %2").arg(channel,speed);
    return duty.isEmpty()?line:line+"   ·   "+duty;
}
}

class CurvePlot final : public QWidget {
public:
    explicit CurvePlot(QWidget *parent):QWidget(parent) {
        setMinimumHeight(206);
        setObjectName("curvePlot");
        setMouseTracking(true);
        setFocusPolicy(Qt::ClickFocus);
        setAccessibleName(ui::tr("Lüftervorgaben in Prozent über der höheren Temperatur von CPU und GPU","Fan targets in percent versus the hotter of CPU and GPU"));
        setToolTip(ui::tr("Punkte des ausgewählten Lüfters senkrecht ziehen. Beim Abkühlen sinkt die Vorgabe verzögert.","Drag points vertically for the selected fan. Speed decreases gradually when cooling."));
    }
    void showCurve(const curve::Curve &config,std::optional<double> hotter,int row) {
        if (row!=selected || config.layout!=values.layout) resetPointer();
        if (config==values && hotter==current && row==selected) return;
        selected=row;
        values=config;
        current=hotter;
        update();
    }
    std::function<void()> beginEdit;
    std::function<void(size_t,int)> movePoint;
    curve::Curve beforeEdit() const { return drag ? drag->before : values; }

private:
    static constexpr int lowC=35,highC=100,step=10;
    static constexpr double left=53,pad=15,footer=27,axisLabelWidth=46;
    static constexpr double hitRadius=12,handleRadius=6;
    struct Drag {
        size_t index;
        double startY;
        curve::Curve before;
    };
    std::optional<Drag> drag;
    std::optional<size_t> hover;
    int selected=firstChannel;
    curve::Curve values=curve::gaming();
    std::optional<double> current;

    double right() const { return width()-axisLabelWidth/2-pad; }
    double bottom() const { return height()-footer; }
    double x(double t) const { return left+(t-lowC)*(right()-left)/(highC-lowC); }
    int lowDuty() const { return curve::minimumAt(values,0); }
    int dutySpan() const { return curve::maxDuty-lowDuty(); }
    double y(double pct) const { return bottom()-(pct-lowDuty())*(bottom()-pad)/dutySpan(); }
    const curve::Points &pointsOf(const curve::Curve &config) const {
        return selected==firstChannel ? config.fan1 : config.fan2;
    }
    QPointF position(size_t i) const { return {x(curve::anchors(values)[i]),y(pointsOf(values)[i])}; }
    std::optional<size_t> hit(QPointF pos) const {
        // The final full-speed point is never editable.
        for (size_t i=0;i+1<curve::anchors(values).size();++i)
            if (QLineF(position(i),pos).length()<=hitRadius) return i;
        return {};
    }
    void resetPointer() {
        drag.reset();
        hover.reset();
        unsetCursor();
        update();
    }
    bool event(QEvent *event) override {
        switch (event->type()) {
        case QEvent::EnabledChange:
        case QEvent::Hide:
        case QEvent::WindowDeactivate:
        case QEvent::UngrabMouse:
            resetPointer();
            break;
        case QEvent::Leave:
            if (!drag) resetPointer();
            break;
        default: break;
        }
        return QWidget::event(event);
    }
    void mousePressEvent(QMouseEvent *event) override {
        if (!isEnabled() || event->button()!=Qt::LeftButton || drag) return;
        hover=hit(event->position());
        if (!hover) return;
        const Drag candidate{*hover,event->position().y(),values};
        const auto channel=selected;
        const QPointer<CurvePlot> guard(this);
        if (const auto notify=beginEdit) notify();
        // A synchronous login withdrawal can disable or replace the editor.
        if (!guard || !isEnabled() || drag || hover!=candidate.index ||
            selected!=channel || values!=candidate.before) return;
        drag=candidate;
        setCursor(Qt::SizeVerCursor);
        update();
    }
    void dragTo(double pointerY) {
        if (!drag || !isEnabled() || !movePoint || bottom()<=pad) return;
        const auto index=drag->index;
        const auto initial=pointsOf(drag->before)[index];
        const auto delta=(drag->startY-pointerY)*dutySpan()/(bottom()-pad);
        movePoint(index,qRound(std::clamp(initial+delta,double(lowDuty()),double(curve::maxDuty))));
    }
    void mouseMoveEvent(QMouseEvent *event) override {
        if (drag) {
            if (event->buttons().testFlag(Qt::LeftButton)) dragTo(event->position().y());
            else resetPointer();
            return;
        }
        const auto next=hit(event->position());
        if (next==hover) return;
        hover=next;
        if (hover) setCursor(Qt::SizeVerCursor);
        else unsetCursor();
        update();
    }
    void mouseReleaseEvent(QMouseEvent *event) override {
        if (!drag || event->button()!=Qt::LeftButton) return;
        const QPointer<CurvePlot> guard(this);
        dragTo(event->position().y());
        if (guard) resetPointer();
    }
    void paintEvent(QPaintEvent *) override {
        if (right()<=left || bottom()<=pad) return;
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        auto face=font();
        face.setPixelSize(12);
        p.setFont(face);
        const auto temps=curve::anchors(values);
        p.fillRect(QRectF(left,pad,right()-left,bottom()-pad),QColor("#111820"));
        p.fillRect(QRectF(x(temps.back()),pad,right()-x(temps.back()),bottom()-pad),QColor("#31262a"));
        constexpr int labelSpacing=3;
        const bool compact=y(lowDuty())-y(lowDuty()+step)<p.fontMetrics().capHeight()+labelSpacing;
        for (int pct=lowDuty();pct<=curve::maxDuty;pct+=step) {
            p.setPen(grid);
            p.drawLine(QPointF(left,y(pct)),QPointF(right(),y(pct)));
            if (compact && pct!=lowDuty() &&
                ((curve::maxDuty-pct)%(2*step)!=0 || pct==lowDuty()+step)) continue;
            p.setPen(muted);
            p.drawText(QRectF(0,y(pct)-10,left-9,20),Qt::AlignRight|Qt::AlignVCenter,
                       QString("%1 %").arg(pct));
        }
        const auto tick=[&](int temp) {
            p.setPen(grid);
            p.drawLine(QPointF(x(temp),pad),QPointF(x(temp),bottom()));
            p.setPen(muted);
            p.drawText(QRectF(x(temp)-axisLabelWidth/2,bottom()+3,axisLabelWidth,footer-5),
                       Qt::AlignCenter,QString("%1 °C").arg(temp));
        };
        tick(lowC);
        for (auto t:temps) tick(t);
        tick(highC);
        p.setPen(QPen(QColor("#748697"),1.4));
        p.drawLine(QPointF(left,pad),QPointF(left,bottom()));
        p.drawLine(QPointF(left,bottom()),QPointF(right(),bottom()));

        // Solid and dashed strokes keep both channels visible when they coincide.
        const auto draw=[&](const curve::Points &points,const QColor &color,bool dashed) {
            QPainterPath path;
            path.moveTo(left,y(points.front()));
            for (size_t i=0;i<temps.size();++i) path.lineTo(x(temps[i]),y(points[i]));
            path.lineTo(right(),y(points[temps.size()-1]));
            if (&points==&pointsOf(values)) {
                auto area=path;
                area.lineTo(right(),bottom());
                area.lineTo(left,bottom());
                QLinearGradient fill(0,pad,0,bottom());
                auto tone=color;
                tone.setAlpha(52);
                fill.setColorAt(0,tone);
                tone.setAlpha(4);
                fill.setColorAt(1,tone);
                p.fillPath(area,fill);
            }
            p.setPen(QPen(color,dashed?2.:3.,dashed?Qt::DashLine:Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
            p.setBrush(Qt::NoBrush);
            p.drawPath(path);
            const double radius=dashed?2.6:4.5;
            p.setPen(Qt::NoPen);
            p.setBrush(color);
            for (size_t i=0;i<temps.size();++i)
                p.drawEllipse(QPointF(x(temps[i]),y(points[i])),radius,radius);
        };
        draw(values.fan1,primary,false);
        draw(values.fan2,secondary,true);
        if (current) {
            const auto liveX=x(std::clamp(*current,double(lowC),double(highC)));
            p.setPen(QPen(accent,1.5));
            p.drawLine(QPointF(liveX,pad),QPointF(liveX,bottom()));
            if (const auto target=curve::preview(values,*current,*current)) {
                p.setBrush(Qt::NoBrush);
                for (int duty:{target->fan1,target->fan2})
                    p.drawEllipse(QPointF(liveX,y(duty)),handleRadius,handleRadius);
            }
        }
        if (!isEnabled()) return;
        const auto color=selected==firstChannel ? primary : secondary;
        p.setPen(QPen(color,2));
        p.setBrush(QColor("#152935"));
        for (size_t i=0;i+1<temps.size();++i) {
            const double r=hover==i ? handleRadius+2 : handleRadius;
            p.drawEllipse(position(i),r,r);
        }
        if (!hover) return;
        const auto index=*hover;
        const auto tip=QString("%1 °C   ·   %2 %").arg(temps[index]).arg(pointsOf(values)[index]);
        const auto center=position(index);
        const auto size=p.fontMetrics().size(Qt::TextSingleLine,tip)+QSize(20,8);
        const auto above=center.y()-size.height()-hitRadius;
        const auto top=above>=0 ? above : center.y()+hitRadius;
        const QRectF badge(center.x()-size.width()/2.,top,size.width(),size.height());
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        p.drawRoundedRect(badge,5,5);
        p.setPen(QColor("#10252c"));
        p.drawText(badge,Qt::AlignCenter,tip);
    }
};

CurvePage::~CurvePage()=default;

CurvePage::CurvePage(QWidget *parent,bool forLogin):QWidget(parent) {
    auto *page=new QVBoxLayout(this);
    page->setContentsMargins(0,0,0,0);
    page->setSpacing(12);
    auto *mode=panel(page);
    auto *top=new QHBoxLayout;
    top->addWidget(label(ui::tr("Lüftersteuerung","Fan control"),"heading"));
    top->addStretch();
    mainboard=new QPushButton(ui::tr("Mainboard","Firmware"));
    program=new QPushButton(ui::tr("Programm starten …","Start application control …"));
    mainboard->setObjectName("boardMode");
    program->setObjectName("programMode");
    for (auto *button:{mainboard,program}) {
        button->setCheckable(true);
        button->setStyleSheet(ownerStyle);
        button->setMinimumWidth(130);
        top->addWidget(button);
    }
    mode->addLayout(top);
    mode->addWidget(status=label({},"notice"));
    status->setWordWrap(true);
    mode->addWidget(limits=label({}));
    limits->setObjectName("curveLimits");
    loginGroup=new QWidget;
    auto *loginRow=new QVBoxLayout(loginGroup);
    loginRow->setContentsMargins(0,0,0,0);
    loginRow->addWidget(login=new QCheckBox(ui::tr("Lüfter bei Anmeldung übernehmen","Take control of fans at login")));
    login->setObjectName("loginFans");
    loginRow->addSpacing(8);
    loginRow->addWidget(loginNote=label({}),1);
    loginNote->setWordWrap(true);
    mode->addWidget(loginGroup);
    connect(login,&QCheckBox::pressed,this,&CurvePage::cancelLogin);
    connect(login,&QCheckBox::clicked,this,&CurvePage::changeLogin);
    auto *body=panel(page,1);
    auto *title=new QHBoxLayout;
    title->addWidget(label(ui::tr("Lüfterkurve","Fan curve"),"heading"));
    title->addStretch();
    title->addWidget(live=label({}));
    auto *feedback=new QHBoxLayout;
    feedback->addWidget(first=label({}),1);
    feedback->addWidget(second=label({}),1);
    first->setObjectName("curveFan1Feedback");
    second->setObjectName("curveFan2Feedback");
    live->setStyleSheet("color:"+accent.name());
    first->setStyleSheet("color:"+primary.name());
    second->setStyleSheet("color:"+secondary.name());
    body->addLayout(title);
    body->addLayout(feedback);
    auto *channelsRow=new QHBoxLayout;
    body->addLayout(channelsRow);
    body->addWidget(plot=new CurvePlot(this),1);
    plot->setFocusPolicy(Qt::StrongFocus);
    for (auto *item:{first,second}) {
        item->setWordWrap(true);
        item->setToolTip(ui::tr("Die gemessene Drehzahl in U/min kann einer neuen Vorgabe verzögert folgen. Bei Programmsteuerung siehst du die bestätigte Vorgabe, beim Mainboard die Kurvenvorschau.",
                                "Measured RPM may lag a new target. Application control shows the confirmed duty. Under firmware control the curve is a preview."));
    }

    editor=new QWidget;
    editor->setStyleSheet("QWidget#curveEditor {background:transparent;}");
    editor->setObjectName("curveEditor");
    body->addWidget(editor);
    auto *layout=new QVBoxLayout(editor);
    layout->setContentsMargins(0,0,0,0);
    layout->setSpacing(10);
    auto *options=new QHBoxLayout;
    predictive=new QCheckBox(ui::tr("Bei hoher CPU- und GPU-Leistung früher kühlen","Cool earlier at high CPU and GPU power"));
    predictive->setObjectName("predictiveCooling");
    predictive->setToolTip(QString(ui::tr("Über %1 W für CPU und GPU zusammen erhöht das Programm die Kurve um bis zu %2 Prozentpunkte. Zwei Messungen müssen die Last bestätigen. Ohne gültige Wattwerte gilt die Temperaturkurve. Das Absenken bleibt begrenzt.","Above %1 W for CPU and GPU combined the app adds up to %2 percentage points after two readings. Without valid power data the temperature curve applies. Speed decreases gradually."))
                           .arg(curve::power_limits::onsetW).arg(curve::power_limits::maxPoints));
    options->addWidget(predictive);
    powerReadings=label({});
    powerReadings->setObjectName("curvePower");
    powerReadings->setAlignment(Qt::AlignRight|Qt::AlignVCenter);
    powerReadings->setWordWrap(true);
    options->addWidget(powerReadings,1);
    layout->addLayout(options);
    connect(predictive,&QCheckBox::pressed,this,&CurvePage::cancelLogin);
    connect(predictive,&QCheckBox::clicked,this,[this](bool enabled) {
        auto next=draft;
        next.predictive=enabled;
        edit(next,enabled ? ui::tr("Entwurf   ·   Das Programm berücksichtigt auch die Leistung in Watt.","Draft   ·   Power readings are taken into account.")
                          : ui::tr("Entwurf   ·   Das Programm folgt der Temperaturkurve.","Draft   ·   Following the temperature curve."));
    });

    auto *group=new QButtonGroup(editor);
    for (int row:{firstChannel,secondChannel}) {
        const auto name=QString(ui::tr("Lüfter %1","Fan %1")).arg(row+1);
        auto *channel=channels[row]=new QPushButton(name);
        channel->setCheckable(true);
        channel->setObjectName(QString("selectFan%1").arg(row+1));
        channel->setToolTip(name+ui::tr(" im Diagramm bearbeiten"," in chart"));
        const auto color=row==firstChannel ? primary : secondary;
        channel->setIcon(center::icon(center::Icon::Fan,color));
        channel->setIconSize(QSize(21,21));
        channel->setStyleSheet(QString(
            "QPushButton {text-align:left;padding:7px 17px;font-size:15px;color:%1;border:1px solid #394451;}"
            "QPushButton:hover {border-color:%1;}"
            "QPushButton:checked {background:%2;border:1px solid %1;}")
            .arg(color.name(),row==firstChannel?"#173c36":"#20354e"));
        channel->setMinimumWidth(132);
        group->addButton(channel,row);
        channelsRow->addWidget(channel);
    }
    plot->beginEdit=[this]{emit cancelLogin();};
    plot->movePoint=[this](size_t index,int value) {
        const auto temps=curve::anchors(draft);
        if (locked() || index+1>=temps.size()) return;
        auto next=draft;
        auto &points=selected==firstChannel ? next.fan1 : next.fan2;
        const int minimum=curve::minimumAt(draft,index);
        const int low=index ? std::max(points[index-1],minimum) : minimum;
        points[index]=std::clamp(value,low,points[index+1]);
        if (next!=draft)
            edit(next,QString(ui::tr("Lüfter %1 bei %2 °C auf %3 % gesetzt.","Fan %1 set to %3 % at %2 °C."))
                 .arg(selected+1).arg(temps[index]).arg(points[index]));
    };
    connect(group,&QButtonGroup::idClicked,this,&CurvePage::selectFan);

    auto *actions=new QHBoxLayout;
    layout->addLayout(actions);
    auto *quiet=new QPushButton(ui::tr("Leise","Quiet"));
    quiet->setToolTip(ui::tr("Neun Temperaturpunkte ab 40 °C. Nur die Vorschau wird geladen.","Nine temperature points from 40 °C. Preview only."));
    auto *gaming=new QPushButton("Gaming");
    auto *early=new QPushButton(ui::tr("Früh kühlen","Early cooling"));
    restoreDraft=new QPushButton(ui::tr("Entwurf öffnen","Open draft"));
    restoreDraft->setObjectName("curveOpenDraft");
    restoreDraft->hide();
    auto *save=new QPushButton(ui::tr("Als Basis übernehmen","Use as base"));
    save->setObjectName("curvePublish");
    save->setToolTip(ui::tr("Verwendet diese Kurve für ktc fans run und die nächste Freigabe. Eine abweichende Anmeldefreigabe wird aufgehoben.",
                            "Use this curve for ktc fans run and future approval. This revokes a different login approval."));
    actions->addWidget(quiet);
    actions->addWidget(gaming);
    actions->addWidget(early);
    channelsRow->addWidget(copy=new QPushButton);
    copy->setObjectName("copyCurve");
    channelsRow->addWidget(undo=new QPushButton(ui::tr("Rückgängig","Undo")));
    undo->setObjectName("undoCurve");
    actions->addStretch();
    actions->addWidget(restoreDraft);
    actions->addWidget(save);
    channelsRow->addStretch();
    channelsRow->addWidget(label(ui::tr("Drehzahlvorgabe (%)   /   Temperatur (°C)","Target (%)   /   Temperature (°C)")));
    auto *presets=new QHBoxLayout;
    profiles=new QComboBox;
    profiles->setObjectName("coolingProfiles");
    profiles->setAccessibleName(ui::tr("Kühlprofil","Cooling profile"));
    profiles->addItem(ui::tr("Neues Profil","New profile"));
    if (const auto config=modes::load()) profiles->addItems(config->curves.keys());
    auto *name=new QLineEdit;
    name->setObjectName("coolingName");
    name->setMaxLength(apps::maxTitle);
    name->setPlaceholderText(ui::tr("Profilname","Profile name"));
    auto *store=new QPushButton(ui::tr("Kühlprofil speichern","Save cooling profile"));
    store->setObjectName("saveCooling");
    presets->addWidget(profiles,1);
    presets->addWidget(name,2);
    presets->addWidget(store);
    layout->addLayout(presets);
    connect(profiles,&QComboBox::activated,this,[this,name](int index){
        if (locked()) return;
        if (!index) {name->clear();return;}
        const auto config=modes::load();
        const auto key=profiles->currentText();
        if (!config || !config->curves.contains(key)) return;
        name->setText(key);
        edit(config->curves.value(key),ui::tr("Kühlprofil im Entwurf geöffnet.","Cooling profile opened as a draft."));
    });
    connect(store,&QPushButton::clicked,this,[this,name]{
        const auto before=modes::load();
        if (locked() || !before) return;
        if (before->automatic) {
            editMessage->setText(ui::tr("Zuerst die Modusautomatik ausschalten.","Turn off automatic switching first."));
            return;
        }
        const auto key=name->text().trimmed();
        if (!modes::validName(key)) {
            editMessage->setText(ui::tr("Bitte einen Profilnamen eingeben.","Enter a profile name."));
            return;
        }
        const auto snapshot=draft;
        if (before->curves.contains(key) && before->curves.value(key)!=snapshot &&
            QMessageBox::question(this,ui::tr("Kühlprofil","Cooling profile"),
                ui::tr("Vorhandenes Kühlprofil ersetzen?","Replace existing cooling profile?"),
                QMessageBox::Yes|QMessageBox::Cancel,QMessageBox::Cancel)!=QMessageBox::Yes) return;
        if (locked() || snapshot!=draft || key!=name->text().trimmed()) return;
        auto next=*before;
        next.curves[key]=snapshot;
        if (!modes::save(*before,next)) {
            editMessage->setText(ui::tr("Profil konnte nicht gespeichert werden.","Could not save profile."));
            return;
        }
        if (!before->curves.contains(key)) profiles->addItem(key);
        profiles->setCurrentIndex(profiles->findText(key,Qt::MatchExactly|Qt::MatchCaseSensitive));
        editMessage->setText(ui::tr("Gespeichert. In der Modusübersicht auswählbar.","Saved. Choose it on the mode overview."));
    });
    connect(copy,&QPushButton::clicked,this,[this] {
        auto next=draft;
        if (selected==firstChannel) next.fan2=next.fan1;
        else next.fan1=next.fan2;
        edit(next,ui::tr("Entwurf   ·   Beide Lüfter haben jetzt die gleiche Kurve.","Draft   ·   Both fans now use the same curve."));
    });
    connect(undo,&QPushButton::clicked,this,[this] {
        if (history.empty() || locked()) return;
        const auto previous=history.back();
        // edit() consumes the history entry only after cancellation succeeds.
        edit(previous,ui::tr("Letzte Änderung im Entwurf rückgängig gemacht.","Last change to the draft undone."),false);
    });
    connect(quiet,&QPushButton::clicked,this,[this]{
        applyPreset(curve::quiet(),ui::tr("Vorlage Leise ausgewählt. Kurze Temperaturspitzen im kühlen Bereich werden geglättet.","Quiet preset selected. Brief low-temperature peaks are smoothed."));
    });
    connect(gaming,&QPushButton::clicked,this,[this]{ applyPreset(curve::gaming(),ui::tr("Vorlage Gaming ausgewählt.","Gaming preset selected.")); });
    connect(early,&QPushButton::clicked,this,[this]{ applyPreset(curve::early(),ui::tr("Vorlage Früh kühlen ausgewählt.","Early cooling preset selected.")); });
    connect(restoreDraft,&QPushButton::clicked,this,[this] {
        if (locked() || !retainedDraft) return;
        const auto snapshot=*retainedDraft;
        edit(snapshot,ui::tr("Lokaler Entwurf geöffnet.","Local draft opened."));
    });
    connect(save,&QPushButton::clicked,this,&CurvePage::saveCurve);
    auto *notes=new QHBoxLayout;
    body->addLayout(notes);
    notes->addWidget(editMessage=label({}),1);
    editMessage->setWordWrap(true);
    auto *notice=label({},"curveSaveStatus");
    notice->setWordWrap(true);
    notice->setToolTip(ui::tr("Der lokale Entwurf ändert weder die Anmeldefreigabe noch die Basis für die Konsole.",
                              "The local draft leaves login approval and the console base unchanged."));
    notes->addWidget(notice);

    for (auto *item:{mainboard,program,quiet,gaming,early,copy,undo,restoreDraft,save})
        connect(item,&QPushButton::pressed,this,&CurvePage::cancelLogin);
    connect(mainboard,&QPushButton::clicked,this,[this]{
        emit manualHandback();
        request(false);
        refresh();
    });
    connect(program,&QPushButton::clicked,this,[this]{request(true);});
    expiry.setSingleShot(true);
    expiry.setTimerType(Qt::PreciseTimer);
    connect(&expiry,&QTimer::timeout,this,&CurvePage::refresh);
    // Ownership and replies must expire even when samples stop or this page is hidden.
    ownerExpiry.setSingleShot(true);
    ownerExpiry.setTimerType(Qt::PreciseTimer);
    connect(&ownerExpiry,&QTimer::timeout,this,&CurvePage::refresh);
    selectFan(firstChannel);
    load(forLogin,notice);
    history.clear();
    undo->setEnabled(false);
}

void CurvePage::selectFan(int row) {
    selected=row;
    channels[selected]->setChecked(true);
    copy->setText(selected==firstChannel ? ui::tr("Auf Lüfter 2 kopieren","Copy to fan 2") : ui::tr("Auf Lüfter 1 kopieren","Copy to fan 1"));
    refresh();
}
void CurvePage::applyPreset(curve::Curve next,const QString &message) {
    next.predictive=draft.predictive;
    edit(next,message);
}
void CurvePage::load(bool forLogin,QLabel *notice) {
    syncLogin();
    autosave=std::make_unique<curve_draft::Autosave<curve::Curve>>(
        curve_draft::notebookFile,notice,saved.value_or(curve::gaming()),curve::toJson,curve::fromJson);
    const auto &local=autosave->initial();
    // An unapproved GUI draft cannot replace the exact login curve. Retain
    // it for later manual editing without changing either file on startup.
    if (forLogin && saved && permission["enabled"]==true &&
        permission["curve"]==curve::toJson(*saved) && *saved!=local) {
        retainedDraft=local;
        restoreDraft->show();
    }
    draft=retainedDraft ? *saved : local;
    updateAnchors();
    edit(draft,retainedDraft ?
        ui::tr("Freigegebene Anmeldekurve. Änderungen ersetzen den separaten Entwurf.",
               "Approved login curve. Editing will replace the separate draft.") :
        ui::tr("Änderungen bleiben im Entwurf. Die Basis gilt für Anmeldung und Konsole.",
               "Edits stay in the draft. The base is used for login and the console."));
}
void CurvePage::saveCurve() {
    if (locked()) return;
    QString error;
    // loadSaved() reports both a missing and a corrupt file as empty.
    // Only the former permits creating the initial base.
    if (curve::loadSaved(error)!=saved || (!saved && !curve::load(error))) {
        syncLogin();
        editMessage->setText(ui::tr("Basis verändert oder nicht lesbar. Bitte vor der Übernahme prüfen.",
                                    "Base changed or unreadable. Check before applying."));
        return;
    }
    const bool success=saveEditedCurve(draft,error);
    syncLogin();
    editMessage->setText(success && saved==draft ? ui::tr("Basis für Anmeldung und Konsole übernommen.","Base applied for login and console.") :
        (success ? ui::tr("Gespeicherte Kurve konnte nicht bestätigt werden.","Saved curve could not be verified.") : ui::tr("Kurve nicht gespeichert. ","Could not save curve. ")+error));
}
void CurvePage::syncLogin() {
    startup=autostart();
    permission=loginFans();
    QString error;
    saved=curve::loadSaved(error);
    updateLogin();
}
bool CurvePage::supported() const {
    return draft.layout!=curve::Layout::Quiet || quietAvailable;
}
bool CurvePage::canAuthorize() const {
    return supported() && !locked() && startup["ok"]==true && startup["enabled"]==true &&
        permission["ok"]==true && permission["configured"]==false && saved==draft;
}
void CurvePage::updateLogin() {
    const bool known=permission["ok"]==true && permission["configured"].isBool();
    const bool configured=permission["configured"].toBool();
    const QSignalBlocker block(login);
    login->setTristate(!known);
    login->setCheckState(!known?Qt::PartiallyChecked:configured?Qt::Checked:Qt::Unchecked);
    login->setEnabled(known && !confirming && ((configured && (!pending || pendingLogin)) || canAuthorize()));
    QString note;
    if (!known) note=permission["message"].toString();
    else if (configured && permission["enabled"]!=true)
        note=ui::tr("Freigabe inaktiv. Häkchen entfernen und erneut bestätigen.","Permission inactive. Uncheck and confirm again.");
    else if (!supported()) note=quietDriverHint();
    else if (startup["ok"]!=true) note=startup["message"].toString();
    else if (startup["enabled"]!=true) note=ui::tr("Zuerst den Autostart einschalten.","Enable autostart first.");
    else if (configured && saved!=draft) note=ui::tr("Nur die bisherige Basis ist freigegeben. Eine neue Basis hebt die Freigabe auf.","Only the current base is approved. Changing it revokes permission.");
    else if (configured) note=ui::tr("Freigabe gilt für die nächste Anmeldung. Die laufende Steuerung bleibt unverändert.","Applies at the next login. Current control is unchanged.");
    else if (saved!=draft) note=ui::tr("Unter Kühlung die gewünschte Kurve als Basis übernehmen.","Under Cooling, apply the desired curve as the base first.");
    else if (locked()) note=ui::tr("Zur Freigabe zuerst auf Mainboard wechseln.","Switch to firmware before granting permission.");
    else note=ui::tr("Nur nach Bestätigung. Bis dahin regelt beim Anmelden das Mainboard.","Requires confirmation. Until then firmware controls the fans at login.");
    loginNote->setText(note);
    login->setToolTip(note);
}
void CurvePage::changeLogin(bool enable) {
    syncLogin(); // Restore confirmed state while the dialog is open.
    LoginPermit prompt;
    if (enable) {
        if (!canAuthorize()) return;
        prompt=pinLoginPrompt();
        if (!prompt) {syncLogin();return;}
        const auto choice=draft;
        QMessageBox question(QMessageBox::Warning,ui::tr("Lüfter bei Anmeldung übernehmen","Take control of fans at login"),
            QString(ui::tr("Darf XMG Thermik bei künftigen Anmeldungen beide Lüfter automatisch mit dieser gespeicherten Kurve regeln?\n\n%1Die Programmsteuerung ist experimentell. Zum Start laufen beide Lüfter kurz auf %2 %. Mit Mainboard gibst du die laufende Regelung zurück. Das Häkchen gilt nur für künftige Anmeldungen.","Allow XMG Thermik to control both fans automatically with this saved curve at future logins?\n\n%1Application control is experimental. Both fans briefly run at %2 % on startup. Select Firmware to return control. This checkbox applies only to future logins."))
                .arg(powerNotice(choice)).arg(curve::maxDuty),QMessageBox::Yes|QMessageBox::Cancel,this);
        question.setTextFormat(Qt::PlainText);
        question.setDefaultButton(QMessageBox::Cancel);
        confirming=true;
        refresh();
        const bool agreed=question.exec()==QMessageBox::Yes;
        confirming=false;
        syncLogin();
        refresh();
        if (!agreed || !canAuthorize() || draft!=choice) return;
    } else if (!permission["configured"].toBool() || (pending && !pendingLogin) || confirming) return;
    const auto result=enable ? approveLogin(prompt,curve::toJson(draft)) : loginFans(false);
    syncLogin();
    if (result["ok"]!=true) editMessage->setText(result["message"].toString());
}
bool CurvePage::requestLogin(const curve::Curve &authorized) {
    if (loginSent || !supported() || locked() || active || !firmware || !available || draft!=authorized) return false;
    syncLogin();
    refresh();
    if (!program->isEnabled() || startup["ok"]!=true || startup["enabled"]!=true ||
        permission["ok"]!=true || permission["configured"]!=true || permission["enabled"]!=true ||
        permission["curve"]!=curve::toJson(authorized) || saved!=authorized) return false;
    loginSent=true;
    const auto token=beginRequest(true,true);
    if (pending!=token) return false;
    emit loginRequested(token,observedMs);
    return pending==token;
}
bool CurvePage::startApplication(const curve::Curve &config,quint64 token) {
    refresh();
    if (!token || !curve::valid(config) || application || confirming || pending || awaitingRelease ||
        (config.layout==curve::Layout::Quiet && !quietAvailable)) return false;
    int remaining=freshness.remainingMs();
    const auto reading=quality::liveView(latest,remaining);
    curve::Controller preflight;
    if (!remaining || !preflight.update(config,reading,reading.value("elapsed_ms").toInteger(-1))) return false;
    if (active) {
        if (!overlay || config.layout!=draft.layout || !overlay(nextToken,token,config)) return false;
        application=Application{token,config,true};
        refresh();
        return true;
    }
    if (locked() || !available || !firmware) return false;
    application=Application{token,config,false};
    const auto requestId=beginRequest(true);
    if (pending!=requestId) return false;
    emit requested(true,requestId,observedMs);
    return application && application->token==token;
}
void CurvePage::stopApplication(quint64 token) {
    if (!application || application->token!=token || application->releasing) return;
    if (application->borrowed && overlay && overlay(nextToken,token,std::nullopt)) {
        // The worker may still be finishing the previous sampling interval.
        application->releasing=true;
        refresh();
        return;
    }
    // A pending START can be withdrawn. Never issue a second STOP while a
    // manual withdrawal is already in flight.
    request(false);
}
void CurvePage::curveConfirmed(quint64 owner,quint64 rule,quint64 restored) {
    if (!owner || owner!=currentOwner() || !application || !application->borrowed) return;
    if (!rule && application->releasing && restored==application->token) clearApplication();
    else if (rule==application->token && !application->confirmed) application->confirmed=true;
    else return;
    refresh();
}
void CurvePage::clearApplication() {
    if (!application) return;
    const auto token=application->token;
    application.reset();
    emit applicationEnded(token);
}
void CurvePage::updateAnchors() {
    const auto temps=curve::anchors(draft);
    const bool quiet=draft.layout==curve::Layout::Quiet;
    const auto description=quiet ? ui::tr("Leise   ·   Mindestens %1 %   ·   Ab %2 °C immer %3 %","Quiet   ·   Minimum %1 %   ·   Always %3 % from %2 °C")
                                 : ui::tr("Programmsteuerung   ·   Mindestens %1 %   ·   Ab %2 °C immer %3 %","Application control   ·   Minimum %1 %   ·   Always %3 % from %2 °C");
    limits->setText(QString(description).arg(curve::minimumAt(draft,0)).arg(temps.back()).arg(curve::maxDuty));
}

void CurvePage::openEditor() {
    plot->setFocus();
    refresh();
}
void CurvePage::edit(const curve::Curve &next,const QString &message,bool record) {
    if (locked() || !curve::valid(next)) return;
    if (draft!=next) {
        const auto before=draft;
        const QPointer<CurvePage> guard(this);
        emit cancelLogin();
        if (!guard || locked() || draft!=before) return;
    }
    if (record && draft!=next) {
        // A continuous drag is one undo step, regardless of mouse event rate.
        const auto before=plot->beforeEdit();
        if (history.empty() || history.back()!=before) {
            if (history.size()>=undoLimit) history.pop_front();
            history.push_back(before);
        }
    }
    const bool layoutChanged=draft.layout!=next.layout;
    const bool changed=draft!=next;
    draft=next;
    if (changed) {
        retainedDraft.reset();
        restoreDraft->hide();
        autosave->edit(draft);
    }
    if (layoutChanged) updateAnchors();
    // Returning to the initial position in a single gesture is a no-op.
    if (!history.empty() && history.back()==draft) history.pop_back();
    undo->setEnabled(!history.empty());
    copy->setEnabled(draft.fan1!=draft.fan2);
    editMessage->setText(message);
    refresh();
}
void CurvePage::publishOwner(QString message) {
    if (backendMessage==message) return;
    backendMessage=std::move(message);
    emit ownerChanged(backendMessage);
}
quint64 CurvePage::beginRequest(bool start,bool automatic) {
    // Ownership becomes unknown at the transition, even if the previous
    // confirmation would otherwise still be fresh.
    active=firmware=available=false;
    const bool withdrawingLogin=pendingLogin;
    if (++nextToken==0) ++nextToken;
    const auto token=pending=nextToken;
    awaitingRelease=!start;
    pendingStart=start;
    pendingLogin=automatic;
    mayControl=true;
    observedMs=detail::MonitorGate::bootMs();
    ownerLifetimeMs=curve::maxAgeMs;
    ownerExpiry.start(ownerLifetimeMs);
    ++generation;
    publishOwner(ui::tr("Warte auf Bestätigung vom Treiber …","Waiting for driver confirmation …"));
    refresh();
    if (withdrawingLogin) emit loginResult(false,ui::tr("Rückgabe an das Mainboard angefordert.","Firmware handback requested."));
    return token;
}
void CurvePage::rejectRequest(quint64 token) {
    if (!token || pending!=token) return;
    ownerExpiry.stop();
    ownerLifetimeMs=0;
    awaitingRelease=true;
    ++generation;
    publishOwner(ui::tr("Umschaltung nicht angenommen. Warte auf den aktuellen Lüfterstatus.","Change rejected. Waiting for current fan status."));
    finishRequest();
    clearApplication();
    refresh();
}
void CurvePage::finishRequest() {
    pending=0;
    pendingStart=false;
    if (std::exchange(pendingLogin,false)) emit loginResult(active,backendMessage);
}
void CurvePage::expireBackend() {
    if (!ownerLifetimeMs) return;
    const auto now=detail::MonitorGate::bootMs();
    if (fan_limits::timely(observedMs,now,std::chrono::milliseconds(ownerLifetimeMs))) {
        if (!ownerExpiry.isActive()) ownerExpiry.start(ownerLifetimeMs-int(now-observedMs));
        return;
    }
    // An old notification from the queue must not revive a timed-out request.
    observedMs+=ownerLifetimeMs;
    ownerLifetimeMs=0;
    ownerExpiry.stop();
    firmware=active=available=quietAvailable=false;
    ++generation;
    QString message=ui::tr("Lüftersteuerung unbestätigt. Die Rückmeldung ist ausgeblieben.","Fan control unconfirmed. No feedback received.");
    if (awaitingRelease) message+=ui::tr(" Warte auf eine aktuelle Bestätigung der Rückgabe."," Waiting for confirmation of handback.");
    else if (mayControl) message+=ui::tr(" Mit Mainboard die Rückgabe anfordern."," Select Firmware to return control.");
    publishOwner(std::move(message));
    finishRequest();
}
void CurvePage::setBackend(bool ready,bool running,const QString &message,bool boardConfirmed,
                           bool quietSupported,quint64 reply,qint64 observedBootMs) {
    // A timer can be queued behind the reply, including after system sleep.
    const auto prior=generation;
    expireBackend();
    const auto now=detail::MonitorGate::bootMs();
    const int lifetime=running ? curve::maxAgeMs : quality::maxAgeMs("fan_mode");
    if (pending!=reply || (reply && running && !pendingStart) || observedBootMs<observedMs ||
        !fan_limits::timely(observedBootMs,now,std::chrono::milliseconds(lifetime))) {
        if (prior!=generation) refresh();
        return;
    }
    observedMs=observedBootMs;
    ownerLifetimeMs=lifetime;
    ownerExpiry.start(lifetime-int(now-observedMs));
    const bool mainboardConfirmed=boardConfirmed && !running;
    const bool canStart=ready && mainboardConfirmed;
    if (available!=canStart || active!=running || firmware!=mainboardConfirmed || quietAvailable!=quietSupported)
        ++generation;
    firmware=mainboardConfirmed;
    quietAvailable=quietSupported;
    available=canStart;
    active=running;
    mayControl=active || (mayControl && !firmware);
    if (active || firmware) awaitingRelease=false;
    else if (reply) awaitingRelease=true;
    if (!active && !firmware) publishOwner(ui::tr("Lüftersteuerung unbestätigt. ","Fan control unconfirmed. ")+message);
    else if (message.isEmpty()) publishOwner(active ? ui::tr("Programmsteuerung aktiv.","Application control active.") : ui::tr("Das Mainboard regelt die Lüfter.","Firmware controls the fans."));
    else publishOwner(message);
    finishRequest();
    if (firmware) clearApplication();
    else if (active && application && !application->borrowed) application->confirmed=true;
    if (reply || (isVisible() && !window()->isMinimized())) refresh();
    else if (loginGroup->isVisible() && prior!=generation) updateLogin();
}
void CurvePage::sample(const QJsonObject &reading) {
    latest=reading;
    freshness.receive(reading);
    if (isVisible() && !window()->isMinimized()) refresh();
    else expiry.stop();
}
void CurvePage::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    if (!window()->isMinimized()) refresh();
}
void CurvePage::refresh() {
    expireBackend();
    int remaining=freshness.remainingMs();
    const auto reading=quality::liveView(latest,remaining);
    const auto cpu=reading.value("cpu_c"),gpu=reading.value("gpu_c");
    const bool fresh=remaining>0;
    if (fresh && isVisible() && !window()->isMinimized()) expiry.start(remaining);
    else expiry.stop();
    const auto effective=effectiveConfig();
    const auto target=(fresh && cpu.isDouble() && gpu.isDouble()) ?
        curve::preview(effective,cpu.toDouble(),gpu.toDouble()) : std::nullopt;
    const auto hotter=target ? std::optional(std::max(cpu.toDouble(),gpu.toDouble())) : std::nullopt;
    // Check the same sensor constraints as a first controller sample. The
    // backend independently checks chronology against its own monotonic clock.
    curve::Controller controller;
    const bool ready=fresh && controller.update(effective,reading,reading.value("elapsed_ms").toInteger(-1)).has_value();
    live->setText(hotter ? QString(ui::tr("Aktuell   %1 °C","Current   %1 °C")).arg(*hotter,0,'f',1).replace('.',ui::english.load() ? '.' : ',') : ui::tr("Temperatur fehlt","Temperature unavailable"));
    if (effective.predictive) {
        const auto watts=[&](const char *key) {
            const auto value=reading.value(key);
            return fresh && value.isDouble() && value.toDouble()>0
                ? QString("%1 W").arg(value.toDouble(),0,'f',0) : ui::tr("k. A.","n/a");
        };
        powerReadings->setText(QString("CPU %1   ·   GPU %2").arg(watts("cpu_w"),watts("gpu_w")));
    } else {
        powerReadings->setText(ui::tr("Punkte senkrecht ziehen. Orange markiert die höhere Temperatur.","Drag vertically. Orange marks the higher temperature."));
    }
    first->setText(fanState(target,firstChannel,reading,active));
    second->setText(fanState(target,secondChannel,reading,active));
    plot->setEnabled(!locked());
    plot->showCurve(effective,hotter,selected);
    editor->setVisible(!application);
    editMessage->setVisible(!application);
    limits->setVisible(!application);

    mainboard->setChecked(firmware);
    program->setChecked(active);
    program->setText(active?ui::tr("Programm aktiv","Application active"):ui::tr("Programm starten …","Start application control …"));
    mainboard->setEnabled(!confirming && !awaitingRelease && (!pending || pendingStart) && (mayControl || firmware));
    mainboard->setToolTip(pendingStart ? ui::tr("Angeforderte Übernahme zurückziehen","Withdraw pending takeover") : QString{});
    program->setEnabled(!locked() && available && ready && supported());
    program->setToolTip(supported() ? QString{} : quietDriverHint());
    editor->setEnabled(!locked());
    copy->setEnabled(!locked() && draft.fan1!=draft.fan2);
    undo->setEnabled(!locked() && !history.empty());
    copy->setVisible(!locked());
    undo->setVisible(!locked());
    for (auto *channel:channels) channel->setEnabled(!locked());
    if (predictive->isChecked()!=draft.predictive) {
        const QSignalBlocker block(predictive);
        predictive->setChecked(draft.predictive);
    }
    updateLogin();
    QString text=backendMessage;
    if (application) {
        const auto prefix=application->releasing ? ui::tr("Rückkehr zur Basiskurve angefordert","Restoring the base curve") :
            application->confirmed ? ui::tr("Anwendungskurve","Application curve") :
                                     ui::tr("Anwendungskurve angefordert","Application curve requested");
        text=prefix+"   ·   "+text;
    }
    if (!active && available && !ready) {
        const QString reason=fresh ? controller.error() : QString(ui::tr("Warte auf aktuelle Sensorwerte.","Waiting for current readings."));
        if (!text.contains(reason)) {
            if (!text.isEmpty()) text+=' ';
            text+=reason;
        }
    }
    status->setText(text);
}
void CurvePage::request(bool useProgram) {
    refresh(); // Discard an optimistic check state and re-evaluate stale samples.
    if (useProgram ? (locked() || !program->isEnabled()) : (!mayControl || !mainboard->isEnabled())) return;
    if (useProgram) {
        const auto before=generation;
        const auto confirmedDraft=draft;
        QMessageBox question(QMessageBox::Question,ui::tr("Programmsteuerung aktivieren","Enable application control"),
            QString(ui::tr("Soll XMG Thermik jetzt die beiden Notebooklüfter mit den angezeigten Kurven regeln?\n\n%1Zum Start laufen beide Lüfter kurz auf %2 %. Mit Mainboard gibst du die Regelung zurück. Die Steuerung ist experimentell.","Should XMG Thermik control both laptop fans with the displayed curves now?\n\n%1At startup both fans briefly run at %2 %. Select Firmware to return control. Control is experimental.")).arg(powerNotice(confirmedDraft)).arg(curve::maxDuty),
            QMessageBox::Yes|QMessageBox::Cancel,this);
        question.setTextFormat(Qt::PlainText);
        question.setDefaultButton(QMessageBox::Cancel);
        confirming=true;
        refresh();
        const bool agreed=question.exec()==QMessageBox::Yes;
        confirming=false;
        refresh();
        if (!agreed || !program->isEnabled() || active || before!=generation || confirmedDraft!=draft) return;
    }
    const auto token=beginRequest(useProgram);
    if (pending==token) emit requested(useProgram,token,observedMs);
}
}
