#include "net_view.hpp"
#include "net_view_limits.h"
#include "net_address.h"
#include "language.hpp"
#include "sampleclock.hpp"

#include <QDateTime>
#include <QFrame>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <deque>

namespace ktc::netdiag {
namespace {
using namespace view_limits;
using namespace std::chrono;
QString unknown() {return ui::tr("k. A.","n/a");}

QString measured(const QJsonValue &v,const QString &unit={},int decimals=0) {
    if (!v.isDouble() || !std::isfinite(v.toDouble()) || v.toDouble()<0) return unknown();
    auto n=decimals==0 && v.toInteger(-1)>=0 ? QString::number(v.toInteger()) :
        QString::number(v.toDouble(),'f',decimals);
    if (!ui::english.load(std::memory_order_relaxed)) n.replace('.',',');
    return n+unit;
}

QString rate(QJsonValue val) {
    if (!val.isDouble() || val.toDouble()<0) return unknown();
    auto n=val.toDouble();
    for (auto unit:{" B/s"," kB/s"," MB/s"}) {
        if (n<rateScale) return measured(n,unit,digits);
        n/=rateScale;
    }
    return measured(n," GB/s",digits);
}

QString elapsed(const QJsonValue &v) {
    const auto seconds=v.toInteger(-1);
    if (seconds<0) return unknown();
    const auto minutes=seconds/sexagesimal;
    return QString("%1:%2:%3").arg(minutes/sexagesimal)
        .arg(minutes%sexagesimal,2,10,QChar('0')).arg(seconds%sexagesimal,2,10,QChar('0'));
}

QString route(const QJsonValue &v) {
    if (v=="direct") return ui::tr("direkt","direct");
    if (v=="gateway") return "Gateway";
    if (v=="tunnel") return "Tunnel";
    if (v=="none") return ui::tr("keine Route","no route");
    return unknown();
}

QString linkType(const QJsonObject &net) {
    const auto t=net["type"];
    QString name=t=="wifi" ? ui::tr("WLAN","Wi-Fi") :
        t=="ethernet" ? QStringLiteral("Ethernet") : t=="vpn" ? QStringLiteral("VPN") :
        t=="other" ? ui::tr("Andere","Other") : unknown();
    if (net["vpn"]==true && t!="vpn") name+=" + VPN";
    return name;
}

QString diagnosis(const QJsonValue &code) {
    if (code=="both") return ui::tr("Gemeinsamer Weg auffällig, Ursache offen","Shared path affected, cause unclear");
    if (code=="reference") return ui::tr("Referenz oder weiterer Übertragungsweg auffällig","Reference or onward path affected");
    if (code=="silent") return ui::tr("Gateway liefert keine Echo-Antwort","No echo reply from gateway");
    if (code=="delayed") return ui::tr("Messworker verspätet. Zeitliche Zuordnung eingeschränkt.","Worker delayed. Timing uncertain.");
    if (code=="frame") return ui::tr("Bildzeitspitze. Keine gleichzeitige Netzauffälligkeit erfasst.","Frame spike. No network anomaly observed at the same time.");
    if (code=="local") return ui::tr("Lokales Verbindungsereignis","Local connection event");
    return {};
}

QString eventLabel(const QJsonValue &v) {
    if (v=="disconnect") return ui::tr("Verbindung unterbrochen","Disconnected");
    if (v=="connect") return ui::tr("Verbunden","Connected");
    if (v=="roam") return ui::tr("Zugangspunkt gewechselt","Access point changed");
    if (v=="route") return ui::tr("Route geändert","Route changed");
    if (v=="reset") return ui::tr("Zähler zurückgesetzt","Counter reset");
    if (v=="link") return ui::tr("Verbindung gewechselt","Connection changed");
    if (v=="overflow") return ui::tr("Netzwerkproben fehlen","Network samples missing");
    if (v=="rejected") return ui::tr("Zielweg konnte nicht bestätigt werden","Target route could not be verified");
    if (v=="stopped") return ui::tr("Verbindungstest angehalten","Connection test stopped");
    if (v=="suspend") return ui::tr("Standby","Suspend");
    return {};
}

QString formatStats(const QJsonObject &stats,qint64 extraMs) {
    if (stats.isEmpty()) return ui::tr("Paketverlust (Echo) erst mit Verbindungstest","Echo packet loss requires a connection test");
    QStringList lines;
    const auto quote=measured(stats["echo_loss_pct"]," %",digits);
    if (stats["decided"].toInt()>0)
        lines<<ui::tr("Paketverlust (Echo) %1   ·   %2/%3 ohne Antwort","Echo packet loss %1   ·   %2/%3 unanswered")
            .arg(quote,measured(stats["unanswered"]),measured(stats["decided"]));
    else lines<<ui::tr("Paketverlust (Echo) noch offen","Echo packet loss pending");
    if (stats["error"].toInteger()>0) lines<<ui::tr("Lokaler Fehler. Test hier nicht verfügbar.","Local error. Test unavailable here.");
    const auto age=stats["last_age_ms"].toInteger(-1);
    const auto sum=age>=0 && age<=duration_cast<milliseconds>(history).count() ? age+extraMs : -1;
    if (stats["timeouts"].toInt()>0 && stats["on_time"]==0 && stats["late"]==0 && stats["unreachable"].toInt()==0)
        lines<<ui::tr("Keine Echo-Antwort","No echo reply");
    else if (sum>=0 && sum<duration_cast<milliseconds>(history).count() && stats["last_ms"].isDouble())
        lines<<ui::tr("Letzte RTT %1 vor %2","Last RTT %1, %2 ago")
            .arg(measured(stats["last_ms"]," ms",digits),measured(sum," ms"));
    else lines<<ui::tr("Keine gültige RTT","No valid RTT");
    lines<<ui::tr("Median %1   ·   P95 %2   ·   Max %3","Median %1   ·   P95 %2   ·   Max %3")
        .arg(measured(stats["median_ms"]," ms",digits),measured(stats["p95_ms"]," ms",digits),measured(stats["max_ms"]," ms",digits));
    lines<<ui::tr("Ø absolute Änderung %1   ·   %2 Paare","Mean absolute change %1   ·   %2 pairs")
        .arg(measured(stats["mean_abs_step_ms"]," ms",digits),measured(stats["adjacent_pairs"]));
    lines<<ui::tr("%1 Versuche   ·   %2 rechtzeitig   ·   %3 offen","%1 attempts   ·   %2 on time   ·   %3 pending")
        .arg(measured(stats["count"]),measured(stats["on_time"]),measured(stats["pending"]));
    lines<<ui::tr("Frist überschritten %1/%2   ·   davon verspätet %3","Timeouts %1/%2   ·   including %3 late")
        .arg(measured(stats["timeouts"]),measured(stats["decided"]),measured(stats["late"]));
    lines<<ui::tr("Unerreichbar %1   ·   Lokal fehlerhaft %2","Unreachable %1   ·   Local errors %2")
        .arg(measured(stats["unreachable"]),measured(stats["local_errors"]));
    lines<<ui::tr("Abbruch %1   ·   Zeit unsicher %2","Cancelled %1   ·   Timing uncertain %2")
        .arg(measured(stats["cancelled"]),measured(stats["uncertain"]));
    return lines.join('\n');
}

struct ObservationPoint {
    qint64 timestamp;
    double value;
    qint64 segment;
};
struct HistoryPoint {
    qint64 at;
    ObservationPoint signal;
    ObservationPoint gateway;
    ObservationPoint reference;
};
struct EventPoint {
    qint64 at;
    QString label;
};
ObservationPoint reading(qint64 stamp,qint64 cursor,const QJsonValue &v,qint64 segment) {
    if (stamp<=0 || stamp>cursor || !v.isDouble() || v.toDouble()<0 || !std::isfinite(v.toDouble()))
        return {0,0,segment};
    return {stamp,v.toDouble(),segment};
}

// Chart data is derived only from the existing samples. Never paint stale RTTs
// at the current cursor or join points across network or test segments.
class NetworkPlot final : public QWidget {
    std::deque<HistoryPoint> points;
    std::deque<EventPoint> changes;
    qint64 cursor=0;
public:
    NetworkPlot() {
        setMinimumHeight(plotHeight);
        setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);
    }
    void clear() {
        points.clear();
        changes.clear();
        cursor=0;
    }
    void append(const QJsonObject &net,qint64 rowUs,const QString &time,const QJsonArray &stamps) {
        const auto test=net["test"].toObject();
        const auto at=net["mono_us"].toInteger();
        cursor=rowUs;
        const auto start=cursor-duration_cast<microseconds>(history).count();
        while (!points.empty() && points.front().at<=start) points.pop_front();
        while (!changes.empty() && changes.front().at<=start) changes.pop_front();
        const auto record=[&](const QJsonValue &code,qint64 when) {
            const auto label=eventLabel(code);
            if (when<=start || when<=0 || when>cursor || label.isEmpty()) return;
            const auto date=QDateTime::fromString(time,Qt::ISODateWithMs);
            const auto stamp=date.isValid()?date.addMSecs(-sample_clock::millis(cursor-when)).toLocalTime()
                .toString("HH:mm:ss.zzz"):QString::number(sample_clock::millis(when))+" ms";
            if (!changes.empty() && changes.back().at==when)
                changes.back().label+=", "+label;
            else changes.push_back({when,stamp+"   "+label});
            if (changes.size()>limits::chartRows) changes.pop_front();
        };
        const auto codes=net["events"].toArray();
        for (int i=0;i<std::min<qsizetype>(codes.size(),eventLimit);++i)
            if (stamps.empty() || codes[i]=="overflow") record(codes[i],at);
        for (int i=0;i<std::min<qsizetype>(stamps.size(),eventLimit);++i) {
            const auto entry=stamps[i].toObject();
            record(entry["code"],entry["at"].toInteger(-1));
        }
        if (at>start && at>0 && at<=cursor) {
            const auto echo=[&](const char *name) {
                const auto role=test[name].toObject();
                return reading(role["last_us"].toInteger(),cursor,role["last_ms"],test["segment"].toInteger());
            };
            const auto strength=net["strength_pct"];
            auto wifi=reading(at,cursor,strength,net["segment"].toInteger());
            if (strength.toDouble()>fullSignal || net["state"]!="valid") wifi.timestamp=0;
            // Active RTT publications may be newer than the shared passive poll.
            if (points.empty() || at>=points.back().at)
                points.push_back({at,wifi,echo("gateway"),echo("reference")});
            if (points.size()>limits::chartRows) points.pop_front();
        }
    }
    QString lastEvent() const {
        return changes.empty()?QString{}:changes.back().label;
    }

    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        const QColor dim("#aac2cf"),green("#58e0c0"),purple("#d1a4ff"),blue("#91c4ff"),amber("#ffb573");
        p.fillRect(rect(),QColor("#152935"));
        const int span=width()-2*gutter;
        const int lane=(height()-header-footer-laneGap)/2;
        if (span<=0 || lane<=0) return;
        const int lower=header+lane+laneGap;
        const auto legend=[&](int index,QString title,QColor color) {
            p.setPen(color);
            const int column=span/divisions;
            p.drawText(QRect{gutter+column*index,0,column,header},Qt::AlignCenter,
                p.fontMetrics().elidedText(title,Qt::ElideRight,column));
        };
        legend(0,ui::tr("WLAN-Signal","Wi-Fi signal"),green);
        legend(1,"Gateway",blue);
        legend(2,ui::tr("Referenz","Reference"),purple);
        legend(3,ui::tr("Ereignis","Event"),amber);
        auto maxRtt=minimumScaleMs;
        for (const auto &pt:points) maxRtt=std::max({maxRtt,pt.gateway.value,pt.reference.value});
        maxRtt=std::ceil(maxRtt);
        p.setPen(dim);
        const auto axis=[&](int y,const QString &top,const QString &bottom) {
            const QRect bounds(0,y,gutter,lane);
            p.drawText(bounds,Qt::AlignHCenter|Qt::AlignTop,top);
            p.drawText(bounds,Qt::AlignHCenter|Qt::AlignBottom,bottom);
        };
        axis(header,"100 %","0 %");
        axis(lower,measured(maxRtt)+" ms","0 ms");
        for (int tick=0;tick<=divisions;++tick) {
            const int x=gutter+tick*span/divisions;
            p.setPen(QColor("#2d4858"));
            p.drawLine(x,header,x,lower+lane);
            p.setPen(dim);
            p.drawText(QRect{x-gutter,lower+lane,2*gutter,footer},Qt::AlignCenter,
                       QString::number(history.count()*(tick-divisions)/divisions)+" s");
        }
        const auto x=[&](qint64 at) {
            return gutter+span*(1.-double(cursor-at)/duration_cast<microseconds>(history).count());
        };
        p.setPen(QColor("#446274"));
        for (auto y:{header,header+lane,lower,lower+lane}) p.drawLine(gutter,y,gutter+span,y);
        if (std::none_of(points.begin(),points.end(),[](const HistoryPoint &point) {
                return point.gateway.timestamp || point.reference.timestamp;
            })) {
            p.setPen(dim);
            p.drawText(QRect(gutter,lower,span,lane),Qt::AlignCenter,
                       ui::tr("Keine gültigen Laufzeiten","No valid round-trip times"));
        }
        p.setClipRect(gutter-stroke,header-stroke,span+2*stroke,height()-header-footer+2*stroke);
        p.setPen(QPen(amber,stroke,Qt::DashLine));
        for (const auto &point:changes)
            p.drawLine(QPointF(x(point.at),header),QPointF(x(point.at),lower+lane));
        p.setRenderHint(QPainter::Antialiasing);
        const auto plot=[&](auto key,int top,double cap,QColor color) {
            p.setPen(QPen(color,stroke,Qt::SolidLine,Qt::RoundCap));
            QPointF previous;
            qint64 stamp=0,segment=0;
            for (const auto &pt:points) {
                const auto &ob=pt.*key;
                if (!ob.timestamp) {stamp=0;continue;}
                if (ob.timestamp==stamp) continue;
                const QPointF current(x(ob.timestamp),top+lane*(1.-ob.value/cap));
                if (stamp && segment==ob.segment && ob.timestamp>stamp &&
                    ob.timestamp-stamp<duration_cast<microseconds>(lineGap).count())
                    p.drawLine(previous,current);
                else p.drawPoint(current);
                stamp=ob.timestamp;
                segment=ob.segment;
                previous=current;
            }
        };
        plot(&HistoryPoint::signal,header,fullSignal,green);
        plot(&HistoryPoint::gateway,lower,maxRtt,blue);
        plot(&HistoryPoint::reference,lower,maxRtt,purple);
    }
};

