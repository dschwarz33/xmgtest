#include "view_choices.hpp"
#include "language.hpp"
#include "compareview.hpp"
#include "frames.hpp"

#include <QComboBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QGridLayout>
#include <QInputDialog>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSet>
#include <QDir>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QtConcurrentRun>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>

namespace ktc {
namespace {
constexpr int lanes=5, axisLeft=182, axisRight=36, axisTop=14, axisBottom=32;
constexpr int tickCount=4;
constexpr qint64 gapUs=2LL*maxIntervalMs*usPerMs;
constexpr double missing=std::numeric_limits<double>::quiet_NaN();
constexpr std::array colors{"#58e0c0","#ffb573"};
constexpr std::array sides{"A","B"};
enum Channel {Cpu,Gpu,Clock,CpuW,GpuW,Fan1,Fan2,Peak,Mean,Present,Fps,CpuRate,GpuRate,Count};
struct ChannelInfo { const char *key; const char *title; double scale; int precision; };
constexpr std::array<ChannelInfo,Count> info{{
    {"cpu_c","CPU · °C",100.,1},{"gpu_c","GPU · °C",100.,1},{"cpu_mhz","CPU · MHz",5500.,0},
    {"cpu_w","CPU · W",100.,1},{"gpu_w","GPU · W",150.,1},
    {"fans.ktc_xmg fan1","Lüfter 1 · U/min",6000.,0},{"fans.ktc_xmg fan2","Lüfter 2 · U/min",6000.,0},
    {"mango_peak_ms","MangoHud · Max. ms",32.,2},{"mango_mean_ms","MangoHud · Ø ms",16.,2},
    {"worst_ms","XPresent · Max. ms",32.,2},{"fps","XPresent · FPS",120.,1},
    {"cpu_throughput","CPU · MiB/s",100.,1},{"throughput","GPU · GFLOP/s",100.,1}
}};
constexpr std::array<std::array<Channel,lanes>,4> modes{{
    {Cpu,Gpu,Clock,GpuW,Fan1}, {CpuW,GpuW,Fan1,Fan2,Cpu},
    {CpuRate,GpuRate,Cpu,Gpu,Clock}, {Peak,Mean,Present,Fps,Clock}
}};

struct Point {
    std::array<double,Count> values{};
    qint64 us{};
    bool gap{};
};
struct Track {
    std::vector<Point> points;
    std::optional<qint64> marker;
    QSet<QString> profiles;
    qint64 base{};
    qint64 previousSeq{};
    int previousSegment{};
    bool imported=false;
    CaptureInfo source;
    std::shared_ptr<const FrameMapping> mapping;
    std::array<double,Count> maxima{};

