#include "oasis_curve_editor.hpp"
#include "curve_autosave.h"
#include "oasis_curve_view_limits.h"
#include "language.hpp"
#include "oasis_protocol.hpp"

#include <QGridLayout>
#include <QJsonArray>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <deque>
#include <functional>

namespace ktc::oasis_curve {
namespace {
QString fanName() {return ui::tr("Lüfter","Fan");}
QString pumpName() {return ui::tr("Pumpe","Pump");}

QString series(const Points &points) {
    QStringList text;
    for (const int n:points) text.append(QString::number(n));
    return text.join(QStringLiteral("  ·  "));
}

QJsonArray encode(const Points &points) {
    QJsonArray array;
    for (const int n:points) array.append(n);
    return array;
}

bool decode(const QJsonValue &value,Points &points) {
    const auto array=value.toArray();
    if (array.size()!=static_cast<qsizetype>(points.size())) return false;
    for (std::size_t i=0;i<points.size();++i)
        points[i]=array.at(static_cast<qsizetype>(i)).toInt(-1);
    return true;
}

QJsonObject encodePair(const Curve &value) {
    if (!valid(value)) return {};
    return {{"version",limits::fileVersion},{"temperatures",encode(limits::temperatures)},
            {"fan",encode(value.fan)},{"pump",encode(value.pump)}};
}

std::optional<Curve> decodePair(const QJsonObject &data) {
    Curve value;
    if (data.size()!=view::fileFields || data.value("version").toInt()!=limits::fileVersion ||
        data.value("temperatures")!=encode(limits::temperatures) ||
        !decode(data.value("fan"),value.fan) || !decode(data.value("pump"),value.pump) ||
        !valid(value)) return {};
    return value;
}

class Plot final : public QWidget {
public:
    explicit Plot(QWidget *parent) : QWidget(parent) {
        setObjectName("oasisCurvePlot");
        setMinimumHeight(view::chartHeight);
        setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);
        setMouseTracking(true);
        setAccessibleName(ui::tr("OASIS Kühlkurven","OASIS cooling curves"));
    }
    QSize sizeHint() const override {return {minimumWidth(),view::chartPreferredHeight};}
    std::function<void(std::size_t,int,bool)> movePoint;
    void setSnapshot(const Curve &value,bool pump,bool locked) {
        if (pump!=pump_ || locked!=locked_) clearSelection();
        value_=value;
        pump_=pump;
        locked_=locked;
        update();
    }
    void setLive(std::optional<double> hot) {
        if (hot_==hot) return;
        hot_=hot;
        update();
    }
    void clearSelection() {
        grabbed_.reset();
        hover_.reset();
        unsetCursor();
        update();
    }
private:
    Curve value_;
    std::optional<double> hot_;
    bool pump_=false,locked_=false,first_=false;
    double startY_=0;
    int startDuty_=0;
    std::optional<std::size_t> grabbed_,hover_;