QLabel *label(const char *role="sub") {
    auto *widget=new QLabel;
    widget->setObjectName(role);
    widget->setTextFormat(Qt::PlainText);
    widget->setWordWrap(true);
    return widget;
}
}

class NetworkView::State {
public:
    // Only the GUI thread may transition this command gate. A synchronous
    // acceptance reserves ownership until a matching producer snapshot.
    enum class Phase {Idle,Confirming,Starting,Running,Stopping};
    Phase phase=Phase::Idle;
    bool local=false,replay=false,awaiting=false;
    quint64 pending=0,epoch=0;
    qint64 rowUs=0,expiryMs=0,arrivedMs=0,deliveryMs=0;
    QString gateway,session,boot;
    QJsonObject network,systemSample;
    QPointer<QMessageBox> dialog;
    QLabel *link=label("heading"),*traffic=label(),*details=label(),*routes=label();
    QLabel *system=label(),*event=label(),*hint=label("notice"),*status=label("heading"),*message=label();
    QLabel *gatewayStats=label(),*referenceStats=label(),*target=label();
    QLineEdit *reference=new QLineEdit;
    QPushButton *start=new QPushButton(ui::tr("Verbindungstest starten …","Start connection test …"));
    QPushButton *stop=new QPushButton(ui::tr("Test stoppen","Stop test"));
    QPushButton *mark=new QPushButton(ui::tr("Vorfall markieren","Mark incident"));
    NetworkPlot *plot=new NetworkPlot;
    QTimer expiry;

