#include "quality.hpp"
#include "language.hpp"
#include "diagnosticpanel.hpp"
#include "telemetry.hpp"

#include <QDateTime>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <limits>

namespace ktc {
namespace {
constexpr int columns=8, rowsOfCores=4, logicalCpus=columns*rowsOfCores;
constexpr int spanSeconds=120;
constexpr std::array ranges{10,30,60,spanSeconds};
constexpr qint64 windowUs=spanSeconds*usPerSecond;
constexpr qint64 gapUs=2*usPerSecond;
constexpr double missing=std::numeric_limits<double>::quiet_NaN();
constexpr double scaleMHz=6000., fullLoad=100.;
constexpr int space=8, inset=12, labelWidth=38, header=31, footer=18;
constexpr int coreTitle=26;
const QColor text("#ebeff5"), muted("#a1adbf"), card("#181d25"), grid("#303b49");
const QColor amber("#ffb573"), mint("#58e0c0"), blue("#91c4ff"), lilac("#d1a4ff"), alert("#ff8595");

enum Channel {CpuC,GpuC,CpuW,GpuW,Ccd1,Ccd2,CpuMHz,GpuMHz,Channels};
constexpr std::array<const char *,Channels> keys{
    "cpu_c","gpu_c","cpu_w","gpu_w","ccd1_c","ccd2_c","cpu_mhz","gpu_mhz"};
struct Plot {
    const char *title,*englishTitle,*unit,*left,*right;
    Channel first,second;
    QColor one,two;
    double ceiling;
};
const std::array plots{
    Plot{"Temperatur","Temperature","°C","CPU","GPU",CpuC,GpuC,amber,mint,100},
    Plot{"Leistung","Power","W","CPU","GPU",CpuW,GpuW,amber,mint,200},
    Plot{"Chiplets","Chiplets","°C","CCD1","CCD2",Ccd1,Ccd2,blue,lilac,100},
    Plot{"Takt","Clock","MHz","CPU","GPU",CpuMHz,GpuMHz,amber,mint,scaleMHz}
};

QString number(double value,int digits=0) {
    if (!std::isfinite(value)) return QStringLiteral("·");
    auto textValue=QString::number(value,'f',digits);
    if (!ui::english.load(std::memory_order_relaxed)) textValue.replace('.',',');
    return textValue;
}

struct Point {
    qint64 us;
    QString time;
    std::array<double,Channels> values;
    std::array<double,logicalCpus> cores,loads;
};

Point decode(const QJsonObject &s,qint64 us) {
    Point pt{};
    pt.us=us;
    pt.time=QDateTime::fromString(s["time"].toString(),Qt::ISODateWithMs)
        .toLocalTime().toString("HH:mm:ss.zzz");
    const auto available=[&](const QString &key) {return quality::usable(s,key);};
    for (int i=0;i<Channels;++i) {
        const auto key=QString::fromLatin1(keys[i]);
        const auto value=s.value(key).toDouble(missing);
        pt.values[i]=available(key) && std::isfinite(value) && value>=0 &&
                     !(i>=CpuMHz && value==0) ? value:missing;
    }
    pt.cores.fill(missing);
    if (available("core_mhz")) {
        const auto values=s["core_mhz"].toArray();
        for (int i=0;i<logicalCpus && i<values.size();++i) {
            const auto value=values.at(i).toDouble();
            if (std::isfinite(value) && value>0) pt.cores[i]=value;
        }
    }
    pt.loads.fill(missing);
    if (available("core_pct")) {
        const auto loads=s["core_pct"].toArray();
        for (int i=0;i<logicalCpus && i<loads.size();++i) {
            const auto value=loads.at(i).toDouble(missing);
            if (std::isfinite(value) && value>=0 && value<=fullLoad) pt.loads[i]=value;
        }
    }
    return pt;
}

QRect chart(QRect box) { return box.adjusted(labelWidth,header,-inset,-footer); }

void panel(QPainter &p,const QRect &box) {
    p.setBrush(card);
    p.setPen(grid);
    p.drawRoundedRect(QRectF(box).adjusted(.5,.5,-.5,-.5),9,9);
}

void label(QPainter &p,QRect box,const QString &title,QColor ink,int px,
           int alignment=Qt::AlignLeft,bool bold=false) {
    auto font=p.font();
    font.setPixelSize(px);
    font.setBold(bold);
    p.setFont(font);
    p.setPen(ink);
    p.drawText(box,alignment|Qt::AlignVCenter,p.fontMetrics().elidedText(title,Qt::ElideRight,box.width()));
}
}

struct DiagnosticPanel::State {
    std::deque<Point> points;
    QString boot,session;
    int segment=0;
    qint64 cursor=-1;
    std::array<QRect,plots.size()> boxes;
    QRect cores;
    void append(const QJsonObject &s) {
        const auto us=s["mono_us"].toInteger(-1);
        if (us<0) return;
        const auto id=s["boot_id"].toString(),run=s["session_id"].toString();
        const auto part=s["segment"].toInt();
        if (!points.empty() && (us<=points.back().us || boot!=id || run!=session || part!=segment)) {
            points.clear();
            cursor=-1;
        }
        boot=id;
        session=run;
        segment=part;
        points.push_back(decode(s,us));
        while (points.size()>maxSamples || us-points.front().us>windowUs) points.pop_front();
        if (cursor<points.front().us) cursor=-1;
    }
    void layout(int w,int h) {
        const int half=(w-space)/2;
        const int bottom=std::clamp(h*2/5,150,245);
        const int block=(h-bottom-2*space)/2;
        for (int i=0;i<int(boxes.size());++i)
            boxes[i]=QRect((i%2)*(half+space),(i/2)*(block+space),half,block);
        cores=QRect(0,2*(block+space),w,bottom);
    }
    int seconds() const {
        const auto elapsed=points.back().us-points.front().us;
        for (const int span:ranges) if (elapsed<=span*usPerSecond) return span;
        return spanSeconds;
    }
    int index() const {
        if (cursor<0) return int(points.size())-1;
        const auto pos=std::lower_bound(points.begin(),points.end(),cursor,
            [](const Point &pt,qint64 target){return pt.us<target;});
        if (pos==points.end()) return int(points.size())-1;
        const auto idx=int(pos-points.begin());
        return idx && cursor-points[idx-1].us<pos->us-cursor?idx-1:idx;
    }
    void drawPlot(QPainter &p,const QRect &box,const Plot &plot,const Point &selected) const {
        panel(p,box);
        const auto area=chart(box);
        const auto top=box.adjusted(inset,0,-inset,0);
        const int third=top.width()/3;
        auto section=[&](int n){return QRect(top.left()+third*n,top.top(),third,header);};
        label(p,section(0),QString("%1 · %2").arg(ui::tr(plot.title,plot.englishTitle),plot.unit),text,box.width()<460?11:13,Qt::AlignLeft,true);
        const int digits=plot.first==CpuMHz?0:1;
        label(p,section(1),QString(plot.left)+"  "+number(selected.values[plot.first],digits),plot.one,13,Qt::AlignRight,true);
        label(p,section(2),QString(plot.right)+"  "+number(selected.values[plot.second],digits),plot.two,13,Qt::AlignRight,true);
        auto cap=plot.ceiling;
        for (const auto &pt:points)
            for (auto c:{plot.first,plot.second}) cap=std::max(cap,pt.values[c]);
        cap=std::ceil(cap);
        const auto end=points.back().us;
        const auto span=seconds();
        auto x=[&](qint64 us){return area.right()-(area.width()-1)*(double(end-us)/(span*usPerSecond));};
        auto y=[&](double n){return area.bottom()-(area.height()-1)*(n/cap);};
        for (auto tick:{0.,.5,1.}) {
            const auto row=qRound(y(cap*tick));
            p.setPen(grid);
            p.drawLine(area.left(),row,area.right(),row);
            label(p,QRect(box.left(),row-7,labelWidth-6,14),number(cap*tick),muted,10,Qt::AlignRight);
        }
        label(p,QRect(area.left(),area.bottom(),area.width(),footer),QString("−%1 s").arg(span),muted,10);
        label(p,QRect(area.left(),area.bottom(),area.width(),footer),QString("−%1 s").arg(span/2),muted,10,Qt::AlignHCenter);
        label(p,QRect(area.left(),area.bottom(),area.width(),footer),points.back().time.left(8),muted,10,Qt::AlignRight);
        for (auto c:{plot.first,plot.second}) {
            QPainterPath path;
            qint64 previous=-1;
            for (const auto &pt:points) {
                if (!std::isfinite(pt.values[c])) { previous=-1; continue; }
                const QPointF here(x(pt.us),y(pt.values[c]));
                if (previous<0 || pt.us-previous>gapUs) {
                    path.moveTo(here);
                    path.lineTo(here+QPointF(.1,0));
                } else path.lineTo(here);
                previous=pt.us;
            }
            const auto color=c==plot.first?plot.one:plot.two;
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(color,1.8,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
            p.drawPath(path);
            if (std::isfinite(selected.values[c])) {
                p.setBrush(color);
                p.setPen(Qt::NoPen);
                p.drawEllipse(QPointF(x(selected.us),y(selected.values[c])),3.,3.);
            }
        }
        if (plot.first==CpuMHz) {
            p.setPen(Qt::NoPen);
            p.setBrush(alert);
            for (const auto &pt:points)
                if (pt.values[CpuMHz]<lowClockMHz)
                    p.drawEllipse(QPointF(x(pt.us),y(pt.values[CpuMHz])),2.5,2.5);
        }
        if (cursor>=0) {
            p.setPen(QPen(muted,1,Qt::DotLine));
            p.drawLine(QPointF(x(selected.us),area.top()),QPointF(x(selected.us),area.bottom()));
        }
    }
    void drawCores(QPainter &p,const Point &pt) const {
        panel(p,cores);
        const auto title=cores.adjusted(inset,2,-inset,0);
        const QString summary=ui::tr("Logische CPUs · Auslastung und Takt in MHz","Logical CPUs · Utilization and frequency in MHz");
        const QRect head(title.left(),title.top(),title.width(),coreTitle);
        label(p,head,summary,text,13,Qt::AlignLeft,true);
        if (head.width()>850)
            label(p,head,ui::tr("Rot bei CPU-Takt unter 1 GHz","Red below 1 GHz"),alert,11,Qt::AlignHCenter);
        label(p,head,ui::tr("·  kein Messwert       %1","·  no reading       %1").arg(pt.time),muted,12,Qt::AlignRight);
        const auto cells=cores.adjusted(inset,coreTitle+3,-inset,-space);
        const int w=cells.width()/columns,h=cells.height()/rowsOfCores;
        for (int i=0;i<logicalCpus;++i) {
            const int left=cells.left()+(i%columns)*w,top=cells.top()+(i/columns)*h;
            const double mhz=pt.cores[i];
            const auto color=mhz<lowClockMHz?alert:blue;
            const QRect cell(left,top,w-space,h-9);
            const bool compact=cell.width()<100;
            const auto load=pt.loads[i];
            const int idWidth=compact?16:24,clockWidth=compact?32:39;
            const auto id=QString("%1").arg(i,2,10,QChar('0'));
            label(p,cell,compact?id:"C"+id,muted,11);
            const auto use=cell.adjusted(idWidth,0,-clockWidth,0);
            const auto percent=std::isfinite(load) ? number(load)+"%" : QString("·");
            label(p,use,percent,mint,compact?10:12,Qt::AlignHCenter);
            label(p,cell,number(mhz),color,compact?11:13,Qt::AlignRight,true);
            if (std::isfinite(load)) {
                const QRect bar(left,cell.bottom()+1,cell.width(),4);
                p.fillRect(bar,grid);
                p.fillRect(bar.left(),bar.top(),qRound(bar.width()*load/fullLoad),bar.height(),mint);
            }
        }
    }
};

DiagnosticPanel::DiagnosticPanel(QWidget *parent):QWidget(parent),state_(std::make_unique<State>()) {
    setMinimumSize(760,400);
    setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setAccessibleName(ui::tr("Leistung, Temperaturen und Takt der letzten zwei Minuten","Power, temperatures and clock speeds over the last two minutes"));
    setToolTip(ui::tr("Über den Verlauf fahren oder mit den Pfeiltasten einzelne Proben auswählen. "
               "Ende zeigt die jüngste Probe. CPU-Takt ist der Median aktiver Threads der größten L3-Gruppe. "
               "00 bis 31 sind logische CPU-Nummern. Die Balken zeigen die Auslastung. Rot markiert CPU-Takte unter 1 GHz. "
               "Temperaturen liegen je Chiplet vor.",
               "Hover or use the arrow keys to select a sample. End shows the latest sample. "
               "CPU clock is the median of active threads in the largest L3 group. "
               "00 through 31 are logical CPU IDs. Bars show utilization. Red highlights CPU clocks below 1 GHz. "
               "Temperatures are shown per chiplet."));
}
DiagnosticPanel::~DiagnosticPanel()=default;
void DiagnosticPanel::push(const QJsonObject &sample) {
    state_->append(sample);
    if (isVisible() && !window()->isMinimized()) refresh();
}
void DiagnosticPanel::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    if (!window()->isMinimized()) refresh();
}
void DiagnosticPanel::setData(const Samples &rows) {
    state_->points.clear();
    state_->cursor=-1;
    for (const auto &s:rows) state_->append(s);
    refresh();
}
void DiagnosticPanel::refresh() {
    if (state_->points.empty()) setAccessibleDescription(ui::tr("Warte auf Messwerte.","Waiting for readings."));
    else {
        const auto &pt=state_->points[state_->index()];
        QStringList fields{pt.time};
        for (const auto &plot:plots) {
            fields<<QString("%1 %2 %3 %4 %5 %6").arg(ui::tr(plot.title,plot.englishTitle),plot.left,
                number(pt.values[plot.first],1),plot.right,number(pt.values[plot.second],1),plot.unit);
        }
        for (int i=0;i<logicalCpus;++i) {
            if (std::isfinite(pt.cores[i])) fields<<QString("CPU %1 %2 MHz").arg(i).arg(number(pt.cores[i]));
            if (std::isfinite(pt.loads[i])) fields<<ui::tr("CPU %1 Last %2 %","CPU %1 load %2 %").arg(i).arg(number(pt.loads[i],1));
        }
        setAccessibleDescription(fields.join(", "));
    }
    update();
}
void DiagnosticPanel::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    if (state_->points.empty()) {
        panel(p,rect());
        label(p,rect(),ui::tr("Warte auf Messwerte …","Waiting for readings …"),muted,15,Qt::AlignHCenter);
        return;
    }
    state_->layout(width(),height());
    const auto &point=state_->points[state_->index()];
    for (size_t i=0;i<plots.size();++i) state_->drawPlot(p,state_->boxes[i],plots[i],point);
    state_->drawCores(p,point);
}
void DiagnosticPanel::mouseMoveEvent(QMouseEvent *event) {
    if (state_->points.empty()) return;
    const auto pos=event->position().toPoint();
    qint64 cursor=-1;
    for (const auto &box:state_->boxes) {
        const auto area=chart(box);
        if (area.contains(pos)) {
            const auto time=state_->points.back().us-state_->seconds()*usPerSecond*(area.right()-pos.x())/(area.width()-1);
            if (time>=state_->points.front().us) cursor=time;
        }
    }
    if (state_->cursor!=cursor) {
        state_->cursor=cursor;
        refresh();
    }
}
void DiagnosticPanel::leaveEvent(QEvent *) {
    state_->cursor=-1;
    refresh();
}
void DiagnosticPanel::keyPressEvent(QKeyEvent *event) {
    if (state_->points.empty()) return QWidget::keyPressEvent(event);
    const int last=int(state_->points.size())-1;
    int index=state_->index();
    switch (event->key()) {
        case Qt::Key_Left: index=std::max(0,index-1); break;
        case Qt::Key_Right: index=std::min(last,index+1); break;
        case Qt::Key_Home: index=0; break;
        case Qt::Key_End: index=last; break;
        default: return QWidget::keyPressEvent(event);
    }
    state_->cursor=index==last?-1:state_->points[index].us;
    refresh();
}
}