    void append(const QJsonObject &row) {
        Point p;
        p.us=row["mono_us"].toInteger();
        const auto seq=row["seq"].toInteger();
        const auto segment=row["segment"].toInt();
        if (points.empty()) {
            base=p.us;
            imported=row.contains("mango_count");
        } else {
            p.gap=segment!=previousSegment || p.us-points.back().us>gapUs || seq-previousSeq!=1;
        }
        previousSeq=seq;
        previousSegment=segment;
        const auto quality=row["quality"].toObject();
        const auto fans=row["fans"].toObject();
        for (int c=0;c<Count;++c) {
            auto key=QString::fromLatin1(info[c].key);
            // Single CPU runs store their rate in throughput. Never mix
            // the memory rate with the operation rate of the GPU.
            if (c==CpuRate && !quality.contains(key) &&
                quality.value("throughput").toObject().value("unit")=="MiB/s") key="throughput";
            const auto field=quality.value(key).toObject();
            const auto v=key.startsWith("fans.") ? fans.value(key.mid(5)) : row.value(key);
            const QString unit=c==CpuRate ? QStringLiteral("MiB/s") :
                c==GpuRate ? QStringLiteral("GFLOP/s") : expectedUnit(key);
            p.values[c]=field.value("state")=="valid" && field.value("unit")==unit
                ? v.toDouble(missing) : missing;
            maxima[c]=std::max(maxima[c],p.values[c]);
        }
        for (const auto &e:row["events"].toArray()) {
            const auto event=e.toObject();
            const auto t=event.value("mono_us").toInteger(-1);
            if (!marker && event.value("kind")=="marker" && t>=base) marker=t;
        }
        profiles.insert(row["profile"].toString());
        points.push_back(p);
    }
    bool attach(FrameMapping &&frames) {
        if (imported || source.fingerprint!=frames.fingerprint || !frames.result.value("ok").toBool() ||
            frames.intervals.size()!=points.size()) return false;
        mapping=std::make_shared<const FrameMapping>(std::move(frames));
        source.host["mangohud"]=mapping->result.value("mangohud");
        imported=true;
        for (size_t i=0;i<points.size();++i) {
            const auto &interval=mapping->intervals[i];
            auto &values=points[i].values;
            values[Peak]=interval.count ? interval.peak : missing;
            values[Mean]=interval.count ? interval.sum/interval.count : missing;
            for (const auto c:{Peak,Mean}) maxima[c]=std::max(maxima[c],values[c]);
        }
        return true;
    }
    qint64 origin(bool marks) const {return marks && marker?*marker:base;}
    const Point *nearest(qint64 us) const {
        if (points.empty() || us<points.front().us || us>points.back().us) return nullptr;
        auto p=std::lower_bound(points.cbegin(),points.cend(),us,
            [](const Point &point,qint64 target){return point.us<target;});
        if (p==points.cbegin() || p->us==us) return &*p;
        if (p->gap) return nullptr;
        return p->us-us<us-(p-1)->us?&*p:&*(p-1);
    }
};

QString numeric(double value,int precision) {
    if (!std::isfinite(value)) return ui::tr("k. A.","n/a");
    return QString::number(value,'f',precision).replace('.',',');
}

class Chart final : public QWidget {
public:
    std::array<Track,2> runs;
    int mode=0;
    bool align=false;
    Chart() {
        setMinimumSize(670,310);
        setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);
        setMouseTracking(true);
        setAccessibleName(ui::tr("Messkurven A und B auf einer gemeinsamen Zeitachse","Recordings A and B on a shared timeline"));
    }
    void resetTraces() {
        traceSize={};
        update();
    }
private:
    // The cursor only changes labels. Rebuild pixel envelopes on a new
    // track, channel selection, alignment or resize, never on mouse movement.
    QSize traceSize;
    std::array<std::array<QPainterPath,lanes>,2> traces;
    int cursor=-1;
    void mouseMoveEvent(QMouseEvent *e) override {
        cursor=qRound(e->position().x());
        if (cursor<axisLeft || cursor>width()-axisRight) cursor=-1;
        update();
    }
    void leaveEvent(QEvent *) override {cursor=-1;update();}
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor("#182c39"));
        p.drawRoundedRect(rect(),12,12);
        p.setBrush(Qt::NoBrush);
        p.setPen(QColor("#c8dbe6"));
        if (runs[0].points.empty() && runs[1].points.empty()) {
            p.drawText(rect(),Qt::AlignCenter,ui::tr("Aufnahme A und B öffnen, um die Verläufe zu vergleichen.","Open recordings A and B to compare their curves."));
            return;
        }
        const bool rebuild=traceSize!=size();
        const int pixels=width()-axisLeft-axisRight;
        const int rowHeight=(height()-axisTop-axisBottom)/lanes;
        auto font=p.font();
        font.setPixelSize(12);
        p.setFont(font);
        double begin=0,end=0;
        std::array<double,Count> max{};
        for (int i=0;i<Count;++i) max[i]=info[i].scale;
        for (const auto &run:runs) {
            if (run.points.empty()) continue;
            begin=std::min(begin,double(run.points.front().us-run.origin(align)));
            end=std::max(end,double(run.points.back().us-run.origin(align)));
            for (const auto ch:modes[mode])
                max[ch]=std::max(max[ch],std::ceil(run.maxima[ch]));
        }
        const double duration=std::max(1.,end-begin);
        auto x=[&](qint64 us){return axisLeft+qRound((double(us)-begin)/duration*pixels);};
        for (int i=0;i<=tickCount;++i) {
            const int pos=axisLeft+i*pixels/tickCount;
            p.setPen(QColor("#335163"));
            p.drawLine(pos,axisTop,pos,height()-axisBottom);
            p.setPen(QColor("#aac2cf"));
            const auto sec=(begin+duration*i/tickCount)/usPerSecond;
            p.drawText(QRect(pos-axisRight,height()-axisBottom,2*axisRight,axisBottom),
                       Qt::AlignCenter,numeric(sec,duration<10*usPerSecond?2:1)+" s");
        }
        for (int l=0;l<lanes;++l) {
            const auto channel=modes[mode][l];
            const auto &spec=info[channel];
            const int y=axisTop+l*rowHeight;
            p.setPen(QColor("#36566a"));
            p.drawLine(axisLeft,y+rowHeight-1,axisLeft+pixels,y+rowHeight-1);
            p.setPen(QColor("#dce9ee"));
            p.drawText(12,y+rowHeight/2-1,channel==Fan1 ? ui::tr(spec.title,"Fan 1 · rpm") :
                channel==Fan2 ? ui::tr(spec.title,"Fan 2 · rpm") : QString::fromUtf8(spec.title));
            p.setPen(QColor("#94b1be"));
            p.drawText(QRect(axisLeft-53,y,48,14),Qt::AlignRight,numeric(max[channel],0));
            for (int side=0;side<2;++side) {
                const auto &run=runs[side];
                const auto origin=run.origin(align);
                const Point *selected=nullptr;
                if (!run.points.empty()) {
                    if (cursor<0) selected=&run.points.back();
                    else {
                        const auto t=origin+static_cast<long double>(begin)+duration*(cursor-axisLeft)/pixels;
                        if (t>=0 && t<=std::numeric_limits<qint64>::max())
                            selected=run.nearest(static_cast<qint64>(t));
                    }
                }
                const QColor color(colors[side]);
                p.setPen(color);
                p.drawText(12+side*81,y+rowHeight/2+16,
                    QString(sides[side])+"  "+numeric(selected?selected->values[channel]:missing,spec.precision));
                p.setPen(QPen(color,1.8,side?Qt::DashLine:Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
                auto &path=traces[side][l];
                if (!rebuild) {
                    p.drawPath(path);
                    continue;
                }
                path.clear();
                int column=-1;
                double low=0,high=0,last=0;
                auto flush=[&]{
                    if (column<0) return;
                    if (low==high) path.lineTo(column+0.1,last);
                    else {path.lineTo(column,low);path.lineTo(column,high);path.lineTo(column,last);}
                };
                for (const auto &pt:run.points) {
                    const double value=pt.values[channel];
                    if (pt.gap || !std::isfinite(value)) {
                        flush();
                        column=-1;
                        if (!std::isfinite(value)) continue;
                    }
                    const int next=x(pt.us-origin);
                    const double at=y+rowHeight-3-std::clamp(value/max[channel],0.,1.)*(rowHeight-8);
                    if (column==next) {
                        low=std::min(low,at);
                        high=std::max(high,at);
                    } else {
                        flush();
                        if (column<0) path.moveTo(next,at);
                        else path.lineTo(next,at);
                        column=next;
                        low=high=at;
                    }
                    last=at;
                }
                flush();
                p.drawPath(path);
            }
        }
        traceSize=size();
        for (int side=0;side<2;++side) {
            const auto &track=runs[side];
            if (!track.marker || *track.marker>track.points.back().us) continue;
            const auto pos=x(*track.marker-track.origin(align));
            p.setPen(QPen(QColor(colors[side]),1.5,Qt::DotLine));
            p.drawLine(pos,axisTop,pos,height()-axisBottom);
        }
        if (cursor>=0) {
            p.setPen(QColor("#e9eff3"));
            p.drawLine(cursor,axisTop,cursor,height()-axisBottom);
        }
    }
};

QLabel *plain() {
    auto label=new QLabel;
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    return label;
}

QString frameStats(const QJsonObject &meta,int side) {
    const auto n=meta["matched"].toInteger(-1);
    const auto slow=meta["over_33_3_ms"].toInteger(-1);
    const auto p50=meta["p50_ms"].toDouble(-1),p95=meta["p95_ms"].toDouble(-1),p99=meta["p99_ms"].toDouble(-1);
    if (meta["percentile_method"]!="nearest_rank" || n<1 || slow<0 || slow>n ||
        p50<=0 || p95<p50 || p99<p95) return {};
    return ui::tr("%1   ·   %2 Bildzeiten   ·   P50  %3 ms   ·   P95  %4 ms   ·   P99  %5 ms   ·   Über 33,3 ms   %6","%1   ·   %2 frame times   ·   P50  %3 ms   ·   P95  %4 ms   ·   P99  %5 ms   ·   Above 33.3 ms   %6")
        .arg(sides[side]).arg(n).arg(numeric(p50,2),numeric(p95,2),numeric(p99,2)).arg(slow);
}

QString differences(const Chart &chart) {
    const auto &a=chart.runs[0].source.host, &b=chart.runs[1].source.host;
    if (chart.runs[0].points.empty() || chart.runs[1].points.empty())
        return ui::tr("Zeit in Sekunden ab Aufnahmestart. Über die Kurven fahren, um Messwerte zu lesen.","Time in seconds from the start. Hover over the curves to see readings.");
    QStringList changed,unknown;
    for (const auto *key:{"cpu","gpu","board","kernel","nvidia","bios","ec","fan_driver"}) {
        if (a[key].toString().isEmpty() || b[key].toString().isEmpty()) unknown<<key;
        else if (a[key]!=b[key]) changed<<key;
    }
    if (chart.runs[0].profiles!=chart.runs[1].profiles) changed<<ui::tr("Profil","Profile");
    auto text=ui::tr("Visueller Vergleich. Gleiche Last und Umgebung sind nicht belegt.","Visual comparison. Matching loads and ambient conditions have not been verified.");
    if (!changed.isEmpty()) text+=ui::tr("   ·   Abweichend  ","   ·   Different  ")+changed.join(", ");
    if (!unknown.isEmpty()) text+=ui::tr("   ·   Unbekannt  ","   ·   Unknown  ")+unknown.join(", ");
    return text;
}
}