    bool fresh() const {
        if (network.isEmpty() || network["state"]=="stale") return false;
        const auto now=sample_clock::bootMs();
        return replay || (now>=arrivedMs && arrivedMs>=0 && now<expiryMs);
    }
    bool currentLink() const {
        return local && !replay && fresh() && epoch && network["state"]=="valid" &&
            network["segment"].toInteger()==qint64(epoch) && network["gateway_known"].toBool()==!gateway.isEmpty();
    }
    bool ready() const {return currentLink() && network["phase"]=="idle";}
    bool admissible(const QString &ref) const {
        return ready() && (!ref.isEmpty() || !gateway.isEmpty()) &&
            (ref.isEmpty() || (validReference(ref) &&
             (gateway.isEmpty() || !QHostAddress(ref).isEqual(QHostAddress(gateway)))));
    }
    void controls() {
        const bool canControl=local && !replay;
        const bool idle=phase==Phase::Idle;
        mark->setVisible(canControl);
        target->setVisible(canControl);
        reference->setVisible(canControl);
        start->setVisible(canControl);
        stop->setVisible(canControl);
        reference->setEnabled(canControl && idle);
        start->setEnabled(idle && admissible(reference->text()));
        stop->setText(phase==Phase::Starting ? ui::tr("Start zurückziehen","Withdraw start") :
                                             ui::tr("Test stoppen","Stop test"));
        stop->setEnabled(canControl && !awaiting && (phase==Phase::Starting || phase==Phase::Running));
        mark->setEnabled(canControl && rowUs>0);
    }
};

