#include "app_update.hpp"
#include <QApplication>
#include <QCheckBox>
#include <QEventLoop>
#include <QLabel>
#include <QPlainTextEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QVBoxLayout>
#include <cassert>

using namespace ktc::home;
namespace {
void waitUntil(const std::function<bool()> &done) {
    if (done()) return;
    QEventLoop loop;
    QTimer poll;
    QObject::connect(&poll,&QTimer::timeout,&loop,[&] {if (done()) loop.quit();});
    poll.start(10);
    QTimer::singleShot(5000,&loop,&QEventLoop::quit);
    loop.exec();
    assert(done());
}
}
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    QTemporaryDir tmp;
    assert(tmp.isValid());
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,tmp.path());
    {
        QWidget owner;
        AppUpdate embedded(new QVBoxLayout(&owner));
        assert(owner.findChild<QPushButton *>("checkUpdate")->isEnabled());
        const auto history=owner.findChild<QPlainTextEdit *>("releaseNotes")->toPlainText();
        assert(history.startsWith(KTC_VERSION) && history.contains("0.27.0") && history.contains("0.26.0"));
        auto *automatic=owner.findChild<QCheckBox *>("autoUpdate");
        assert(!automatic->isChecked());
        automatic->click();
    }
    const QByteArray worker=R"PY(
import sys,json
v='88.12.1'
sha='a'*40
if sys.argv[1]=='check':
    print(json.dumps(dict(step='candidate',version=v,commit=sha)),flush=True)
    print(json.dumps(dict(step='note',text='wrong commit',commit='b'*40)),flush=True)
    print(json.dumps(dict(step='note',text='New update',commit=sha)),flush=True)
elif sys.argv[1]=='prepare' and sys.argv[3:]==[v,sha]:
    print(json.dumps(dict(step='ready')),flush=True)
    if sys.stdin.readline()=='install\n':
        print(json.dumps(dict(step='installed',version=v)),flush=True)
else:
    sys.exit(1)
)PY";
    QWidget owner;
    AppUpdate update(new QVBoxLayout(&owner),worker);
    auto *check=owner.findChild<QPushButton *>("checkUpdate");
    auto *apply=owner.findChild<QPushButton *>("applyUpdate");
    auto *cancel=owner.findChild<QPushButton *>("cancelUpdate");
    owner.show();
    int notices=0;
    update.notify=[&](const QString &message){assert(message.contains("88.12.1"));++notices;};
    update.startup();
    assert(!check->isEnabled());
    check->click();
    waitUntil([&]{return check->isEnabled();});
    assert(notices==1 && apply->isVisible());
    assert(owner.findChild<QPlainTextEdit *>("releaseNotes")->toPlainText()=="New update");
    const auto confirm=[&](QMessageBox::StandardButton response) {
        apply->click();
        assert(update.busy());
        auto *box=qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        assert(box && box->detailedText().contains(QString(40,'a')));
        box->button(response)->click();
    };
    confirm(QMessageBox::Cancel);
    assert(!update.busy() && check->isEnabled());
    confirm(QMessageBox::Ok);
    waitUntil([&]{return !update.busy();});
    assert(cancel->isVisible() && !check->isEnabled());
    cancel->click();
    waitUntil([&]{return check->isEnabled();});
    assert(!apply->isVisible());
    check->click();
    waitUntil([&]{return check->isEnabled();});
    int quits=0;
    update.requestQuit=[&] {
        ++quits;
        apply->click();
        if (quits==2) update.shutdown();
    };
    confirm(QMessageBox::Ok);
    assert(owner.findChild<QDialog *>("updateWindow")->isVisible());
    waitUntil([&]{return quits==1;});
    assert(quits==1 && !update.commit([](QString){assert(false);}));
    apply->click();
    assert(quits==2);
    int completed=0;
    assert(update.commit([&](QString error){assert(error.isEmpty());++completed;}));
    assert(update.installing() && !update.commit([](QString){assert(false);}));
    waitUntil([&]{return !update.busy();});
    assert(completed==1 && !owner.findChild<QDialog *>("updateWindow")->isVisible());
    update.drainOnExit();
    {
        QWidget main;
        AppUpdate single(new QVBoxLayout(&main),worker);
        main.show();
        int calls=0,stops=0,installed=0;
        single.pendingWork=[&]{return calls++==0;};
        single.requestQuit=[&]{
            ++stops;
            single.shutdown();
            assert(single.commit([&](QString error){assert(error.isEmpty());++installed;}));
            main.hide();
            assert(main.findChild<QDialog *>("updateWindow")->isVisible());
        };
        auto *install=main.findChild<QPushButton *>("applyUpdate");
        single.startup();
        waitUntil([&]{return install->isVisible();});
        install->click();
        auto *question=qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        assert(question && question->defaultButton()==question->button(QMessageBox::Cancel));
        question->button(QMessageBox::Ok)->click();
        waitUntil([&]{return installed>0;});
        assert(calls==2 && stops==1 && installed==1 && !single.busy());
        single.drainOnExit();
    }
}