struct CompareView::State {
    std::array<QString,2> paths;
    std::array<QLabel*,2> names,stats;
    std::array<QPushButton*,2> attach,save;
    Chart *chart=new Chart;
    QComboBox *sync=new QComboBox,*view=new QComboBox;
    QLabel *status=plain(),*details=plain();
    QWidget *toolbar=new QWidget;
    bool working=false;
};

CompareView::CompareView(QWidget *parent,const QString &initialPath):QDialog(parent),d(std::make_unique<State>()) {
    setWindowTitle(ui::tr("XMG Thermik · Kurvenvergleich","XMG Thermik · Compare curves"));
    resize(1000,680);
    auto *layout=new QVBoxLayout(this);
    auto *tools=new QGridLayout(d->toolbar);
    tools->setContentsMargins(0,0,0,0);
    for (int side=0;side<2;++side) {
        auto *open=new QPushButton(QString(sides[side])+ui::tr(" öffnen …"," open …"));
        auto *label=plain();
        label->setStyleSheet(QString("color:%1;font-weight:600;").arg(colors[side]));
        d->names[side]=label;
        auto *attach=d->attach[side]=new QPushButton("MangoHud …");
        auto *saveButton=d->save[side]=new QPushButton(ui::tr("Kopie speichern …","Save copy …"));
        tools->addWidget(open,side,0);
        tools->addWidget(label,side,1);
        tools->addWidget(attach,side,2);
        tools->addWidget(saveButton,side,3);
        connect(open,&QPushButton::clicked,this,[this,side]{
            const auto path=QFileDialog::getOpenFileName(this,ui::tr("samples.jsonl oder Aufnahme wählen","Choose samples.jsonl or recording"),{},
                                                         ui::tr("Aufnahme (*.jsonl)","Recording (*.jsonl)"));
            if (!path.isEmpty()) {
                const QFileInfo file(path);
                const auto folder=file.absoluteDir();
                load(side,file.fileName()=="samples.jsonl" && folder.exists("metadata.json")?folder.absolutePath():path);
            }
        });
        connect(attach,&QPushButton::clicked,this,[this,side]{frames(side);});
        connect(saveButton,&QPushButton::clicked,this,[this,side]{save(side);});
    }
    tools->setColumnStretch(1,1);
    auto *view=d->view;
    view->addItems({ui::tr("Temperaturen und Takt","Temperatures and clock speed"),ui::tr("Leistung und Drehzahlen","Power and fan speeds"),
                    ui::tr("Durchsatz von CPU und GPU","CPU and GPU throughput"),ui::tr("Bildzeiten und Takt","Frame times and clock speed")});
    d->sync->addItem(ui::tr("Ab Aufnahmestart","From recording start"));
    connect(view,&QComboBox::currentIndexChanged,this,[this](int mode){
        d->chart->mode=mode;
        d->chart->resetTraces();
    });
    connect(d->sync,&QComboBox::currentIndexChanged,this,[this](int index){
        d->chart->align=index==1;
        d->chart->resetTraces();
    });
    auto *bar=new QHBoxLayout;
    ui::ViewChoice::remember(view,"comparison-display");
    bar->addWidget(view);
    bar->addWidget(d->sync);
    auto *legend=new QLabel(ui::tr("A   Durchgezogen      B   Gestrichelt","A   Solid      B   Dashed"));
    bar->addStretch();
    bar->addWidget(legend);
    layout->addWidget(d->toolbar);
    layout->addLayout(bar);
    layout->addWidget(d->chart,1);
    for (int side=0;side<2;++side) {
        auto *stats=d->stats[side]=plain();
        stats->setStyleSheet(QString("color:%1;").arg(colors[side]));
        stats->setToolTip(ui::tr("Alle zugeordneten Bildzeiten der jeweiligen Aufnahme. Rang aufgerundet, ohne Interpolation.","All matching frame times in the recording. Ranks rounded up without interpolation."));
        layout->addWidget(stats);
    }
    layout->addWidget(d->details);
    layout->addWidget(d->status);
    d->status->setStyleSheet("color:#8bd9d3;");
    refresh();
    if (!initialPath.isEmpty()) {
        const QFileInfo file(initialPath);
        const auto folder=file.absoluteDir();
        load(0,file.fileName()=="samples.jsonl" && folder.exists("metadata.json")?folder.absolutePath():initialPath);
    }
}

