#include "powermizer.hpp"
#include <QApplication>
#include <QComboBox>
#include <QElapsedTimer>
#include <QFile>
#include <QMessageBox>
#include <QPushButton>
#include <QTemporaryDir>
#include <QThread>
#include <QThreadPool>
#include <QTimer>
#include <cassert>
#include <cstdio>

namespace {
constexpr int waitMs=3500,delayMs=450;

// Run this binary as the settings helper. Only the private test directory is used.
int fakeSettings(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    const auto args=app.arguments().mid(1);
    assert(args.size()==4 && args[0]=="--no-config" && args[1]=="-t");
    const auto base=qEnvironmentVariable("XDG_RUNTIME_DIR");
    const auto read=args[2]=="-q";
    assert(!base.isEmpty() && (read || args[2]=="-a"));
    QFile actions(base+"/actions");
    assert(actions.open(QIODevice::Append) && actions.write(read?"R":"W")==1);
    actions.close();
    if (QFile::exists(base+(read?"/hold-read":"/hold-write"))) QThread::msleep(delayMs);
    QFile mode(base+"/mode");
    if (read) {
        assert(args[3]=="[gpu:0]/GPUPowerMizerMode");
        if (!mode.exists()) std::puts("0");
        else {
            assert(mode.open(QIODevice::ReadOnly));
            std::puts(mode.readAll().constData());
        }
    } else {
        assert(args[3].startsWith("[gpu:0]/GPUPowerMizerMode="));
        assert(mode.open(QIODevice::WriteOnly) && mode.write(args[3].right(1).toLatin1())==1);
    }
    return 0;
}

template<class Predicate>
void until(Predicate ready) {
    QElapsedTimer timer;
    timer.start();
    while (!ready()) {
        assert(timer.elapsed()<waitMs);
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
}
}

int main(int argc,char **argv) {
    if (argc>1) return fakeSettings(argc,argv);
    using namespace ktc::powermizer;
    assert(parse("0\n")==adaptive && parse("1")==performance && parse(" 2 ")==automatic);
    for (const auto *invalid:{"","3","-1","1\n2","N/A","01","0; foo","\n"})
        assert(parse(invalid)==unknown);
    int mode=adaptive,reads=0,writes=0;
    auto read=[&] { ++reads; return mode; };
    auto assign=[&](int value){++writes; mode=value; return true;};
    assert(change(unknown,performance,read,assign).mode==unknown);
    assert(change(adaptive,3,read,assign).mode==unknown);
    assert(change(adaptive,adaptive,read,assign).mode==unknown);
    assert(!reads && !writes);
    assert(change(performance,automatic,read,assign).mode==adaptive);
    assert(reads==1 && !writes);
    assert(change(adaptive,performance,read,assign).mode==performance);
    assert(reads==3 && writes==1);
    auto missing=[&](int){mode=unknown;return false;};
    assert(change(performance,automatic,read,missing).mode==unknown);
    assert(reads==5 && writes==1);
    assert(change(automatic,adaptive,read,assign).mode==unknown);
    assert(reads==6 && writes==1);
    mode=adaptive;
    assert(change(adaptive,automatic,read,[](int){return true;}).mode==adaptive);
    assert(reads==8 && writes==1);

    QTemporaryDir dir;
    assert(dir.isValid());
    qputenv("XDG_RUNTIME_DIR",QFile::encodeName(dir.path()));
    QApplication app(argc,argv);
    qsizetype begin=0;
    const auto actions=[&] {
        QFile file(dir.filePath("actions"));
        assert(file.open(QIODevice::ReadOnly));
        return file.readAll().sliced(begin);
    };
    const auto page=[&] {
        auto widget=std::make_unique<ktc::PowerMizer>(nullptr,app.applicationFilePath());
        widget->show();
        until([&]{return widget->findChild<QComboBox *>()->isEnabled();});
        return widget;
    };
    auto widget=page();
    assert(actions()=="R");
    begin+=actions().size();
    const auto apply=[&](int target,bool mutate=false) {
        auto *combo=widget->findChild<QComboBox *>();
        auto *accept=widget->findChildren<QPushButton *>().last();
        auto *reload=widget->findChildren<QPushButton *>().first();
        combo->setCurrentIndex(combo->findData(target));
        assert(accept->isEnabled() && reload->isEnabled());
        QTimer::singleShot(0,[&] {
            auto *dialog=qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            assert(dialog && !combo->isEnabled() && !accept->isEnabled() && !reload->isEnabled());
            if (mutate) combo->setCurrentIndex(combo->findData(automatic));
            accept->click();
            reload->click();
            dialog->button(QMessageBox::Yes)->click();
        });
        accept->click();
        accept->click();
        assert(!accept->isEnabled() && combo->isEnabled()==mutate);
    };
    apply(performance,true);
    assert(actions().isEmpty());
    apply(performance);
    until([&]{return widget->findChild<QComboBox *>()->isEnabled();});
    assert(actions()=="RWR" && widget->findChild<QComboBox *>()->currentData()==performance);
    begin+=actions().size();
    const auto destroy=[&] {
        QElapsedTimer timer;
        timer.start();
        widget.reset();
        assert(timer.elapsed()<delayMs/2);
        assert(QThreadPool::globalInstance()->waitForDone(waitMs));
        QCoreApplication::processEvents();
        assert(!QFile::exists(dir.filePath("ktc-cooling.lock")));
    };
    // Shutdown wins before the preflight query completes. No assignment follows.
    QFile hold(dir.filePath("hold-read"));
    assert(hold.open(QIODevice::WriteOnly));
    apply(automatic);
    until([&]{return actions()=="R";});
    widget->shutdown();
    destroy();
    assert(actions()=="R" && hold.remove());

    // If assignment wins, the worker must complete readback after widget teardown.
    widget=page();
    begin+=actions().size();
    hold.setFileName(dir.filePath("hold-write"));
    assert(hold.open(QIODevice::WriteOnly));
    apply(automatic);
    until([&]{return actions()=="RW";});
    destroy();
    assert(actions()=="RWR" && hold.remove());

    // A delayed refresh also has no dependency on the widget's lifetime.
    widget=page();
    begin+=actions().size();
    hold.setFileName(dir.filePath("hold-read"));
    assert(hold.open(QIODevice::WriteOnly));
    widget->findChildren<QPushButton *>().first()->click();
    until([&]{return actions()=="R";});
    destroy();
    assert(actions()=="R" && hold.remove());

    // A mode must revert only a verified assignment that it still owns.
    const auto helper=app.applicationFilePath();
    auto phase=std::make_shared<std::atomic<Phase>>(Phase::Checking);
    begin+=actions().size();
    auto state=ktc::powermizer::apply(performance,phase,helper);
    assert(state.changed() && state.previous==automatic && state.error.isEmpty());
    assert(actions()=="RRWR");
    assert(restore(state,helper).isEmpty() && actions()=="RRWRRWR");
    phase->store(Phase::Checking);
    state=ktc::powermizer::apply(performance,phase,helper);
    assert(state.changed());
    QFile external(dir.filePath("mode"));
    assert(external.open(QIODevice::WriteOnly) && external.write("0")==1);
    external.close();
    begin+=actions().size();
    assert(!restore(state,helper).isEmpty() && actions()=="R");
    phase->store(Phase::Closing);
    assert(!ktc::powermizer::apply(performance,phase,helper).changed() && actions()=="R");
}
