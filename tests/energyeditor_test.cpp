#include "energyeditor.hpp"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QEventLoop>
#include <QLineEdit>
#include <QPushButton>
#include <QTemporaryDir>
#include <cassert>

namespace {
void debounce() {
    ktc::detail::EditorMemo memo("editor/test-v1");
    int reads=0;
    QEventLoop wait;
    memo.bind([&]{
        ++reads;
        wait.quit();
        return QJsonObject{{"edits",reads}};
    },[]{assert(false);});
    memo.changed();
    memo.changed();
    assert(reads==0 && memo.read().isEmpty());
    constexpr auto timeout=std::chrono::seconds(3);
    QTimer::singleShot(timeout,&wait,&QEventLoop::quit);
    wait.exec();
    assert(reads==1 && memo.read()["edits"]==1);
    memo.flush();
    assert(reads==1);
    memo.changed();
    memo.reset();
    memo.flush();
    assert(reads==1 && memo.read().isEmpty());
}
}

int main(int argc,char **argv) {
    QTemporaryDir root;
    assert(root.isValid());
    qputenv("HOME",root.path().toUtf8());
    qputenv("XDG_CONFIG_HOME",root.path().toUtf8());
    QApplication app(argc,argv);
    debounce();
    using namespace ktc;
    QString error;
    {
        EnergyEditor editor;
        editor.findChild<QLineEdit*>("applicationTitle")->setText("Game");
        editor.findChild<QLineEdit*>("applicationExecutable")->setText("Example.exe");
        editor.findChild<QComboBox*>("applicationAc")->setCurrentIndex(1);
        editor.findChild<QCheckBox*>("applicationAuto")->setChecked(true);
        editor.findChild<QCheckBox*>("applicationFans")->setChecked(true);
        auto *layout=editor.findChild<QComboBox*>("applicationLayout");
        layout->setCurrentIndex(layout->findData("quiet"));
        editor.shutdown();
        assert(!editor.active());
    }
    {
        EnergyEditor restored;
        assert(restored.findChild<QLineEdit*>("applicationTitle")->text()=="Game");
        assert(restored.findChild<QLineEdit*>("applicationExecutable")->text()=="Example.exe");
        assert(restored.findChild<QCheckBox*>("applicationAuto")->isChecked());
        assert(restored.findChild<QCheckBox*>("applicationFans")->isChecked());
        assert(restored.findChild<QComboBox*>("applicationLayout")->currentData()=="quiet");
        assert(!restored.active() && !restored.hasAutomaticRule() && apps::load(error)==apps::Rules{} && error.isEmpty());
        restored.findChild<QPushButton*>("applicationSave")->click();
        assert(restored.hasAutomaticRule() && !restored.automationReady());
        assert(restored.findChild<QComboBox*>("applicationProfiles")->count()==1);
        restored.findChild<QLineEdit*>("applicationTitle")->setText("Incomplete");
    }
    auto collection=apps::load(error);
    assert(collection && collection->size()==1 && collection->front().title=="Game");
    assert(collection->front().cooling==curve::quiet() && collection->front().automatic);
    {
        EnergyEditor editor;
        assert(editor.findChild<QLineEdit*>("applicationTitle")->text()=="Incomplete");
        assert(!editor.active() && apps::load(error)==collection);
    }
    auto changed=*collection;
    changed.front().ac="power-saver";
    assert(apps::save(*collection,changed).isEmpty());
    EnergyEditor editor;
    assert(editor.findChild<QLineEdit*>("applicationTitle")->text()=="Game");
    assert(editor.findChild<QComboBox*>("applicationAc")->currentData()=="power-saver");
    assert(!editor.active() && apps::load(error)==changed);
}