CompareView::~CompareView()=default;
void CompareView::done(int result) {
    if (!d->working) QDialog::done(result);
}

void CompareView::busy(bool active,const QString &message) {
    d->working=active;
    d->toolbar->setEnabled(!active);
    d->status->setText(message);
}

void CompareView::refresh() {
    for (int side=0;side<2;++side) {
        const auto &run=d->chart->runs[side];
        const bool loaded=!run.points.empty();
        const auto meta=run.source.host.value("mangohud").toObject();
        const bool imported=run.imported;
        const auto file=QFileInfo(d->paths[side]).fileName();
        auto text=loaded ? ui::tr("%1   ·   %2 Punkte","%1   ·   %2 samples").arg(file.left(36)).arg(run.points.size()) :
            side?ui::tr("B   Vergleichslauf","B   Comparison"):ui::tr("A   Referenz","A   Reference");
        if (imported) text+=ui::tr("   ·   MangoHud manuell   %1 ms","   ·   MangoHud manual offset   %1 ms").arg(meta.value("offset_ms").toInteger());
        const auto stats=imported?frameStats(meta,side):QString();
        d->stats[side]->setText(stats);
        d->stats[side]->setVisible(!stats.isEmpty());
        d->names[side]->setText(text);
        d->names[side]->setToolTip(d->paths[side].toHtmlEscaped());
        d->attach[side]->setEnabled(loaded && !imported);
        d->save[side]->setEnabled(imported);
    }
    const bool markers=d->chart->runs[0].marker && d->chart->runs[1].marker;
    if (markers && d->sync->count()==1) d->sync->addItem(ui::tr("An erster Markierung ausrichten","Align first marker"));
    if (!markers && d->sync->count()>1) d->sync->removeItem(1);
    d->details->setText(differences(*d->chart));
    d->chart->resetTraces();
}