NetworkView::NetworkView(QWidget *parent):QWidget(parent),state_(std::make_unique<State>()) {
    auto &s=*state_;
    auto *layout=new QVBoxLayout(this);
    auto *top=new QHBoxLayout;
    top->addWidget(s.link,1);
    top->addWidget(s.mark);
    layout->addLayout(top);
    layout->addWidget(s.traffic);
    layout->addWidget(s.details);
    layout->addWidget(s.routes);
    layout->addWidget(s.plot,1);
    layout->addWidget(s.system);
    layout->addWidget(s.event);
    layout->addWidget(s.hint);
    layout->addWidget(s.status);
    auto *actions=new QHBoxLayout;
    actions->addWidget(s.target,1);
    s.reference->setObjectName("netReference");
    s.reference->setPlaceholderText(ui::tr("Optional eine Referenz-IP","Optional reference IP"));
    s.reference->setAccessibleName(ui::tr("Referenzadresse","Reference address"));
    // Keep one excess character so truncation cannot produce a valid destination.
    s.reference->setMaxLength(maxAddressChars+1);
    s.reference->setClearButtonEnabled(true);
    actions->addWidget(s.reference,1);
    s.start->setObjectName("netStart");
    s.stop->setObjectName("netStop");
    s.mark->setObjectName("netMark");
    actions->addWidget(s.start);
    actions->addWidget(s.stop);
    layout->addLayout(actions);
    layout->addWidget(s.message);
    auto *summary=new QHBoxLayout;
    const auto column=[&](const QString &title,QLabel *body) {
        auto *card=new QFrame;
        card->setObjectName("box");
        auto *box=new QVBoxLayout(card);
        auto *heading=label("notice");
        heading->setText(title);
        box->addWidget(heading);
        body->setWordWrap(false);
        box->addWidget(body);
        box->addStretch();
        summary->addWidget(card,1);
    };
    column("Gateway",s.gatewayStats);
    column(ui::tr("Referenz","Reference"),s.referenceStats);
    layout->addLayout(summary);
    auto *note=label();
    note->setText(ui::tr("Lokale Drops und fehlende Echo-Antworten belegen keinen Paketverlust einer Anwendung. Kurze Ereignisse zwischen Abfragen können fehlen.",
                         "Local drops and missing echo replies do not prove application packet loss. Brief events between samples may go unseen."));
    layout->addWidget(note);
    s.expiry.setSingleShot(true);
    s.expiry.setTimerType(Qt::PreciseTimer);
    connect(&s.expiry,&QTimer::timeout,this,&NetworkView::render);
    connect(s.reference,&QLineEdit::textChanged,this,[this] {
        auto &current=*state_;
        current.message->clear();
        if (current.dialog) current.dialog->reject();
        else render();
    });
    connect(s.start,&QPushButton::clicked,this,&NetworkView::preview);
    connect(s.stop,&QPushButton::clicked,this,&NetworkView::requestStop);
    connect(s.mark,&QPushButton::clicked,this,[this] {
        if (state_->local && !state_->replay && state_->rowUs>0) emit markRequested();
    });
    render();
}