    QRectF area() const {
        return QRectF(rect()).adjusted(view::left,view::top,-view::right,-view::bottom);
    }
    double x(double celsius) const {
        const auto &t=limits::temperatures;
        return area().left()+area().width()*(celsius-t.front())/(t.back()-t.front());
    }
    double y(int duty) const {
        return area().bottom()-area().height()*(duty-lct::minFan)/(lct::maxDuty-lct::minFan);
    }
    QPointF point(const Points &values,std::size_t i) const {
        return {x(limits::temperatures[i]),y(values[i])};
    }
    const Points &selected() const {return pump_ ? value_.pump : value_.fan;}
    void drawChannel(QPainter &p,const Points &values,QColor color,bool active) const {
        QPainterPath line(point(values,0));
        for (std::size_t i=1;i<values.size();++i) line.lineTo(point(values,i));
        if (active) {
            auto fill=line;
            fill.lineTo(area().bottomRight());
            fill.lineTo(area().bottomLeft());
            QLinearGradient shade(area().topLeft(),area().bottomLeft());
            auto tint=color;
            tint.setAlpha(view::shade);
            shade.setColorAt(0,tint);
            tint.setAlpha(0);
            shade.setColorAt(1,tint);
            p.fillPath(fill,shade);
        }
        p.setPen(QPen(color,active ? view::selectedWidth : view::otherWidth,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        p.drawPath(line);
        p.setBrush(active ? color : QColor(view::background));
        p.setPen(QPen(active ? QColor(view::background) : color,view::edgeWidth));
        for (std::size_t i=0;i<values.size();++i) {
            const auto radius=active ? view::dot : view::dot-1;
            p.drawEllipse(point(values,i),radius,radius);
        }
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(view::background));
        p.drawRoundedRect(rect(),view::rounding,view::rounding);
        const auto bounds=area();
        if (bounds.isEmpty()) return;
        const double line=p.fontMetrics().height();
        for (int duty=lct::minFan;duty<=lct::maxDuty;duty+=view::tick) {
            p.setPen(QColor(view::grid));
            p.drawLine(QPointF(bounds.left(),y(duty)),QPointF(bounds.right(),y(duty)));
            p.setPen(QColor(view::axis));
            p.drawText(QRectF(0,y(duty)-line*view::half,view::labelWidth,line),
                       Qt::AlignVCenter|Qt::AlignRight,QString::number(duty)+" %");
        }
        for (const auto c:limits::temperatures) {
            p.setPen(QColor(view::grid));
            p.drawLine(QPointF(x(c),bounds.top()),QPointF(x(c),bounds.bottom()));
            p.setPen(QColor(view::axis));
            p.drawText(QRectF(x(c)-view::labelWidth*view::half,bounds.bottom()+view::inset,view::labelWidth,line),
                       Qt::AlignCenter,QString::number(c)+" °C");
        }
        if (hot_ && *hot_>=limits::temperatures.front() && *hot_<=limits::temperatures.back()) {
            p.setPen(QPen(QColor(view::live),view::edgeWidth,Qt::DashLine));
            p.drawLine(QPointF(x(*hot_),bounds.top()),QPointF(x(*hot_),bounds.bottom()));
        }
        if (pump_) drawChannel(p,value_.fan,QColor(view::fan),false);
        else drawChannel(p,value_.pump,QColor(view::pump),false);
        const QColor accent(pump_ ? view::pump : view::fan);
        drawChannel(p,selected(),accent,true);
        const auto focus=grabbed_ ? grabbed_ : hover_;
        if (!focus) return;
        const auto anchor=point(selected(),*focus);
        const auto label=QStringLiteral("%1 °C   ·   %2 %").arg(limits::temperatures[*focus]).arg(selected()[*focus]);
        const auto boxWidth=p.fontMetrics().horizontalAdvance(label)+view::inset+view::inset;
        const auto boxHeight=line+view::inset;
        const auto left=anchor.x()+view::tipGap+boxWidth>width() ?
                        anchor.x()-view::tipGap-boxWidth : anchor.x()+view::tipGap;
        const QRectF tooltip(left,anchor.y()-boxHeight*view::half,boxWidth,boxHeight);
        p.setPen(Qt::NoPen);
        p.setBrush(accent);
        p.drawRoundedRect(tooltip,view::dot,view::dot);
        p.setPen(QColor(view::background));
        p.drawText(tooltip,Qt::AlignCenter,label);
    }
    std::optional<std::size_t> hit(QPointF pos) const {
        if (!locked_ && !area().isEmpty()) {
            for (std::size_t i=0;i+1<selected().size();++i)
                if (QLineF(pos,point(selected(),i)).length()<=view::hit) return i;
        }
        return {};
    }
    void mousePressEvent(QMouseEvent *e) override {
        if (e->button()!=Qt::LeftButton || locked_ || grabbed_) return;
        grabbed_=hit(e->position());
        if (!grabbed_) return;
        startY_=e->position().y();
        startDuty_=selected()[*grabbed_];
        first_=true;
        setCursor(Qt::SizeVerCursor);
        update();
    }
    void mouseMoveEvent(QMouseEvent *e) override {
        if (locked_) return;
        if (grabbed_ && !(e->buttons()&Qt::LeftButton)) clearSelection();
        if (!grabbed_) {
            const auto next=hit(e->position());
            if (next!=hover_) {
                hover_=next;
                setCursor(hover_ ? Qt::SizeVerCursor : Qt::ArrowCursor);
                update();
            }
            return;
        }
        moveTo(e->position().y());
    }
    void moveTo(double ordinate) {
        const auto bounds=area();
        if (bounds.isEmpty() || !std::isfinite(ordinate)) return;
        const auto i=*grabbed_;
        const auto floor=i ? selected()[i-1] : pump_ ? lct::minPump : lct::minFan;
        const auto ratio=std::clamp((startY_-ordinate)/bounds.height(),-1.0,1.0);
        const auto duty=std::clamp(startDuty_+qRound(ratio*(lct::maxDuty-lct::minFan)),floor,selected()[i+1]);
        if (selected()[i]==duty) return;
        const bool remember=first_;
        first_=false;
        movePoint(i,duty,remember);
    }
    void mouseReleaseEvent(QMouseEvent *e) override {
        if (e->button()!=Qt::LeftButton) return;
        if (!locked_ && grabbed_) moveTo(e->position().y());
        clearSelection();
    }
    void leaveEvent(QEvent *) override {
        if (!grabbed_) clearSelection();
    }
    bool event(QEvent *e) override {
        if (e->type()==QEvent::Hide || e->type()==QEvent::WindowDeactivate ||
            e->type()==QEvent::EnabledChange || e->type()==QEvent::UngrabMouse) clearSelection();
        return QWidget::event(e);
    }
};
}

class Editor::State final : public QObject {
    using Row=std::array<QSpinBox *,limits::temperatures.size()>;
    Editor *owner;
    QPushButton *quiet,*balanced,*early,*undo,*fan,*pump;
    std::optional<curve_draft::Autosave<Curve>> autosave;
    QLabel *live,*hint;
    Plot *plot;
    Row fans{},pumps{};
    Curve draft;
    std::optional<Curve> overlay;
    std::deque<Curve> history;
    bool pumpSelected=false,locked=false;
    std::optional<double> temperature;

