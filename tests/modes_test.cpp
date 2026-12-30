#include "modes.hpp"
#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <cassert>
using namespace ktc;
int main(int argc,char **argv) {
    QTemporaryDir root;
    assert(root.isValid() && qputenv("XDG_CONFIG_HOME",root.path().toUtf8()));
    QCoreApplication app(argc,argv);
    using namespace modes;
    const auto base=defaults();
    assert(valid(base) && load()==base);
    auto c=base;
    assert(c.modes[Saving].power=="Energiesparen" && c.powers.value("Energiesparen").fedora=="power-saver");
    c.modes[Saving].programs={"render"};
    c.modes[Gamer].oasis=External{"saved:"+QString(32,'a'),"early",*preset("early")};
    c.modes[Balanced].programs={"music"};
    c.modes[Gamer].fan="Leise";
    c.modes[Gamer].wifi=QUuid::createUuid();
    c.modes[Gamer].switchWifi=true;
    c.powers["Gaming"]={"performance","xmg-leistung","powersave",1};
    c.modes[Gamer].power="Gaming";
    c.automatic=true;
    assert(choose(c,{})==Balanced);
    assert(choose(c,{"render","music"})==Balanced);
    assert(choose(c,{"render"})==Saving);
    assert(choose(c,{"render","steam"})==Gamer);
    assert(choose(c,{apps::key("pathofexilesteam.exe")})==Gamer);
    const auto match=resolve(c,{"render","music","steam"});
    assert(match.selected==Gamer && match.hits==QStringList{"steam"});
    assert((match.otherModes==QStringList{name(Balanced),name(Saving)}));
    assert(resolve(c,{}).hits.isEmpty() && resolve(c,{"music"}).hits==QStringList{"music"});
    assert(wanted(c).size()==4);
    assert(save(base,c) && load()==c);
    assert(!save(base,base));
    auto rules=c;
    rules.modes[Gamer].after=Saving;
    rules.modes[Saving].after=Balanced;
    assert(save(c,rules) && load()==rules);
    RuleState state;
    assert(state.observe(rules,{}).selected==Balanced);
    auto step=state.observe(rules,{"steam","music"});
    assert(!step.waiting && step.selected==Gamer);
    assert(state.observe(rules,{}).waiting);
    assert(!state.observe(rules,{"steam"}).waiting);
    assert(state.observe(rules,{}).waiting);
    step=state.observe(rules,{});
    assert(!step.waiting && step.selected==Saving && step.returningFrom==Gamer);
    assert(state.observe(rules,{}).selected==Saving);
    // A lower-priority app that is still running supersedes a return rule.
    assert(state.observe(rules,{"steam","music"}).selected==Gamer);
    step=state.observe(rules,{"music"});
    assert(!step.waiting && step.selected==Balanced && step.returningFrom==useDefault);
    assert(state.observe(rules,{"render"}).selected==Saving);
    assert(state.observe(rules,{}).waiting);
    assert(state.observe(rules,{}).selected==Balanced);
    assert(RuleState{}.observe(rules,{}).selected==Balanced);
    for (int invalid:{-2,int(Gamer),int(Count)}) {
        auto wrong=rules;
        wrong.modes[Gamer].after=invalid;
        assert(!valid(wrong) && !save(rules,wrong));
    }
    auto empty=rules;
    empty.modes[Gamer].programs.clear();
    assert(!valid(empty) && !save(rules,empty));
    assert(save(rules,c) && load()==c);
    auto bad=c;
    bad.modes[Gamer].oasis->target="saved";
    assert(!valid(bad));
    bad=c;
    bad.modes[Gamer].oasis->preset="quiet";
    assert(!valid(bad));
    bad=c;
    bad.modes[Gamer].oasis->curve.pump[0]=0;
    assert(!valid(bad));
    bad=c;
    bad.modes[Balanced].programs={"steam"};
    assert(!valid(bad));
    bad=c;
    bad.curves["Leise"].fan1[0]=0;
    assert(!save(c,bad));
    bad=c;
    bad.powers.remove("Gaming");
    assert(!valid(bad));
    bad=c;
    bad.modes[Gamer].network=false;
    assert(!valid(bad));
    bad=c;
    bad.powers["Gaming"].nvidia=3;
    assert(!valid(bad));
    assert(load()==c);
    QFile file(root.filePath("KeyTempControl/modes.json"));
    assert(file.setPermissions(QFile::ReadOwner|QFile::WriteOwner|QFile::ReadOther));
    assert(!load() && !save(base,c));
    assert(file.setPermissions(QFile::ReadOwner|QFile::WriteOwner));
    assert(load()==c);
    assert(file.open(QIODevice::ReadOnly));
    auto legacy=QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    assert(legacy["schema"]==oasisSchema);
    legacy["schema"]=1;
    QJsonArray oldModes;
    for (const auto &value:legacy["modes"].toArray()) {
        auto object=value.toObject();
        object.remove("oasis");
        if (oldModes.size()==Saving) object["energy"]="Performance";
        oldModes.append(object);
    }
    legacy["modes"]=oldModes;
    assert(file.open(QIODevice::WriteOnly));
    file.write(QJsonDocument(legacy).toJson());
    file.close();
    auto migrated=c;
    migrated.automatic=false;
    migrated.modes[Gamer].oasis.reset();
    assert(load()==migrated && save(migrated,c) && load()==c);
    assert(file.open(QIODevice::WriteOnly));
    file.write("{\"automatic\":true}");
    file.close();
    assert(!load() && !save(base,c));
    const auto found=apps::running();
    assert(found.complete && found.found.contains("modes_test"));
}