NetworkView::~NetworkView()=default;

void NetworkView::setReplay(bool enabled) {
    auto &s=*state_;
    s.replay=enabled;
    s.expiry.stop();
    s.rowUs=0;
    s.network={};
    s.systemSample={};
    s.plot->clear();
    s.phase=State::Phase::Idle;
    s.pending=0;
    s.awaiting=false;
    setControl(false);
}

void NetworkView::setControl(bool local) {
    auto &s=*state_;
    s.local=local && !s.replay;
    if (!s.local) {
        s.gateway.clear();
        s.epoch=0;
        s.reference->clear();
    }
    render();
}

void NetworkView::setGateway(const QString &gateway,quint64 epoch) {
    auto &s=*state_;
    if (!s.local || (s.epoch==epoch && s.gateway==gateway)) return;
    s.epoch=epoch;
    s.gateway=validReference(gateway)?gateway:QString{};
    if (s.dialog) s.dialog->reject();
    else render();
}

void NetworkView::preview() {
    auto &s=*state_;
    const auto reference=s.reference->text();
    if (s.phase!=State::Phase::Idle || !s.admissible(reference)) return;
    s.phase=State::Phase::Confirming;
    const auto epoch=s.epoch;
    const auto gateway=s.gateway;
    const auto session=s.session;
    s.message->clear();
    s.controls();
    auto *box=new QMessageBox(this);
    s.dialog=box;
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setWindowTitle(ui::tr("Verbindungstest bestätigen","Confirm connection test"));
    box->setTextFormat(Qt::PlainText);
    QStringList targets;
    if (!gateway.isEmpty()) targets<<"Gateway   "+gateway;
    if (!reference.isEmpty()) targets<<ui::tr("Referenz   ","Reference   ")+reference;
    box->setText(targets.join('\n'));
    box->setInformativeText(ui::tr("Eine Echo-Anfrage je Sekunde und Ziel mit einer Sekunde Antwortfrist. Jetzt starten?",
                                   "One echo request per second per target with a one-second deadline. Start now?"));
    box->setStandardButtons(QMessageBox::Yes|QMessageBox::Cancel);
    box->setDefaultButton(QMessageBox::Cancel);
    connect(box,&QDialog::finished,this,[this,box,reference,gateway,epoch,session](int answer) {
        auto &current=*state_;
        if (current.dialog!=box) return;
        current.dialog=nullptr;
        if (current.phase!=State::Phase::Confirming) return;
        if (answer!=QMessageBox::Yes || current.epoch!=epoch || current.gateway!=gateway ||
            current.session!=session || current.reference->text()!=reference || !current.admissible(reference)) {
            current.phase=State::Phase::Idle;
            render();
            return;
        }
        current.phase=State::Phase::Starting;
        current.awaiting=true;
        current.controls();
        emit startRequested(epoch,gateway,reference);
    });
    box->open();
}

