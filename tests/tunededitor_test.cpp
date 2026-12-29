#include "tunededitor.hpp"
#include "language.hpp"
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTemporaryDir>
#include <QThreadPool>
#include <cassert>

namespace {
using namespace ktc::tuned;

void create(const QString &file,const QByteArray &contents) {
    assert(QDir().mkpath(QFileInfo(file).absolutePath()));
    QFile f(file);
    assert(f.open(QIODevice::WriteOnly|QIODevice::NewOnly));
    assert(f.write(contents)==contents.size() && f.flush());
}

void mapping(const QString &root) {
    create(root+"/etc/tuned/ppd.conf","[profiles]\nperformance=xmg-leistung\nbalanced=balanced\npower-saver=../escape\n[battery]\nbalanced=balanced-battery\n");
    create(root+"/etc/tuned/active_profile","xmg-leistung\n");
    create(root+"/etc/tuned/profiles/xmg-leistung/tuned.conf","[main]\ninclude=throughput-performance\n[cpu]\ngovernor=powersave\n");
    create(root+"/usr/lib/tuned/profiles/throughput-performance/tuned.conf","[cpu]\nboost=1\ngovernor=performance\nenergy_performance_preference=performance\n");
    create(root+"/usr/lib/tuned/profiles/balanced/tuned.conf","[main]\ninclude=balanced-battery\n");
    create(root+"/usr/lib/tuned/profiles/balanced-battery/tuned.conf","[main]\ninclude=balanced\n");
    const auto info=inspect(root);
    assert(info.active=="xmg-leistung" && info.ac["performance"]==info.active);
    assert(info.battery["performance"]==info.active && info.battery["balanced"]=="balanced-battery");
    assert(!info.ac.contains("power-saver") && !info.defaults.contains("balanced"));
    assert(info.defaults["xmg-leistung"]=="Governor powersave   ·   EPP performance   ·   Boost 1");
}

void drafts(const QString &root) {
    const Draft quiet{"hotel","balanced","powersave","balance_power","0"};
    const Draft gaming{"xmg-play","throughput-performance","performance","performance","1"};
    const QByteArray expected="[main]\nsummary=XMG Thermik hotel\ninclude=balanced\n\n[cpu]\ngovernor=powersave\nenergy_performance_preference=balance_power\nboost=0\n";
    assert(render(quiet)==expected);
    assert(render(gaming).endsWith("boost=1\n"));
    assert(render({"test","balanced",{},{},{}}).endsWith("include=balanced\n"));
    for (const auto &bad:{"","../outside","balanced","test\n[script]","a=b","$exec","-bad"}) {
        auto invalid=quiet;
        invalid.name=bad;
        assert(render(invalid).isEmpty());
    }
    auto bad=quiet;
    bad.governor="performance\nboost=1";
    assert(render(bad).isEmpty());
    bad=quiet;
    bad.base="x\n[script]";
    assert(render(bad).isEmpty());
    bad=quiet;
    bad.epp="turbo";
    assert(render(bad).isEmpty());
    bad=quiet;
    bad.boost="true";
    assert(render(bad).isEmpty());
    QString error;
    assert(load(error).isEmpty() && error.isEmpty());
    Drafts old{{quiet.name,quiet}},next=old;
    next.insert(gaming.name,gaming);
    assert(save({},old).isEmpty());
    assert(!save({},next).isEmpty());
    assert(load(error)==old && error.isEmpty());
    assert(save(old,next).isEmpty());
    assert(load(error)==next && error.isEmpty());
    assert(!save(next,{{bad.name,bad}}).isEmpty());
    assert(!exportNew("",quiet).isEmpty());
    assert(exportNew(root,quiet).isEmpty());
    assert(!exportNew(root,gaming).isEmpty());
    QFile saved(root+"/tuned.conf");
    assert(saved.open(QIODevice::ReadOnly) && saved.readAll()==expected);
    const auto linkDir=root+"/linked";
    assert(QDir().mkpath(linkDir));
    assert(QFile::link(saved.fileName(),linkDir+"/tuned.conf"));
    assert(!exportNew(linkDir,gaming).isEmpty());
    assert(saved.seek(0) && saved.readAll()==expected);
}

void remembered(const QString &root) {
    auto show=[](ktc::TunedEditor &view){
        view.show();
        assert(QThreadPool::globalInstance()->waitForDone(5000));
        QApplication::processEvents();
    };
    QString error;
    const auto collection=load(error);
    assert(error.isEmpty());
    const auto path=root+"/etc/tuned/profiles/balanced/tuned.conf";
    create(path,"[cpu]\nboost=1\n");
    {
        ktc::TunedEditor view(nullptr,root);
        show(view);
        auto *names=view.findChild<QComboBox*>("tunedDrafts");
        names->setCurrentIndex(names->findData("hotel"));
        view.findChild<QLineEdit*>("tunedName")->setText("partial");
        view.findChild<QComboBox*>("tunedBoost")->setCurrentIndex(0);
    }
    {
        ktc::TunedEditor view(nullptr,root);
        show(view);
        assert(view.findChild<QComboBox*>("tunedDrafts")->currentData()=="hotel");
        assert(view.findChild<QLineEdit*>("tunedName")->text()=="partial");
        assert(view.findChild<QComboBox*>("tunedBoost")->currentIndex()==0);
        assert(load(error)==collection && error.isEmpty());
    }
    assert(QFile::remove(path));
    create(path,"[cpu]\nboost=0\n");
    ktc::TunedEditor changed(nullptr,root);
    show(changed);
    assert(changed.findChild<QLineEdit*>("tunedName")->text().isEmpty());
    assert(load(error)==collection && error.isEmpty());
}

void editor(const QString &root) {
    ktc::TunedEditor view(nullptr,root);
    view.resize(930,500);
    view.show();
    view.setProfile("performance");
    auto *names=view.findChild<QComboBox*>("tunedDrafts");
    auto *name=view.findChild<QLineEdit*>("tunedName");
    auto *saveButton=view.findChild<QPushButton*>("tunedSave");
    auto *preview=view.findChild<QPlainTextEdit*>();
    assert(names && name && saveButton && preview);
    assert(QThreadPool::globalInstance()->waitForDone(5000));
    QApplication::processEvents();
    assert(names->isEnabled() && names->count()==3 && !saveButton->isEnabled());
    names->setCurrentIndex(names->findData("hotel"));
    assert(name->text()=="hotel");
    const auto *base=view.findChild<QComboBox*>("tunedBase");
    if (base->findText("balanced")>=0) {
        assert(preview->toPlainText().contains("energy_performance_preference=balance_power"));
        name->setText("new-draft");
        assert(saveButton->isEnabled());
        saveButton->click();
        assert(names->count()==4 && names->currentData()=="new-draft");
    }
    name->setText("../invalid");
    assert(!saveButton->isEnabled());
    assert(!view.grab().isNull());
}
}

int main(int argc,char **argv) {
    QTemporaryDir dir;
    assert(dir.isValid());
    qputenv("HOME",dir.path().toUtf8());
    qputenv("XDG_CONFIG_HOME",dir.path().toUtf8());
    QApplication app(argc,argv);
    mapping(dir.path());
    drafts(dir.path());
    remembered(dir.path()+"/fixture");
    editor(dir.path()+"/fixture");
    {
        ktc::TunedEditor earlyClose(nullptr,dir.path()+"/fixture");
        earlyClose.show();
    }
    assert(QThreadPool::globalInstance()->waitForDone(5000));
    QApplication::processEvents();
}
