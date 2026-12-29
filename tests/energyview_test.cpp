#include "energyview.hpp"
#include "energy_limits.h"
#include "telemetry.hpp"
#include <QLabel>
#include <QApplication>
#include <QJsonDocument>
#include <QTreeWidget>
#include <cassert>

int main(int argc,char **argv) {
    QApplication app(argc,argv);
    ktc::EnergyView view;
    auto *tree=view.findChild<QTreeWidget*>("policyDetails");
    assert(tree);
    QJsonArray policies;
    for (int cpu:{0,13,29}) policies.append(QJsonObject{{"id","policy"+QString::number(cpu)},
        {"cpus",QString::number(cpu)},{"driver","amd-pstate-epp"},{"governor","powersave"},
        {"boost",true},{"epp",cpu==29?"balance_power":"performance"},{"min_khz",1480264},{"max_khz",5460527}});
    const QJsonObject row{{"cpu_policy",QJsonObject{{"policies",policies},{"coverage","complete"}}}};
    view.push(row);
    assert(tree->topLevelItemCount()==2 && tree->topLevelItem(0)->childCount()+tree->topLevelItem(1)->childCount()==3);
    tree->topLevelItem(0)->setExpanded(true);
    view.push(row);
    assert(tree->topLevelItem(0)->isExpanded());
    view.push({{"profile","balanced"}});
    assert(!tree->topLevelItemCount());
    const auto at=ktc::monotonicUs();
    QJsonObject meta{{"mono_us",at},{"age_ms",0},{"unit","MiB/s"},{"state","valid"},{"source","SHA-256"}};
    QJsonObject rate{{"mono_us",at},{"throughput",240},{"quality",QJsonObject{{"throughput",meta}}}};
    auto *reading=view.findChild<QLabel*>("benchmarkRate");
    view.benchmarkSample(rate);
    assert(reading && !reading->isHidden() && reading->text().contains("MiB/s"));
    rate["simulation"]=true;
    view.benchmarkSample(rate);
    assert(reading->isHidden());
    ktc::EnergyReplay boundaries;
    const QJsonObject initial{{"energy",QJsonObject{{"active","balanced"}}}};
    const QJsonObject final{{"energy",QJsonObject{{"active","performance"}}}};
    const QJsonObject transition{{"before",initial},{"after",final}};
    const QJsonObject reply{{"energy_transitions",QJsonArray{transition}}};
    boundaries.remember(reply);
    boundaries.remember(reply,true);
    assert(boundaries.frames.size()==3);
    assert(QJsonDocument::fromJson(boundaries.frames.at(0)).object()["profile"]=="balanced");
    assert(QJsonDocument::fromJson(boundaries.frames.at(1)).object()["profile"]=="performance");
    ktc::EnergyReplay samples;
    for (int i=0;i<=ktc::energy::replayEntries;++i) samples.remember({{"seq",i}},true);
    assert(samples.shortened && samples.frames.size()==ktc::energy::replayEntries);
}
