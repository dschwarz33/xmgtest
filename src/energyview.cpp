#include "energyview.hpp"
#include <QTextDocument>
#include <algorithm>
#include "energy_limits.h"
#include "energypolicy.hpp"
#include "language.hpp"
#include "limits.hpp"
#include "quality.hpp"
#include "telemetry.hpp"
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QHeaderView>
#include <QJsonDocument>
#include <QLabel>
#include <QLocale>
#include <QTreeWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QScrollBar>

namespace ktc {
namespace {
using namespace energy;
QString unknown() {return ui::tr("k. A.","N/A");}
QString item(const QJsonValue &v) {
    return v.toString().isEmpty()?unknown():v.toString().simplified().left(maxText);
}
QString toggle(const QJsonValue &v) {
    return !v.isBool()?unknown():v.toBool()?ui::tr("ein","on"):ui::tr("aus","off");
}
QString value(const QJsonValue &v,const QString &unit,int decimals=0) {
    return v.isDouble()?QLocale().toString(v.toDouble(),'f',decimals)+" "+unit:unknown();
}
QString coverageText(const QJsonValue &v) {
    if (v=="complete") return ui::tr("vollständig","complete");
    if (v=="partial") return ui::tr("unvollständig","partial");
    if (v=="changed") return ui::tr("geändert","changed");
    return unknown();
}
QString stateText(const QJsonValue &state) {
    if (state=="requested") return ui::tr("angefordert","requested");
    if (state=="confirmed") return ui::tr("vom Dienst bestätigt","confirmed by provider");
    if (state=="verified") return ui::tr("Einstellungen überprüft","settings verified");
    if (state=="partial") return ui::tr("teilweise überprüft","partly verified");
    if (state=="mismatch") return ui::tr("abweichend","mismatch");
    if (state=="failed") return ui::tr("fehlgeschlagen","failed");
    return unknown();
}
QString timestamp(const QJsonObject &row,qint64 when) {
    const auto now=row.value("mono_us").toInteger();
    const auto date=QDateTime::fromString(row.value("time").toString(),Qt::ISODateWithMs);
    return when>0 && now>=when && date.isValid() ?
        date.addMSecs((when-now)/usPerMs).toLocalTime().toString("HH:mm:ss.zzz"):unknown();
}
QString phase(const QJsonObject &row) {
    const auto t=row.value("energy_request").toObject();
    if (t.isEmpty()) return ui::tr("Keine eigene Anforderung in dieser Aufnahme","No local request in this recording");
    const auto source=t["source"]=="manual"?ui::tr("Manuell","Manual"):
        t["source"]=="application"?ui::tr("Anwendung","Application"):
        t["source"]=="comparison"?ui::tr("Profilvergleich","Comparison"):
        t["source"]=="release"?ui::tr("Freigabe","Release"):item(t["source"]);
    return QString("%1   ·   %2   ·   %3 → %4   ·   %5").arg(timestamp(row,t["mono_us"].toInteger()),
        source,item(t["previous"]),item(t["target"]),stateText(t["status"]));
}
QString reason(const QJsonValue &v) {
    if (!v.isString()) return unknown();
    return v.toString().isEmpty()?ui::tr("keine","none"):item(v);
}
QString response(const QJsonObject &s) {
    if (s.isEmpty()) return ui::tr("Keine aktuelle Anbieterantwort","No current provider response");
    QStringList owners;
    for (const QJsonValue &entry:s["holds"].toArray())
        owners<<item(entry["ApplicationId"])+" ("+item(entry["Profile"])+")";
    const auto holds=s["holds"].isArray()?QString::number(owners.size())+" "+owners.mid(0,inlineDetails).join(", "):unknown();
    const auto deviations=s["deviations"].toArray();
    QStringList details;
    for (const auto &v:deviations) if (details.size()<inlineDetails) details<<item(v);
    return QString("%1  %2   ·   %3 → %4   ·   %5   ·   %6\n").arg(item(s["provider"]),item(s["owner"]),
        item(s["active"]),item(s["tuned"]),stateText(s["verification"]),value(s["age_ms"],"ms"))+
        ui::tr("Anforderungen %1   ·   Einschränkung %2   ·   Sperre %3","Holds %1   ·   Degraded %2   ·   Inhibited %3")
        .arg(holds,reason(s["degraded"]),reason(s["inhibited"]))+
        (details.isEmpty()?QString{}:"\n"+details.join(", "));
}
QString resultText(const QJsonObject &r) {
    const auto field=[&r](const QString &name) {
        return quality::usable(r,name)?r.value(name):QJsonValue{};
    };
    auto flags=field("amd_status").isDouble()?amdFlags(quint32(field("amd_status").toInteger())):QStringList{};
    for (const auto *k:{"gpu_thermal","gpu_power_cap","gpu_power_brake"})
        if (field(k)==true) flags<<k;
    QStringList work;
    for (const auto *k:{"throughput","cpu_throughput"}) {
        const auto unit=r["quality"][k]["unit"].toString();
        if (field(k).isDouble()) work<<value(field(k),unit,1);
    }
    if (field("fps").isDouble()) work<<value(field("fps"),"FPS",1);
    if (field("worst_ms").isDouble()) work<<"XPresent max "+value(field("worst_ms"),"ms",1);
    if (field("mango_peak_ms").isDouble()) work<<"MangoHud max "+value(field("mango_peak_ms"),"ms",1);
    return QString("CPU   %1   ·   %2   ·   %3      GPU   %4   ·   %5   ·   %6\n")
        .arg(value(field("cpu_w"),"W",1),value(field("cpu_mhz"),"MHz"),value(field("cpu_pct"),"%",1),
             value(field("gpu_w"),"W",1),value(field("gpu_mhz"),"MHz"),value(field("gpu_pct"),"%"))+
        ui::tr("GPU-Limit Standard / konfiguriert / effektiv   %1 / %2 / %3","GPU limit default / configured / enforced   %1 / %2 / %3")
        .arg(value(field("gpu_default_limit_w"),"W"),value(field("gpu_configured_limit_w"),"W"),
             value(field("gpu_enforced_limit_w"),"W"))+"   ·   "+(flags.isEmpty()?ui::tr("kein belegtes Signal","no confirmed signal"):flags.join(", "))+
        "\n"+(work.isEmpty()?ui::tr("Keine Durchsatz- oder Bildzeitdaten in dieser Probe","No throughput or frame data for this sample"):work.join("   ·   "));
}
}

EnergyView::EnergyView(QWidget *parent):QWidget(parent) {
    auto *layout=new QVBoxLayout(this);
    const auto section=[&](const QString &name) {
        auto *title=new QLabel(name);
        title->setObjectName("heading");
        layout->addWidget(title);
        auto *body=new QLabel;
        body->setWordWrap(true);
        body->setTextFormat(Qt::PlainText);
        body->setTextInteractionFlags(Qt::TextSelectableByMouse);
        layout->addWidget(body);
        return body;
    };
    request_=section(ui::tr("Anforderung","Request"));
    system_=section(ui::tr("Systemantwort","System response"));
    policy_=section(ui::tr("Ausgelesene Einstellungen","Observed settings"));
    tree_=new QTreeWidget;
    tree_->setObjectName("policyDetails");
    tree_->setHeaderLabels({ui::tr("Gruppe / Policy","Group / policy"),"CPUs",ui::tr("Treiber","Driver"),
                            "Governor","EPP","Boost",ui::tr("Min / Max in MHz","Min / max in MHz")});
    tree_->setUniformRowHeights(true);
    tree_->header()->setMinimumSectionSize(energy::columnWidth);
    tree_->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    layout->addWidget(tree_,1);
    result_=section(ui::tr("Messwerte unter Last","Workload readings"));
    throughput_=new QLabel;
    throughput_->setTextFormat(Qt::PlainText);
    throughput_->setObjectName("benchmarkRate");
    throughput_->hide();
    layout->addWidget(throughput_);
    expiry_=new QTimer(this);
    expiry_->setSingleShot(true);
    connect(expiry_,&QTimer::timeout,throughput_,&QLabel::hide);
    push({});
}
void EnergyView::benchmarkSample(const QJsonObject &row) {
    expiry_->stop();
    throughput_->hide();
    const auto stamp=row.value("mono_us").toInteger();
    const auto now=monotonicUs();
    if (row["simulation"]==true || stamp<=0 || now<stamp) return;
    const auto elapsed=(now-stamp)/usPerMs;
    QStringList rates;
    int remaining=0;
    for (const auto *key:{"throughput","cpu_throughput"}) {
        const auto meta=row["quality"][key];
        if (!meta.isObject() || !quality::usable(row,key,elapsed)) continue;
        const auto valid=int(quality::remainingMs(row,key)-elapsed);
        remaining=remaining?std::min(remaining,valid):valid;
        rates<<value(row[key],meta["unit"].toString(),1);
    }
    if (rates.isEmpty()) return;
    throughput_->setText("Benchmark   "+timestamp(row,stamp)+"   ·   "+rates.join("   ·   "));
    throughput_->show();
    expiry_->start(remaining);
}
void EnergyView::push(const QJsonObject &row) {
    const auto state=row.value("energy").toObject();
    request_->setText(phase(row));
    const auto command=row.value("energy_request").toObject();
    request_->setToolTip(Qt::convertFromPlainText(command["id"].toString()+"  "+command["owner"].toString()+"\n"+command["message"].toString()));
    system_->setText(response(state));
    const auto cpu=row.value("cpu_policy").toObject();
    const auto ac=row.value("ac_online");
    const auto target=state["targets"].toObject();
    policy_->setText(ui::tr("AMD P-State %1   ·   Boost global %2   ·   Plattform %3   ·   %4   ·   Zuordnung %5\nSoll %6   ·   Governor %7   ·   EPP %8   ·   Boost %9",
                           "AMD P-State %1   ·   Global boost %2   ·   Platform %3   ·   %4   ·   Mapping %5\nTarget %6   ·   Governor %7   ·   EPP %8   ·   Boost %9")
        .arg(item(cpu["amd_pstate"]),toggle(cpu["boost"]),item(cpu["platform_profile"]),
             ac.isBool()?(ac.toBool()?ui::tr("Netz","AC"):ui::tr("Akku","Battery")):unknown(),
             coverageText(cpu["coverage"]),item(state["expected_tuned"]),item(target["governor"]),item(target["epp"]),item(target["boost"])));
    policies(cpu["state"]=="stale"?QJsonObject{}:cpu);
    result_->setText(resultText(row));
}
void EnergyView::policies(const QJsonObject &snapshot) {
    const auto expanded=expandedPolicies(snapshot);
    QJsonArray settings;
    for (const auto &entry:expanded) {
        if (settings.size()>=energy::visiblePolicies) break;
        auto p=entry.toObject();
        if (p["cpus"]=="") continue;
        p.remove("max_mono_us");
        settings.append(p);
    }
    if (settings==last_) return;
    last_=settings;
    const int scroll=tree_->verticalScrollBar()->value();
    bool open=false;
    for (int i=0;i<tree_->topLevelItemCount();++i) open|=tree_->topLevelItem(i)->isExpanded();
    tree_->setUpdatesEnabled(false);
    tree_->clear();
    QMap<QStringList,QList<QStringList>> groups;
    for (const QJsonValue &entry:settings) {
        const auto freq=[](const QJsonValue &v) {
            return v.isDouble()?QLocale().toString(v.toDouble()/energy::kHzPerMHz,'f',energy::mhzPrecision):unknown();
        };
        QStringList values{item(entry["driver"]),item(entry["governor"]),item(entry["epp"]),toggle(entry["boost"]),
                           freq(entry["min_khz"])+" / "+freq(entry["max_khz"])};
        groups[values].append({item(entry["id"]),item(entry["cpus"])});
    }
    for (auto it=groups.cbegin();it!=groups.cend();++it) {
        auto *group=new QTreeWidgetItem(tree_,QStringList{QString::number(it.value().size())+" ×",QString{}}+it.key());
        for (const auto &member:it.value()) new QTreeWidgetItem(group,member+it.key());
        group->setExpanded(open);
    }
    if (expanded.size()>energy::visiblePolicies)
        new QTreeWidgetItem(tree_,{ui::tr("Anzeige gekürzt","Display truncated")});
    tree_->verticalScrollBar()->setValue(scroll);
    tree_->setUpdatesEnabled(true);
}

void EnergyReplay::remember(const QJsonObject &row,bool force) {
    bool relevant=force;
    for (const QJsonValue &v:row["events"].toArray()) {
        const auto k=v["kind"].toString();
        if (k=="scaling_max_freq" || k.startsWith("energy_") || k=="profile" || k=="benchmark_phase") relevant=true;
    }
    const auto transitions=row["energy_transitions"].toArray();
    if (!relevant && transitions.isEmpty()) return;
    if (!transitions.isEmpty() && !frames.isEmpty() && frames.back()==QJsonDocument(row).toJson(QJsonDocument::Compact)) return;
    for (const auto &v:transitions) {
        auto ticket=v.toObject();
        const auto before=ticket.take("before").toObject();
        const auto after=ticket.take("after").toObject();
        const auto capture=[&](QJsonObject snapshot,bool prior) {
            if (snapshot.isEmpty() || !snapshot["energy"].isObject()) return;
            snapshot["profile"]=snapshot.value("energy")["active"];
            snapshot["boundary"]=prior?"before":"after";
            if (!prior) snapshot["energy_request"]=ticket;
            store(snapshot);
        };
        capture(before,true);
        capture(after,false);
    }
    store(row);
}
void EnergyReplay::store(const QJsonObject &row) {
    auto frame=QJsonDocument(row).toJson(QJsonDocument::Compact);
    if (frame.size()>energy::replayBytes) {shortened=true;return;}
    if (!frames.isEmpty() && frames.back()==frame) return;
    while (!frames.isEmpty() && (frames.size()>=energy::replayEntries || bytes+frame.size()>energy::replayBytes)) {
        bytes-=frames.takeFirst().size();
        shortened=true;
    }
    bytes+=frame.size();
    frames.append(std::move(frame));
}
void EnergyReplay::show(QWidget *parent) const {
    auto *dialog=new QDialog(parent);
    dialog->setWindowTitle(ui::tr("Energie · Wiedergabe","Energy · replay"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    auto *layout=new QVBoxLayout(dialog);
    auto *select=new QComboBox;
    layout->addWidget(select);
    auto *view=new EnergyView;
    layout->addWidget(view);
    if (shortened) layout->addWidget(new QLabel(ui::tr("Nur die letzten Ereignisse werden angezeigt.","Only the most recent events are shown.")));
    if (!frames.isEmpty()) {
        for (const auto &data:frames) {
            const auto r=QJsonDocument::fromJson(data).object();
            const auto boundary=r["boundary"]=="before"?ui::tr("Vorher · ","Before · "):
                r["boundary"]=="after"?ui::tr("Nachher · ","After · "):QString{};
            select->addItem(boundary+r["time"].toString()+"   ·   "+item(r["profile"])+"   ·   "+stateText(r.value("energy")["verification"]));
        }
        QObject::connect(select,&QComboBox::currentIndexChanged,view,[data=frames,view](int n) {
            if (n>=0 && n<data.size()) view->push(QJsonDocument::fromJson(data.at(n)).object());
        });
        select->setCurrentIndex(int(frames.size())-1);
        view->push(QJsonDocument::fromJson(frames.back()).object());
    }
    dialog->resize(parent->size());
    dialog->show();
}
}