    void refreshLive() {
        const auto candidate=temperature ? preview(curve(),*temperature) : std::nullopt;
        plot->setLive(candidate ? temperature : std::nullopt);
        if (!candidate) {
            live->setText(ui::tr("Vorschau benötigt aktuelle Werte für CPU und GPU.",
                                 "Preview requires current CPU and GPU readings."));
            return;
        }
        const auto c=QString::number(*temperature,'f',view::decimals).replace('.',ui::english ? '.' : ',');
        live->setText(ui::tr("Vorschau bei %1 °C   ·   Lüfter %2 %   ·   Pumpe %3 %",
                             "Preview at %1 °C   ·   Fan %2 %   ·   Pump %3 %")
                           .arg(c).arg(candidate->fan).arg(candidate->pump));
    }

    void refresh() {
        for (auto *button:{quiet,balanced,early}) button->setEnabled(!locked);
        undo->setEnabled(!locked && !history.empty());
        const auto sync=[this](Row &fields,const Points &values,int minimum) {
            for (std::size_t i=0;i<fields.size();++i) {
                auto *box=fields[i];
                const QSignalBlocker block(box);
                const bool fixed=i+1==fields.size();
                box->setRange(fixed ? lct::maxDuty : i ? values[i-1] : minimum,
                              fixed ? lct::maxDuty : values[i+1]);
                box->setEnabled(!locked && !fixed);
                // Disabling a focused editor commits pending text. Reapply the
                // confirmed value after the focus change, with signals blocked.
                box->setValue(values[i]);
            }
        };
        sync(fans,curve().fan,lct::minFan);
        sync(pumps,curve().pump,lct::minPump);
        const QSignalBlocker blockFan(fan),blockPump(pump);
        fan->setChecked(!pumpSelected);
        pump->setChecked(pumpSelected);
        plot->setSnapshot(curve(),pumpSelected,locked);
        refreshLive();
    }
    void showHint() {
        hint->setText(locked ?
            ui::tr("Kurven gesperrt. Die Vorschau zeigt die Kurvenwerte vor Glättung und Hysterese.",
                   "Curves locked. Preview shows curve values before smoothing and hysteresis.") :
            ui::tr("Kanal wählen und Punkte ziehen oder Werte eingeben. Ab %1 °C sind beide Kanäle auf %2 % festgelegt.",
                   "Select a channel and drag points or type values. Both channels are fixed at %2% from %1 °C.")
                .arg(limits::temperatures.back()).arg(lct::maxDuty));
    }
    void edit(const Curve &next,bool remember=true) {
        if (locked || !valid(next)) {refresh();return;}
        if (next!=draft && remember) {
            if (history.size()>=limits::undoDepth) history.pop_front();
            history.push_back(draft);
        }
        draft=next;
        autosave->edit(draft);
        refresh();
        showHint();
    }
    void editPoint(bool pumpChannel,std::size_t index,int value,bool remember) {
        Curve next=draft;
        (pumpChannel ? next.pump : next.fan)[index]=value;
        if (!locked) pumpSelected=pumpChannel;
        edit(next,remember);
    }
    QPushButton *makeChannel(QGridLayout *grid,Row &fields,int row,bool pumpChannel) {
        const auto name=pumpChannel ? pumpName() : fanName();
        auto *channel=new QPushButton(name,owner);
        channel->setObjectName(pumpChannel ? "oasisPumpCurve" : "oasisFanCurve");
        channel->setCheckable(true);
        channel->setStyleSheet(QStringLiteral(
            "QPushButton {color:%1; background:#142935; border:1px solid #375263; padding:5px 12px;}"
            "QPushButton:checked {color:#101e28; background:%1; border-color:%1;}"
            "QPushButton:hover {border-color:%1;}").arg(pumpChannel ? view::pump : view::fan));
        connect(channel,&QPushButton::clicked,this,[this,pumpChannel]{
            pumpSelected=pumpChannel;
            refresh();
        });
        grid->addWidget(channel,row,0);
        for (std::size_t i=0;i<fields.size();++i) {
            auto *box=new QSpinBox(owner);
            fields[i]=box;
            box->setObjectName(QStringLiteral("oasis%1%2").arg(pumpChannel ? "Pump" : "Fan").arg(limits::temperatures[i]));
            box->setStyleSheet("QSpinBox {padding:4px 5px;}");
            box->setAlignment(Qt::AlignCenter);
            box->setButtonSymbols(QAbstractSpinBox::NoButtons);
            box->setSuffix(" %");
            box->setKeyboardTracking(false);
            box->setAccessibleName(name+" "+QString::number(limits::temperatures[i])+" °C");
            grid->addWidget(box,row,static_cast<int>(i)+1);
            connect(box,&QSpinBox::valueChanged,this,[this,pumpChannel,i](int value){
                plot->clearSelection();
                editPoint(pumpChannel,i,value,true);
            });
        }
        return channel;
    }
public:
    explicit State(Editor *editor) : owner(editor) {
        auto *root=new QVBoxLayout(owner);
        root->setContentsMargins(0,0,0,0);
        root->setSpacing(view::gap);
        auto *tools=new QHBoxLayout;
        root->addLayout(tools);
        const auto button=[this,tools](const char *id,const QString &label) {
            auto *control=new QPushButton(label,owner);
            control->setObjectName(id);
            tools->addWidget(control);
            return control;
        };
        quiet=button("oasisCurveQuiet",ui::tr("Leise","Quiet"));
        balanced=button("oasisCurveBalanced",ui::tr("Ausgeglichen","Balanced"));
        early=button("oasisCurveEarly",ui::tr("Früh kühlen","Cool early"));
        tools->addStretch();
        undo=button("oasisCurveUndo",ui::tr("Rückgängig","Undo"));
        auto *notice=new QLabel(owner);
        notice->setObjectName("oasisCurveSaveStatus");
        notice->setWordWrap(true);
        notice->setToolTip(ui::tr("Der lokale Entwurf enthält beide Kurven. Die OASIS erhält erst nach Bestätigung neue Werte.",
                                 "The local draft contains both curves. New values are sent only after confirmation."));
        tools->addWidget(notice);
        static_assert(curve_draft::maxBytes==limits::fileBytes);
        autosave.emplace(limits::fileName,notice,Curve{},encodePair,decodePair);
        draft=autosave->initial();
        auto *line=new QHBoxLayout;
        auto *title=new QLabel(ui::tr("Höherer Wert von CPU und GPU","Higher of CPU and GPU"),owner);
        title->setObjectName("sub");
        line->addWidget(title);
        line->addStretch();
        live=new QLabel(owner);
        live->setObjectName("notice");
        line->addWidget(live);
        root->addLayout(line);
        plot=new Plot(owner);
        root->addWidget(plot,1);
        root->addSpacing(view::gap);
        auto *grid=new QGridLayout;
        auto *channelLabel=new QLabel(ui::tr("Kanal","Channel"),owner);
        channelLabel->setObjectName("sub");
        channelLabel->setAlignment(Qt::AlignCenter);
        grid->addWidget(channelLabel,0,0);
        for (std::size_t i=0;i<limits::temperatures.size();++i) {
            auto *label=new QLabel(QString::number(limits::temperatures[i])+" °C",owner);
            label->setObjectName("sub");
            label->setAlignment(Qt::AlignCenter);
            const int column=static_cast<int>(i)+1;
            grid->setColumnStretch(column,1);
            grid->addWidget(label,0,column);
        }
        fan=makeChannel(grid,fans,view::fanRow,false);
        pump=makeChannel(grid,pumps,view::pumpRow,true);
        root->addLayout(grid);
        hint=new QLabel(owner);
        hint->setObjectName("sub");
        hint->setWordWrap(true);
        root->addWidget(hint);
        plot->movePoint=[this](std::size_t index,int duty,bool remember) {
            editPoint(pumpSelected,index,duty,remember);
        };
        const auto preset=[this](QPushButton *control,Curve value) {
            connect(control,&QPushButton::clicked,this,[this,value]{
                plot->clearSelection();
                edit(value);
            });
        };
        preset(quiet,{limits::quietFan,limits::quietPump});
        preset(balanced,{});
        preset(early,{limits::earlyFan,limits::earlyPump});
        connect(undo,&QPushButton::clicked,this,[this]{
            if (locked || history.empty()) return;
            plot->clearSelection();
            const Curve previous=history.back();
            history.pop_back();
            edit(previous,false);
        });
        refresh();
        showHint();
    }
    Curve curve() const {return overlay.value_or(draft);}
    void setOverlay(std::optional<Curve> value) {
        if (value && (!locked || !valid(*value))) return;
        overlay=value;
        refresh();
    }
    void setLocked(bool lock) {
        if (locked==lock) return;
        locked=lock;
        refresh();
        showHint();
    }
    void setTemperature(std::optional<double> celsius) {
        if (temperature==celsius) return;
        temperature=celsius;
        refreshLive();
    }
};

Editor::Editor(QWidget *parent) : QWidget(parent),d(std::make_unique<State>(this)) {}
Editor::~Editor()=default;
Curve Editor::curve() const {return d->curve();}
QString Editor::summary() const {
    const auto value=curve();
    return ui::tr("Temperatur (°C)   %1\nLüfter (%)   %2\nPumpe (%)   %3",
                  "Temperature (°C)   %1\nFan (%)   %2\nPump (%)   %3")
               .arg(series(limits::temperatures),series(value.fan),series(value.pump));
}
void Editor::setOverlay(std::optional<Curve> value) {d->setOverlay(value);}
void Editor::setLocked(bool locked) {d->setLocked(locked);}
void Editor::setTemperature(std::optional<double> celsius) {d->setTemperature(celsius);}
}
