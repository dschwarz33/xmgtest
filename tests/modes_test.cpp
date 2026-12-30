#include "modes.hpp"
#include <QCoreApplication>
#include <QFile>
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
    c.modes[Performance].programs={"render"};
    c.modes[Balanced].programs={"music"};
    c.modes[Gamer].fan="Leise";
    c.modes[Gamer].wifi=QUuid::createUuid();
    c.modes[Gamer].switchWifi=true;
    c.powers["Gaming"]={"performance","xmg-leistung","powersave",1};
    c.modes[Gamer].power="Gaming";
    c.automatic=true;
    assert(choose(c,{})==Balanced);
    assert(choose(c,{"render","music"})==Performance);
    assert(choose(c,{"render","steam"})==Gamer);
    assert(choose(c,{apps::key("pathofexilesteam.exe")})==Gamer);
    assert(wanted(c).size()==4);
    assert(save(base,c) && load()==c);
    assert(!save(base,base));
    auto bad=c;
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
    assert(file.open(QIODevice::WriteOnly));
    file.write("{\"automatic\":true}");
    file.close();
    assert(!load() && !save(base,c));
    const auto found=apps::running();
    assert(found.complete && found.found.contains("modes_test"));
}