void CompareView::load(int side,const QString &path) {
    if (d->working) return;
    busy(true,ui::tr("Aufnahme wird geprüft …","Checking recording …"));
    auto *watch=new QFutureWatcher<Track>(this);
    connect(watch,&QFutureWatcher<Track>::finished,this,[this,watch,side,path]{
        watch->deleteLater();
        auto run=watch->future().takeResult();
        if (!run.source.error.isEmpty()) {busy(false,run.source.error);return;}
        d->chart->runs[side]=std::move(run);
        d->paths[side]=path;
        refresh();
        busy(false,ui::tr("Die Zeitachsen sind relativ. Fehlende Messwerte bleiben als Lücken sichtbar.","Times are relative. Gaps indicate missing readings."));
    });
    watch->setFuture(QtConcurrent::run([path]{
        Track run;
        run.source=scanCapture(path,[&run](const QJsonObject &row){run.append(row);});
        return run;
    }));
}

void CompareView::frames(int side) {
    const auto file=QFileDialog::getOpenFileName(this,ui::tr("MangoHud-Rohdatei wählen","Choose raw MangoHud file"),{},"CSV (*.csv)");
    if (file.isEmpty()) return;
    bool ok=false;
    const auto offset=QInputDialog::getInt(this,ui::tr("Beginn der MangoHud-Aufzeichnung","Start of MangoHud recording"),
        ui::tr("Abstand in ms zum ersten Thermik-Messpunkt. Ein positiver Wert bedeutet später.\nNur bestätigen, wenn Start und Zuordnung bekannt sind. 0 bedeutet gleichzeitig.","Offset in ms from the first Thermik reading. Positive means later and 0 means simultaneous.\nConfirm only if you know the start and matching recording."),
        0,-maxFrameOffsetMs,maxFrameOffsetMs,1,&ok);
    if (!ok) return;
    busy(true,ui::tr("Bildzeiten werden geprüft …","Checking frame times …"));
    auto *watch=new QFutureWatcher<FrameMapping>(this);
    connect(watch,&QFutureWatcher<FrameMapping>::finished,this,[this,watch,side]{
        watch->deleteLater();
        auto mapping=watch->future().takeResult();
        const auto message=mapping.result.value("message").toString();
        if (mapping.result.value("ok").toBool()) {
            if (!d->chart->runs[side].attach(std::move(mapping))) {
                busy(false,ui::tr("Die Bildzeiten passen nicht mehr zur Aufnahme.","Frame times no longer match the recording."));
                return;
            }
            d->view->setCurrentIndex(d->view->count()-1);
            refresh();
        }
        busy(false,message);
    });
    const auto &track=d->chart->runs[side];
    watch->setFuture(QtConcurrent::run([path=d->paths[side],id=track.source.fingerprint,file,offset]{
        return mapFrames(path,id,file,offset);
    }));
}

void CompareView::save(int side) {
    const auto dest=QFileDialog::getSaveFileName(this,ui::tr("Neuen Ordner für die Kopie benennen","Name the new folder for the copy"),{}, {},
                                                  nullptr,QFileDialog::DontConfirmOverwrite);
    if (dest.isEmpty()) return;
    busy(true,ui::tr("Neue Aufnahme wird gespeichert …","Saving new recording …"));
    auto *watch=new QFutureWatcher<QString>(this);
    connect(watch,&QFutureWatcher<QString>::finished,this,[this,watch]{
        watch->deleteLater();
        const auto error=watch->result();
        busy(false,error.isEmpty()?ui::tr("Neue Aufnahme mit Bildzeiten gespeichert.","New recording with frame times saved."):error);
    });
    const auto &track=d->chart->runs[side];
    watch->setFuture(QtConcurrent::run([path=d->paths[side],id=track.source.fingerprint,
                                       mapping=track.mapping,dest]{
        return saveFrameCopy(path,id,mapping.get(),dest);
    }));
}
}
