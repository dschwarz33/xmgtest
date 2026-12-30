#include "power_strip.hpp"
#include "center_art.hpp"
#include "language.hpp"
#include "quality.hpp"
#include "spark.hpp"
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QVBoxLayout>
#include <cmath>

namespace ktc {
namespace {
// Minimum chart span in watts to keep small idle variations in proportion.
constexpr double minimumSpanW=10.;
QString watts(const QJsonValue &value) {
    return value.isDouble()?QLocale().toString(value.toDouble(),'f',1)+" W":QStringLiteral("—");
}
}
PowerStrip::PowerStrip() {
    auto *row=new QHBoxLayout(this);
    row->setContentsMargins(0,0,0,0);
    row->setSpacing(12);
    const auto make=[&](Channel channel,const QString &title,center::Icon symbol,const QColor &accent,const QString &id) {
        auto &tile=tiles_[channel];
        auto *card=new QFrame;
        card->setObjectName("box");
        auto *column=new QVBoxLayout(card);
        column->setContentsMargins(17,12,17,10);
        column->setSpacing(4);
        auto *header=new QHBoxLayout;
        header->addWidget(center::symbol(symbol,accent,18));
        header->addWidget(center::label(title,"cardTitle"),1);
        column->addLayout(header);
        tile.watts=center::label("—","reading");
        tile.watts->setObjectName(id);
        tile.watts->setStyleSheet("font-size:25px;font-weight:650;color:"+accent.name());
        tile.watts->setAccessibleName(title);
        column->addWidget(tile.watts);
        column->addWidget(tile.trend=new home::Spark(accent,minimumSpanW));
        tile.peak=center::label({},"dim");
        tile.peak->setObjectName(id+"Peak");
        tile.peak->setWordWrap(true);
        tile.peak->setStyleSheet("font-size:13px;color:#a1adbf");
        column->addWidget(tile.peak);
        if (channel==Combined) card->setToolTip(ui::tr(
            "Summe aus CPU-Paket und GPU bei zwei gültigen Werten. Display, Akku und weitere Verbraucher sind nicht enthalten.",
            "Sum of CPU package and GPU when both are valid. Excludes display, battery and other loads."));
        row->addWidget(card,1);
    };
    make(Cpu,ui::tr("CPU-Paket","CPU package"),center::Icon::Cpu,QColor("#ffb573"),"wattsCpu");
    make(Gpu,"GPU",center::Icon::Gpu,QColor("#58e0c0"),"wattsGpu");
    make(Combined,"CPU + GPU",center::Icon::Power,QColor("#89bdff"),"wattsCombined");
    present({});
}
std::array<QJsonValue,PowerStrip::Count> PowerStrip::readings(const QJsonObject &row) {
    const auto get=[&](const QString &field) {
        const auto v=row.value(field);
        return v.isDouble() && std::isfinite(v.toDouble()) && v.toDouble()>=0 && quality::usable(row,field)?v:QJsonValue{};
    };
    const auto cpu=get("cpu_w"),gpu=get("gpu_w");
    const double sum=cpu.toDouble()+gpu.toDouble();
    return {cpu,gpu,cpu.isDouble() && gpu.isDouble() && std::isfinite(sum)?QJsonValue(sum):QJsonValue{}};
}
void PowerStrip::append(const QJsonObject &row) {
    const auto ms=row.value("elapsed_ms").toInteger(-1);
    const auto segment=row.value("segment").toInt();
    const auto values=readings(row);
    for (size_t i=0;i<tiles_.size();++i) tiles_[i].trend->append(ms,segment,values[i]);
}
void PowerStrip::present(const QJsonObject &live) {
    const auto values=readings(live);
    for (size_t i=0;i<tiles_.size();++i) {
        auto &tile=tiles_[i];
        tile.watts->setText(watts(values[i]));
        const auto peak=values[i].isDouble()?tile.trend->peak():QJsonValue{};
        tile.peak->setText(peak.isDouble()?ui::tr("Spitze · 30 s    %1","Peak · 30 s    %1").arg(watts(peak)):
                                        ui::tr("Kein aktueller Messwert","No current reading"));
    }
}
}
