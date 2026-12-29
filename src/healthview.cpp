#include "quality.hpp"
#include "language.hpp"
#include "healthview.hpp"
#include "telemetry.hpp"
#include <QDateTime>
#include <QHeaderView>
#include <QLabel>
#include <QMap>
#include <QJsonArray>
#include <algorithm>
#include <QTableWidget>
#include <QVBoxLayout>

namespace ktc {
namespace {
QString fieldName(const QString &key) {
    static const QMap<QString,QString> fields{
        {"ac_online",ui::tr("Netzbetrieb","AC power")},{"battery_status",ui::tr("Ladestatus","Charging status")},{"battery_pct",ui::tr("Akkustand","Battery level")},
        {"charge_limit_pct",ui::tr("Ladegrenze","Charge limit")},{"cpu_c","CPU Tctl"},{"cpu_mhz",ui::tr("CPU aktiv","Active CPU clock")},
        {"cpu_pct",ui::tr("CPU gesamt","Total CPU load")},{"cpu_w",ui::tr("CPU Paket","CPU package")},{"cpu_boost","CPU Boost"},
        {"cpu_epp",ui::tr("Energiepräferenz","Energy preference")},{"gpu_c",ui::tr("GPU Temperatur","GPU temperature")},{"gpu_pct",ui::tr("GPU Last","GPU load")},
        {"gpu_mhz",ui::tr("GPU Takt","GPU clock")},{"gpu_w",ui::tr("GPU Leistung","GPU power")},{"gpu_used_mib",ui::tr("VRAM inkl. Reserve","VRAM incl. reserve")},
        {"gpu_allocated_mib",ui::tr("Belegter VRAM","Allocated VRAM")},{"gpu_reserved_mib",ui::tr("Reservierter VRAM","Reserved VRAM")},
        {"core_mhz",ui::tr("Takt pro Thread","Clock per thread")},{"core_pct",ui::tr("Last pro Thread","Load per thread")},
        {"gpu_thermal",ui::tr("GPU thermisch gedrosselt","GPU thermal throttling")},{"gpu_power_brake",ui::tr("GPU extern gebremst","GPU external brake")},
        {"gpu_power_cap",ui::tr("GPU Leistungsgrenze","GPU power limit")},{"ram_used_mib",ui::tr("Belegter RAM","Used RAM")},
        {"swap_used_mib",ui::tr("Belegter Swap","Used swap")},{"psi_cpu_pct",ui::tr("Wartezeiten CPU","CPU pressure")},
        {"psi_io_pct",ui::tr("Wartezeiten E/A","I/O pressure")},{"psi_memory_pct",ui::tr("Wartezeiten Speicher","Memory pressure")},
        {"fan_mode",ui::tr("Lüftersteuerung","Fan control")},{"fan_errno",ui::tr("Treiberfehler","Driver error")},{"profile",ui::tr("Energieprofil","Power profile")},
        {"amd_status",ui::tr("AMD Statusbits","AMD status bits")},{"amd_soc_c","AMD SoC"},{"ccd1_c","CCD 1"},{"ccd2_c","CCD 2"}};
    return fields.value(key,key);
}
QString value(const QJsonValue &v,const QString &unit) {
    if (v.isArray()) {
        const auto values=v.toArray();
        const auto count=std::count_if(values.constBegin(),values.constEnd(),[](auto item){return item.isDouble();});
        return ui::tr("%1 von %2 auswertbar","%1 of %2 available").arg(count).arg(values.size());
    }
    if (v.isBool()) return v.toBool()?ui::tr("ja","yes"):ui::tr("nein","no");
    if (v.isString()) return v.toString().left(80);
    if (!v.isDouble()) return ui::tr("k. A.","n/a");
    if (unit=="bitmask") return "0x"+QString::number(v.toInteger(),16);
    return QLocale().toString(v.toDouble(),'f',v.toDouble()==v.toInteger()?0:2)+
        (unit=="count" ? QString() : " "+unit);
}
QString state(const QString &s) {
    static const QMap<QString,QString> names{{"valid",ui::tr("gültig","valid")},{"stale",ui::tr("veraltet","stale")},{"error",ui::tr("fehlerhaft","error")},
        {"unsupported",ui::tr("nicht unterstützt","unsupported")},{"unavailable",ui::tr("nicht erreichbar","unavailable")}};
    return names.value(s,ui::tr("unbekannt","unknown"));
}
}
HealthView::HealthView(QWidget *parent):QDialog(parent) {
    setWindowTitle(ui::tr("Systemdiagnose   ·   XMG Thermik","System diagnostics   ·   XMG Thermik"));
    resize(955,700);
    auto *layout=new QVBoxLayout(this);
    layout->setContentsMargins(18,16,18,16);
    for (auto **slot:{&system_,&status_}) {
        *slot=new QLabel;
        (*slot)->setWordWrap(true);
        (*slot)->setTextFormat(Qt::PlainText);
        (*slot)->setTextInteractionFlags(Qt::TextSelectableByMouse);
        layout->addWidget(*slot);
    }
    status_->setObjectName("notice");
    monitor_=new QLabel;
    monitor_->setObjectName("selfMonitor");
    monitor_->setTextFormat(Qt::PlainText);
    monitor_->setWordWrap(true);
    monitor_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    monitor_->setStyleSheet("background:#122c38;color:#b9eada;padding:7px;border-radius:4px;");
    monitor_->hide();
    layout->addWidget(monitor_);
    table_=new QTableWidget;
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setColumnCount(5);
    table_->setHorizontalHeaderLabels({ui::tr("Kanal","Channel"),ui::tr("Messwert","Reading"),ui::tr("Zustand","State"),ui::tr("Alter","Age"),ui::tr("Quelle","Source")});
    table_->verticalHeader()->hide();
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    table_->setColumnWidth(3,84);
    table_->horizontalHeader()->setSectionResizeMode(3,QHeaderView::Fixed);
    table_->setShowGrid(false);
    table_->setAlternatingRowColors(true);
    table_->setStyleSheet("QHeaderView::section{background:#274455;color:#dbedf2;padding:7px;border:none;}"
                          "QTableWidget{alternate-background-color:#182c39; border:1px solid #28434f;}");
    layout->addWidget(table_);
}
void HealthView::showMonitor(const QJsonObject &report) {
    if (report.isEmpty()) {
        monitor_->clear();
        monitor_->hide();
        return;
    }
    const auto process=report["process"].toObject();
    const auto delivery=report["delivery"].toObject();
    const auto buffers=report["buffers"].toObject();
    const auto readers=report["readers"].toObject();
    const auto display=[](const QJsonValue &v) {
        return v.isDouble()?QLocale().toString(v.toDouble(),'f',1):QStringLiteral("?");
    };
    const auto latency=[&](const char *name) {
        const auto us=readers[name]["last_worker_us"];
        return us.isDouble()?display(us.toDouble()/usPerMs):QStringLiteral("?");
    };
    const auto processLine=ui::tr("Eigenüberwachung   ·   CPU %1 % eines Kerns   ·   RAM %2 MiB   ·   Verlauf %3 Werte   ·   Lücken %4",
                                  "Self-monitoring   ·   CPU %1 % of one core   ·   RAM %2 MiB   ·   History %3 samples   ·   Gaps %4")
        .arg(display(process["cpu_pct"]),display(process["rss_mib"]))
        .arg(buffers["history_rows"].toInteger()).arg(delivery["sequence_gaps"].toInteger());
    const auto readerLine=ui::tr("Letzte erfolgreiche Abfrage im Leser   ·   Board %1 ms   ·   GPU %2 ms   ·   Weitere Sensoren %3 ms",
                                 "Last successful worker query   ·   Board %1 ms   ·   GPU %2 ms   ·   Other sensors %3 ms")
        .arg(latency("board"),latency("gpu"),latency("peripheral"));
    monitor_->setText(processLine+'\n'+readerLine);
    monitor_->show();
}

void HealthView::refresh(const QJsonObject &host,const QJsonObject &s) {
    auto get=[&](const QString &key) {
        auto v=host.value(key).toString();
        return v.isEmpty()?ui::tr("k. A.","n/a"):v;
    };
    system_->setText(QString("XMG Thermik %1    ·    %2    ·    %3\nKernel %4    ·    BIOS %5    ·    EC %6    ·    NVIDIA %7    ·    ktc_xmg %8")
        .arg(get("software"),get("sku"),get("board"),get("kernel"),get("bios"),get("ec"),get("nvidia"),get("fan_driver")));
    if (s.isEmpty()) {
        status_->setText(ui::tr("Keine aktuelle Messung","No current reading"));
        table_->setRowCount(0);
        return;
    }
    const auto stamp=QDateTime::fromString(s["time"].toString(),Qt::ISODateWithMs).toLocalTime();
    const auto problem=quality::usable(s,"fan_errno") ? s["fan_errno"].toInt(1) : 1;
    const auto diagnostic=problem==0 ? ui::tr("Treiber antwortet","Driver responding") :
        problem>0 ? ui::tr("Lüfterschnittstelle nicht erreichbar","Fan interface unavailable") : ui::tr("Treiberfehler %1","Driver error %1").arg(problem);
    status_->setText(ui::tr("Probe %1    ·    %2    ·    %3\n%4    ·    Alter jeweils bei Aufnahme","Sample %1    ·    %2    ·    %3\n%4    ·    Ages at sample time")
        .arg(s["seq"].toInteger()).arg(stamp.toString("dd.MM.yyyy HH:mm:ss.zzz"),diagnostic,s["journal_message"].toString()));
    const auto rows=s["quality"].toObject();
    table_->setUpdatesEnabled(false);
    table_->setRowCount(int(rows.size()));
    int index=0;
    for (auto it=rows.constBegin();it!=rows.constEnd();++it,++index) {
        const auto key=it.key();
        const auto q=it.value().toObject();
        const auto v=key.contains('.') ? s[key.section('.',0,0)].toObject()[key.section('.',1)] : s[key];
        const auto age=q["age_ms"].toInteger(-1);
        const auto status=q["state"].toString();
        const auto quality=status=="valid" && !ktc::quality::usable(s,key)
            ? (ktc::quality::expired(key,q) ? QString("stale") : QString("unavailable")) : status;
        const QStringList cells{fieldName(key),value(v,q["unit"].toString()),state(quality),
            age>=0 && !v.isNull() && !v.isUndefined()?QString::number(age)+" ms":ui::tr("k. A.","n/a"),q["source"].toString()};
        for (int col=0;col<cells.size();++col) {
            auto *cell=table_->item(index,col);
            if (!cell) {cell=new QTableWidgetItem;table_->setItem(index,col,cell);}
            cell->setText(cells[col]);
            cell->setToolTip(Qt::convertFromPlainText(key+"   ·   "+cells[col]));
            if (col==2) cell->setForeground(QColor(quality=="valid"?"#82e6d2":quality=="error"?"#ffb573":"#aac2cf"));
        }
    }
    table_->setUpdatesEnabled(true);
}
}
