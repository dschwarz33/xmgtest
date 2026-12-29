#include "quality.hpp"
#include "language.hpp"
#include "timeline.hpp"
#include <QDateTime>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QToolTip>
#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <limits>

namespace ktc {
namespace {
constexpr qint64 liveUs=qint64(5)*60*microsecondsPerSecond;
constexpr qint64 minimumSpanUs=10*microsecondsPerSecond;
constexpr qint64 gapUs=2LL*maxIntervalMs*1000;
constexpr int left=146, right=19, top=25, bottom=25;
constexpr int labelWidth=89;
constexpr int minHeight=260;
constexpr int minWidth=630;
constexpr int maxEventsPerRow=24;
constexpr double nanValue=std::numeric_limits<double>::quiet_NaN();
constexpr int ticks=4;
enum Channel {CpuC,GpuC,Clock,CpuW,GpuW,Fan1,Fan2,Count};
struct Series {const char *key; const char *color;};
constexpr std::array<Series,Count> series{{
    {"cpu_c","#ffb573"},{"gpu_c","#58e0c0"},{"cpu_mhz","#89bdff"},
    {"cpu_w","#ffb573"},{"gpu_w","#58e0c0"},
    {"ktc_xmg fan1","#ffb573"},{"ktc_xmg fan2","#58e0c0"}
}};
struct Lane {const char *title,*englishTitle; Channel first,second; double base,step;};
constexpr std::array lanes{
    Lane{"Temperatur · °C","Temp · °C",CpuC,GpuC,100.,20.},
    Lane{"Takt · GHz","Clock · GHz",Clock,Count,6.,1.},
    Lane{"Leistung · W","Power · W",CpuW,GpuW,100.,50.},
    Lane{"Lüfter · U/min","Fan · rpm",Fan1,Fan2,6000.,1000.}
};

struct Marker {qint64 at; QString message; int priority;};
struct Point {
    qint64 at;
    int segment;
    std::array<double,Count> data{};
    std::vector<Marker> marks;
    QString stamp;
};

Point decode(const QJsonObject &s) {
    Point pt{};
    pt.at=s["mono_us"].toInteger(-1);
    pt.segment=s["segment"].toInt();
    const auto fans=s["fans"].toObject();
    for (int i=0;i<Count;++i) {
        const QString key=QString::fromLatin1(series[i].key);
        const bool valid=quality::usable(s,i>=Fan1?"fans."+key:key);
        const auto value=i>=Fan1 ? fans.value(key) : s.value(key);
        pt.data[i]=valid ? value.toDouble(nanValue) : nanValue;
    }
    pt.data[Clock]/=1000.;
    pt.stamp=QDateTime::fromString(s["time"].toString(),Qt::ISODateWithMs).toLocalTime().toString("HH:mm:ss.zzz");
    const auto events=s["events"].toArray();
    for (const auto &entry:events) {
        const auto e=entry.toObject();
        if (e.contains("boot_id") && e.value("boot_id")!=s.value("boot_id")) continue;
        const auto kind=e.value("kind").toString();
        const int priority=kind=="marker" ? 3 :
            (kind=="thermal" || kind=="low_clock" || kind=="external" || kind=="warm") ? 2 : 1;
        Marker mark{e.value("mono_us").toInteger(pt.at),
            e.value("message").toString(kind).simplified().left(160),priority};
        if (pt.marks.size()<maxEventsPerRow) pt.marks.push_back(std::move(mark));
        else {
            auto least=std::min_element(pt.marks.begin(),pt.marks.end(),
                [](const Marker &a,const Marker &b){return a.priority<b.priority;});
            if (least->priority<priority) *least=std::move(mark);
        }
    }
    return pt;
}

QString valueText(double value,int digits=0) {
    if (!std::isfinite(value)) return "·";
    auto text=QString::number(value,'f',digits);
    if (!ui::english.load(std::memory_order_relaxed)) text.replace('.',',');
    return text;
}

struct Axis {
    int pixels;
    qint64 start, duration;
    int x(qint64 at) const {
        return left+qRound(double(at-start)/duration*pixels);
    }
    qint64 time(int x) const {
        return start+qRound64(double(x-left)/pixels*duration);
    }
};

// Preserve both extrema, even when a short dip shares a screen column with
// multiple normal samples. A missing sample breaks the line immediately.
struct Trace {
    QPainterPath path;
    int column=-1;
    double low{},high{},last{};
    void flush() {
        if (column>=0) {
            if (low!=high) {
                path.lineTo(column,low);
                path.lineTo(column,high);
                path.lineTo(column,last);
            } else path.lineTo(column+0.1,last);
        }
    }
    void append(int x,double y,bool reset) {
        if (reset || !std::isfinite(y)) {
            flush();
            column=-1;
            if (!std::isfinite(y)) return;
        }
        if (column==x) {
            low=std::min(low,y);
            high=std::max(high,y);
        } else {
            flush();
            if (column<0) path.moveTo(x,y);
            else path.lineTo(x,y);
            low=high=y;
            column=x;
        }
        last=y;
    }
};
}

struct Timeline::State {
    std::deque<Point> points;
    QString boot;
    int hover=-1;
    Axis axis(int width) const {
        const auto end=points.back().at;
        const auto span=std::max(minimumSpanUs,end-points.front().at);
        return {std::max(1,width-left-right),end-span,span};
    }
    const Point &nearest(qint64 time) const {
        const auto it=std::lower_bound(points.cbegin(),points.cend(),time,
            [](const Point &p,qint64 at){return p.at<at;});
        if (it==points.cend()) return points.back();
        if (it!=points.cbegin() && time-(it-1)->at<it->at-time) return *(it-1);
        return *it;
    }
    void append(const QJsonObject &sample,bool live) {
        auto pt=decode(sample);
        if (pt.at<0) return;
        const auto id=sample["boot_id"].toString();
        if (id!=boot || (!points.empty() && pt.at<points.back().at)) points.clear();
        boot=id;
        points.push_back(std::move(pt));
        while (points.size()>maxSamples || (live && points.back().at-points.front().at>liveUs))
            points.pop_front();
    }
};

Timeline::Prepared::Prepared():data_(std::make_unique<State>()) {}
Timeline::Prepared::~Prepared()=default;
Timeline::Prepared::Prepared(Prepared &&) noexcept=default;
void Timeline::Prepared::append(const QJsonObject &sample) {
    data_->append(sample,false);
}
void Timeline::display(Prepared &&prepared) {
    state_=std::move(prepared.data_);
    update();
}

Timeline::Timeline(QWidget *parent):QWidget(parent),state_(std::make_unique<State>()) {
    setMinimumSize(minWidth,minHeight);
    setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);
    setMouseTracking(true);
    setAccessibleName(ui::tr("Temperatur, Takt, Leistung und Lüfterdrehzahl im Verlauf","Temperature, clock speed, power and fan speed history"));
}
Timeline::~Timeline()=default;
void Timeline::setData(const Samples &rows) {
    clear();
    for (const auto &row:rows) state_->append(row,false);
    update();
}
void Timeline::push(const QJsonObject &sample) {
    state_->append(sample,true);
    update();
}
void Timeline::mark(qint64 us) {
    if (state_->points.empty()) return;
    auto &marks=state_->points.back().marks;
    if (marks.size()>=maxEventsPerRow) marks.erase(marks.begin());
    marks.push_back({us,ui::tr("Vorfall markiert","Incident marked"),3});
    update();
}
void Timeline::clear() {
    state_->points.clear();
    state_->hover=-1;
    update();
}
void Timeline::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor("#182c39"));
    painter.drawRoundedRect(rect(),10,10);
    painter.setPen(QColor("#aac2cf"));
    const auto &points=state_->points;
    if (points.empty()) {
        painter.drawText(rect(),Qt::AlignCenter,ui::tr("Noch keine Messpunkte","No samples yet"));
        return;
    }
    const auto axis=state_->axis(width());
    const double laneHeight=double(height()-top-bottom)/lanes.size();
    auto font=painter.font();
    font.setPixelSize(12);
    painter.setFont(font);
    const auto &current=state_->hover>=0 ? state_->nearest(axis.time(state_->hover)) : points.back();
    painter.drawText(13,17,current.stamp.left(8));
    painter.setPen(QColor("#ffb573"));
    painter.drawText(left,17,ui::tr("CPU · Lüfter 1","CPU · Fan 1"));
    painter.setPen(QColor("#58e0c0"));
    painter.drawText(left+110,17,ui::tr("GPU · Lüfter 2","GPU · Fan 2"));
    painter.setPen(QColor("#fc91ad"));
    painter.drawText(left+220,17,ui::tr("Hinweis","Notice"));
    painter.setPen(QColor("#dcc3ff"));
    painter.drawText(left+300,17,ui::tr("Markierung","Marker"));
    std::vector<int> marks(axis.pixels+1);
    for (const auto &pt:points) {
        for (const auto &m:pt.marks) {
            if (m.at<axis.start || m.at>points.back().at) continue;
            auto &rank=marks[axis.x(m.at)-left];
            rank=std::max(rank,m.priority);
        }
    }
    for (int i=0;i<=ticks;++i) {
        const int x=left+axis.pixels*i/ticks;
        painter.setPen(QColor("#2d4758"));
        painter.drawLine(x,top,x,height()-bottom);
        const auto sec=(axis.time(x)-points.front().at)/microsecondsPerSecond;
        if (axis.time(x)<points.front().at) continue;
        painter.setPen(QColor("#aac2cf"));
        const QString label=QString("%1:%2").arg(sec/60).arg(sec%60,2,10,QChar('0'));
        painter.drawText(QRect(x-32,height()-bottom,64,bottom),Qt::AlignCenter,label);
    }
    const auto drawLane=[&](const Lane &lane,int index) {
        const auto y=top+index*laneHeight;
        auto scale=lane.base;
        for (const auto &pt:points) {
            for (const Channel ch:{lane.first,lane.second})
                if (ch!=Count && pt.data[ch]>scale)
                    scale=std::ceil(pt.data[ch]/lane.step)*lane.step;
        }
        painter.setPen(QColor("#375265"));
        painter.drawLine(QPointF(left,y+laneHeight-3),QPointF(width()-right,y+laneHeight-3));
        painter.setPen(QColor("#d8e4ea"));
        painter.drawText(QPointF(13,y+laneHeight/2-2),ui::tr(lane.title,lane.englishTitle));
        painter.setPen(QColor("#99b3c1"));
        painter.drawText(QRectF(labelWidth,y, left-labelWidth-7,16),Qt::AlignRight,valueText(scale));
        painter.drawText(QRectF(labelWidth,y+laneHeight-18,left-labelWidth-7,16),Qt::AlignRight,"0");
        for (const Channel ch:{lane.first,lane.second}) {
            if (ch==Count) continue;
            const QColor color(series[ch].color);
            painter.setPen(color);
            const int digits=ch==Clock ? 2 : ch<=GpuC ? 1 : 0;
            painter.drawText(QPointF(ch==lane.first ? 13:64,y+laneHeight/2+16),
                valueText(current.data[ch],digits));
            Trace trace;
            const Point *prev=nullptr;
            for (const auto &pt:points) {
                const bool gap=prev && (pt.segment!=prev->segment || pt.at-prev->at>gapUs);
                const auto pos=std::clamp(pt.data[ch]/scale,0.,1.);
                trace.append(axis.x(pt.at),y+laneHeight-4-pos*(laneHeight-9),gap);
                prev=&pt;
            }
            trace.flush();
            painter.setPen(QPen(color,1.7,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
            painter.setBrush(Qt::NoBrush);
            painter.drawPath(trace.path);
        }
    };
    for (size_t i=0;i<lanes.size();++i) drawLane(lanes[i],int(i));
    for (int col=0;col<=axis.pixels;++col) {
        const auto rank=marks[col];
        if (!rank) continue;
        const QColor color(rank==3 ? "#dcc3ff" : rank==2 ? "#fc91ad" : "#8ca9bc");
        painter.setPen(QPen(color,1,Qt::DotLine));
        painter.drawLine(left+col,top,left+col,height()-bottom);
        painter.setPen(QPen(color,3,Qt::SolidLine,Qt::RoundCap));
        painter.drawPoint(left+col,top);
    }
    if (state_->hover>=0) {
        painter.setPen(QColor("#d8e4ea"));
        painter.drawLine(axis.x(current.at),top,axis.x(current.at),height()-bottom);
    }
}

void Timeline::mouseMoveEvent(QMouseEvent *event) {
    const int x=qRound(event->position().x());
    if (state_->points.empty() || x<left || x>width()-right) {
        state_->hover=-1;
        QToolTip::hideText();
        update();
        return;
    }
    const auto axis=state_->axis(width());
    const auto &nearest=state_->nearest(axis.time(x));
    state_->hover=x;
    QStringList lines{nearest.stamp.toHtmlEscaped()};
    constexpr auto tolerancePx=5;
    constexpr auto maxLines=5;
    for (const auto &pt:state_->points) {
        if (lines.size()>=maxLines) break;
        for (const auto &m:pt.marks) {
            if (m.at>=axis.start && m.at<=state_->points.back().at &&
                std::abs(axis.x(m.at)-x)<=tolerancePx && lines.size()<maxLines)
                lines.append(m.message.toHtmlEscaped());
        }
    }
    QToolTip::showText(event->globalPosition().toPoint(),"<qt>"+lines.join("<br>")+"</qt>",this);
    update();
}
void Timeline::leaveEvent(QEvent *) {
    state_->hover=-1;
    QToolTip::hideText();
    update();
}
}