void NetworkView::requestStop() {
    auto &s=*state_;
    if (!s.local || s.replay || s.awaiting ||
        (s.phase!=State::Phase::Running && s.phase!=State::Phase::Starting)) return;
    s.phase=State::Phase::Stopping;
    s.awaiting=true;
    s.message->clear();
    s.controls();
    emit stopRequested();
}

void NetworkView::accepted(bool ok,quint64 command) {
    auto &s=*state_;
    if (!s.awaiting) return;
    s.awaiting=false;
    if (ok) s.pending=std::max(s.pending,command);
    else {
        s.phase=s.phase==State::Phase::Starting ? State::Phase::Idle :
                s.network["phase"]=="running" ? State::Phase::Running : State::Phase::Starting;
        s.message->setText(ui::tr("Auftrag nicht angenommen. Verbindung und Ziele prüfen.",
                                  "Request declined. Check connection and targets."));
    }
    render();
}

void NetworkView::replayRange(const QList<QJsonObject> &rows) {
    if (!state_->replay) return;
    state_->plot->clear();
    if (rows.isEmpty()) ingest({});
    else for (const auto &row:rows) ingest(row);
    render();
}

void NetworkView::updateSample(const QJsonObject &sample) {
    ingest(sample);
    if (isVisible() && !window()->isMinimized()) render();
    else if (state_->dialog) state_->dialog->reject();
}

