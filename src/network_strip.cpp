#include "network_strip.hpp"
#include "center_art.hpp"
#include "language.hpp"
#include "net_passive_limits.h"
#include "sampleclock.hpp"
#include "spark.hpp"
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QPushButton>
#include <QVBoxLayout>
#include <cmath>

namespace ktc::gaming {
namespace {
using center::Icon;
using ui::tr;
// A 1 ms minimum vertical range prevents a flat RTT from appearing noisy.
constexpr double latencySpanMs=1.0;
// Limit the idle graph's magnification to a kilobyte per second.
constexpr double trafficSpanBps=home::limits::decimal;
QString rate(double n) {
    for (const auto *unit:{" B/s"," kB/s"," MB/s"}) {
        if (n<home::limits::decimal) return QLocale().toString(n,'f',1)+unit;
        n/=home::limits::decimal;
    }
    return QLocale().toString(n,'f',1)+" GB/s";
}
QString description(const netdiag::LocalLink &link) {
    if (!link.epoch) return tr("Keine aktuelle Verbindung","No current connection");
    if (link.wifi) return tr("WLAN","Wi-Fi");
    if (link.passive["type"]=="vpn") return "VPN";
    if (link.passive["type"]=="ethernet") return "LAN";
    return tr("Netzwerk","Network");
}
QString details(const netdiag::LocalLink &link) {
    if (!link.epoch) return {};
    QStringList fields;
    const auto &data=link.passive;
    if (link.wifi) {
        const int strength=data["strength_pct"].toInt(-1);
        if (strength>=0 && strength<=int(netdiag::passive::maxQualityPct))
            fields<<tr("Signal %1 %","Signal %1 %").arg(strength);
        const int frequency=data["frequency_mhz"].toInt(-1);
        if (frequency>0) fields<<QString::number(frequency)+" MHz";
        const double bitrate=data["bitrate_mbps"].toDouble(-1);
        if (std::isfinite(bitrate) && bitrate>0)
            fields<<tr("Verbindungsrate %1 Mbit/s","Link rate %1 Mbit/s").arg(QLocale().toString(bitrate,'f',0));
        if (fields.isEmpty()) fields<<tr("Keine aktuellen Funkdaten","No current radio data");
    } else {
        fields<<tr("Aktive Verbindung","Active connection");
    }
    return fields.join("    ·    ");
}
}
NetworkStrip::NetworkStrip() {
    auto *box=new QVBoxLayout(this);
    box->setContentsMargins(0,0,0,0);
    box->setSpacing(12);
    auto *top=new QHBoxLayout;
    top->setSpacing(10);
    top->addWidget(symbol_=center::symbol(Icon::Network,QColor("#67e6ba")));
    top->addWidget(type_=center::label({},"heading"));
    top->addWidget(radio_=center::label({},"sub"),1);
    radio_->setObjectName("radioDetails");
    radio_->setWordWrap(true);
    radio_->setStyleSheet("font-size:13px;color:#a1adbf");
    radio_->setToolTip(ui::tr("Die Verbindungsrate beschreibt die Funkverbindung. Download und Upload zeigen den gemessenen Datenverkehr.",
                              "Link rate describes the radio connection. Download and upload show measured traffic."));
    diagnostics=new QPushButton(ui::tr("Diagnose öffnen","Open diagnostics"));
    diagnostics->setObjectName("openNetworkDiagnostics");
    diagnostics->setIcon(center::icon(Icon::Chart,QColor("#89bdff")));
    top->addWidget(diagnostics);
    box->addLayout(top);
    auto *cards=new QHBoxLayout;
    cards->setSpacing(12);
    box->addLayout(cards);
    const auto add=[&](Tile &tile,const QString &id,const QString &title,Icon icon,const QString &color,double span) {
        auto *card=new QFrame;
        card->setObjectName("box");
        auto *body=new QVBoxLayout(card);
        body->setContentsMargins(17,12,17,10);
        body->setSpacing(4);
        auto *header=new QHBoxLayout;
        header->addWidget(center::symbol(icon,QColor(color),18));
        header->addWidget(center::label(title,"cardTitle"),1);
        body->addLayout(header);
        tile.value=center::label("—");
        tile.value->setAccessibleName(title);
        tile.value->setObjectName(id);
        tile.value->setStyleSheet("font-size:24px;font-weight:650;color:"+color);
        body->addWidget(tile.value);
        body->addWidget(tile.trend=new home::Spark(QColor(color),span));
        tile.detail=center::label({});
        tile.detail->setWordWrap(true);
        tile.detail->setObjectName(id+"Detail");
        tile.detail->setStyleSheet("font-size:13px;color:#a1adbf");
        body->addWidget(tile.detail);
        cards->addWidget(card,1);
    };
    add(traffic_[0],"networkDownload","Download",Icon::Download,"#58e0c0",trafficSpanBps);
    add(traffic_[1],"networkUpload","Upload",Icon::Upload,"#89bdff",trafficSpanBps);
    add(router_,"routerLatency",ui::tr("Router-Latenz","Router latency"),Icon::Pulse,"#ffb573",latencySpanMs);
}
void NetworkStrip::Tile::clear() {
    trend->clear();
    lastMs=-1;
}
void NetworkStrip::Tile::sample(qint64 stamp,double reading,bool latency,const QString &empty) {
    const bool valid=stamp>=0 && std::isfinite(reading) && reading>=0;
    if (stamp<0) clear();
    else if (stamp!=lastMs) {
        // The heartbeat, page actions and profile refresh can all present the
        // same observation. Only a new acquisition is a point in the chart.
        trend->append(stamp,0,valid?QJsonValue(reading):QJsonValue{});
        lastMs=stamp;
    }
    const auto format=[latency](double x){return latency?QLocale().toString(x,'f',1)+" ms":rate(x);};
    value->setText(valid?format(reading):QStringLiteral("—"));
    const auto high=trend->peak();
    detail->setText(valid && high.isDouble()?ui::tr("Spitze · 30 s    %1","Peak · 30 s    %1").arg(format(high.toDouble())):empty);
}
void NetworkStrip::clear() {
    for (auto &tile:traffic_) tile.clear();
    router_.clear();
    epoch_=0;
}
void NetworkStrip::present(const netdiag::LocalLink &link,qint64 replyMs,double latencyMs,const QString &hint) {
    if (epoch_!=link.epoch) {
        clear();
        epoch_=link.epoch;
    }
    symbol_->setVisible(link.wifi);
    type_->setText(description(link));
    radio_->setText(details(link));
    const auto stamp=link.epoch?sample_clock::millis(link.passive["mono_us"].toInteger(-1)):-1;
    const auto waiting=link.epoch?ui::tr("Warte auf Zählerwerte","Waiting for counters"):
                                  ui::tr("Keine aktuellen Daten","No recent data");
    traffic_[0].sample(stamp,link.passive["rx_Bps"].toDouble(-1),false,waiting);
    traffic_[1].sample(stamp,link.passive["tx_Bps"].toDouble(-1),false,waiting);
    router_.sample(replyMs,latencyMs,true,hint);
}
}