void NetworkView::ingest(const QJsonObject &sample) {
    auto &s=*state_;
    const auto row=sample["mono_us"].toInteger(-1);
    const auto session=sample["session_id"].toString(),boot=sample["boot_id"].toString();
    const auto freshSession=s.session!=session || s.boot!=boot;
    if (!s.replay && row>0 && row<=s.rowUs && (!freshSession || s.boot==boot)) return;
    if (!s.replay && row<=0) {
        // Loss of a sample must not revoke a pending or active test in the view.
        s.network={};
        s.expiry.stop();
        return;
    }
    if (freshSession || row<s.rowUs) {
        s.plot->clear();
        s.session=session;
        s.boot=boot;
        s.pending=0;
        s.awaiting=false;
        s.phase=State::Phase::Idle;
        if (s.dialog) s.dialog->reject();
    }
    s.rowUs=row;
    s.systemSample=sample;
    s.network=sample["network"].toObject();
    const auto captured=s.network["mono_us"].toInteger(-1);
    if (captured<=0 || captured>row) s.network={};
    s.plot->append(s.network,std::max<qint64>(0,row),sample["time"].toString(),
                   sample["network_events"].toArray());
    if (s.replay) return;
    s.arrivedMs=sample_clock::bootMs();
    s.expiry.stop();
    s.expiryMs=0;
    if (!s.network.isEmpty()) {
        const auto now=sample_clock::readUs(CLOCK_MONOTONIC);
        s.deliveryMs=now>=row?sample_clock::millis(now-row):0;
        const auto age=s.network["max_age_ms"].toInt(int(freshness.count()));
        if (s.arrivedMs>=0 && age>0 && age<=freshness.count() && now>=row) {
            const auto remaining=age-sample_clock::millis(now-captured);
            if (remaining>0) {
                s.expiryMs=s.arrivedMs+remaining;
                s.expiry.start(int(remaining));
            }
        }
        const auto reported=s.network["command"].toInteger();
        const auto phase=s.network["phase"];
        if (!s.awaiting && s.phase!=State::Phase::Confirming && reported>=0 && quint64(reported)>=s.pending) {
            s.pending=quint64(reported);
            if (phase=="idle") s.phase=State::Phase::Idle;
            else if (phase=="running") s.phase=State::Phase::Running;
            else if (phase=="starting") s.phase=State::Phase::Starting;
            else if (phase=="stopping") s.phase=State::Phase::Stopping;
        }
    }
}

void NetworkView::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    render();
}

void NetworkView::render() {
    auto &s=*state_;
    s.controls();
    s.plot->update();
    if (s.dialog && !s.admissible(s.reference->text())) {
        s.dialog->reject();
        return;
    }
    const auto &net=s.network;
    const auto state=net["state"];
    const bool fresh=s.fresh();
    const auto extraMs=s.replay || !fresh ? 0 : sample_clock::bootMs()-s.arrivedMs+s.deliveryMs;
    const auto test=fresh?net["test"].toObject():QJsonObject{};
    auto set=[](QLabel *field,const QString &v) {
        field->setVisible(!v.isEmpty());
        field->setText(v);
    };
    if (fresh && state=="valid") {
        const auto age=sample_clock::millis(s.rowUs-net["mono_us"].toInteger())+extraMs;
        const auto duration=net["connected_s"].toInteger(-1)>=0 ?
            ui::tr("Verbunden seit mindestens %1","Connected for at least %1").arg(elapsed(net["connected_s"])) :
            ui::tr("Dauer unbekannt","Duration unknown");
        s.link->setText(ui::tr("%1   ·   %2   ·   Alter %3 ms","%1   ·   %2   ·   Age %3 ms")
                       .arg(linkType(net),duration,QString::number(age)));
        s.traffic->setText(ui::tr("Empfang %1   ·   Senden %2   ·   Drops ↓/↑ %3/%4   ·   Fehler ↓/↑ %5/%6   ·   Intervall %7",
                                  "Receive %1   ·   Send %2   ·   Drops ↓/↑ %3/%4   ·   Errors ↓/↑ %5/%6   ·   Interval %7")
            .arg(rate(net["rx_Bps"]),rate(net["tx_Bps"]),measured(net["rx_drops"]),measured(net["tx_drops"]),
                 measured(net["rx_errors"]),measured(net["tx_errors"]),
                 net["interval_us"].isDouble()?measured(sample_clock::millis(net["interval_us"].toInteger())," ms"):unknown()));
        QStringList link;
        if (net["type"]=="wifi" || net["strength_pct"].isDouble())
            link<<ui::tr("Signal %1   ·   Frequenz %2","Signal %1   ·   Frequency %2")
                .arg(measured(net["strength_pct"]," %"),measured(net["frequency_mhz"]," MHz"));
        if (net["type"]=="wifi" || net["bitrate_mbps"].isDouble())
            link<<ui::tr("Verbindungsrate %1","Link rate %1").arg(measured(net["bitrate_mbps"]," Mbit/s",digits));
        set(s.details,link.join("   ·   "));
        QStringList paths{"IPv4   "+route(net["route4"]),"IPv6   "+route(net["route6"])};
        if (!test["reference"].isUndefined())
            paths<<ui::tr("Referenz   ","Reference   ")+route(net["reference_route"]);
        if (net["vpn"]==true || net["type"]=="vpn")
            paths<<ui::tr("Beim Tunnel kann das lokale Gateway unbekannt sein.","The tunnel may hide the physical gateway.");
        s.routes->setText(paths.join("   ·   "));
    } else {
        s.link->setText(net.isEmpty()?ui::tr("Keine Netzwerkdaten","No network data"):
            !fresh?ui::tr("Netzwerkdaten veraltet","Network data stale"):
            state=="offline"?ui::tr("Verbindung unterbrochen","Disconnected"):
            state=="error"?ui::tr("Fehler bei der Netzwerkabfrage","Link query failed"):
            ui::tr("Netzwerkdaten nicht verfügbar","Network data unavailable"));
        s.traffic->clear();
        set(s.details,{});
        s.routes->clear();
    }
    QStringList fields;
    if (fresh) {
        const auto &r=s.systemSample;
        const auto field=[&](const char *name,const QString &title,const char *unit) {
            if (r[name].isDouble()) fields<<title+" "+measured(r[name],unit,digits);
        };
        field("cpu_c","CPU"," °C");
        field("cpu_mhz","CPU"," MHz");
        field("gpu_c","GPU"," °C");
        field("worst_ms",ui::tr("Bildzeit max.","Peak frame")," ms");
        const auto date=QDateTime::fromString(r["time"].toString(),Qt::ISODateWithMs);
        if (date.isValid() && !fields.isEmpty()) fields.prepend(date.toLocalTime().toString("HH:mm:ss.zzz"));
    }
    set(s.system,fields.join("   ·   "));
    set(s.event,s.plot->lastEvent());
    auto hint=fresh?diagnosis(net["hint"]):QString{};
    if (fresh && net["hint"]=="delayed") {
        const auto late=std::max(test["worker_delay_us"].toInteger(),net["poll_delay_us"].toInteger());
        if (late>0) hint+=ui::tr("   ·   Verzögerung %1","   ·   Delay %1").arg(measured(sample_clock::millis(late)," ms"));
    }
    set(s.hint,hint);
    QString mode=s.replay?ui::tr("Wiedergabe","Replay"):
        !fresh?ui::tr("Teststatus unbekannt","Test state unknown"):
        s.phase==State::Phase::Running?ui::tr("Verbindungstest aktiv","Connection test active"):
        s.phase==State::Phase::Starting?ui::tr("Test startet …","Starting test …"):
        s.phase==State::Phase::Stopping?ui::tr("Test stoppt …","Stopping test …"):
        ui::tr("Passiv","Passive");
    if (!s.local && !s.replay) mode+=ui::tr("   ·   Nur Anzeige","   ·   Read only");
    s.status->setText(mode+ui::tr("   ·   Letzte 60 Sekunden","   ·   Last 60 seconds"));
    s.target->setText(s.currentLink() && !s.gateway.isEmpty()?QStringLiteral("Gateway   ")+s.gateway:
                      ui::tr("Gateway unbekannt","Gateway unknown"));
    if (!s.reference->text().isEmpty() && s.ready() && !s.admissible(s.reference->text()))
        s.message->setText(ui::tr("Eine einzelne IPv4- oder IPv6-Adresse wählen, die vom Gateway abweicht.",
                                  "Choose one IPv4 or IPv6 address different from the gateway."));
    s.message->setVisible(s.local && !s.message->text().isEmpty());
    const auto cursor=test["mono_us"].toInteger(s.rowUs);
    const auto lag=cursor>=0 && cursor<=s.rowUs ? sample_clock::millis(s.rowUs-cursor) : 0;
    s.gatewayStats->setText(formatStats(test["gateway"].toObject(),extraMs+lag));
    s.referenceStats->setText(formatStats(test["reference"].toObject(),extraMs+lag));
    // Retain all statistic rows when switching from a one-line passive summary.
    for (auto *summary:{s.gatewayStats,s.referenceStats})
        if (summary->minimumHeight()!=summary->sizeHint().height())
            summary->setMinimumHeight(summary->sizeHint().height());
}
}
