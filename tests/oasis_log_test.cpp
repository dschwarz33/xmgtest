#include "oasis_log.hpp"
#include "oasis_log_limits.h"
#include "language.hpp"

#include <QApplication>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QSemaphore>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QThread>
#include <QThreadPool>
#include <cassert>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {
using namespace ktc;
using namespace ktc::oasis_log;
using Level=OasisLog::Level;
// Test-only deadline in milliseconds for the GUI timer and pool callbacks.
constexpr int timeoutMs=5000;
template <typename Ready>
void until(Ready ready) {
    QElapsedTimer timer;
    timer.start();
    while (!ready()) {
        assert(timer.elapsed()<timeoutMs);
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
}
QByteArray read(const QString &path) {
    QFile f(path);
    assert(f.open(QIODevice::ReadOnly));
    return f.readAll();
}
void waitForDisk() {
    assert(QThreadPool::globalInstance()->waitForDone(timeoutMs));
}
void filterAndWrite(const QString &path) {
    OasisLog widget;
    auto *table=widget.findChild<QTableWidget *>("oasisLogEntries");
    auto *filter=widget.findChild<QComboBox *>("oasisLogLevel");
    auto *search=widget.findChild<QLineEdit *>("oasisLogSearch");
    auto *status=widget.findChild<QLabel *>("oasisLogStatus");
    auto *location=widget.findChild<QLineEdit *>("oasisLogFile");
    assert(table && filter && search && status && location);
    assert(location->isReadOnly() && location->text()==path);
    assert(!QFile::exists(path));
    widget.resize(860,380);
    widget.show();
    widget.append(Level::Info,"   ");
    widget.append(Level::Info,"OASIS verbunden");
    widget.append(Level::Warning,"Durchfluss noch unbekannt");
    widget.append(Level::Error,"Fehler\nNicht gespeichert");
    assert(table->rowCount()==3 && table->columnCount()==3);
    assert(table->item(2,2)->text()=="Fehler Nicht gespeichert");
    filter->setCurrentIndex(filter->findData(int(Level::Warning)));
    assert(table->isRowHidden(0) && !table->isRowHidden(1) && table->isRowHidden(2));
    search->setText("FEHLER");
    assert(table->isRowHidden(1));
    filter->setCurrentIndex(0);
    assert(!table->isRowHidden(2));
    search->clear();
    assert(!table->isRowHidden(0));
    const auto id=QString(32,'b');
    widget.append(Level::Info,"dev_01_12_34_56_78_9A   AA:BB:CC:DD:EE:FF   …:CC:DD   saved:"+id);
    assert(!table->item(3,2)->text().contains(id));
    widget.append(Level::Info,QString(maxInputChars+1,'z'));
    assert(!widget.grab().isNull());
    until([&]{return status->text()=="Datei aktualisiert";});
    const auto all=read(path);
    assert(all.count('\n')==5 && all.contains("\tINFO\t") && all.contains("\tWARN\t") &&
           all.contains("\tERROR\tFehler Nicht gespeichert\n"));
    assert(!all.contains("CC:DD") && !all.contains("56_78") && !all.contains(id.toUtf8()));
    assert(!all.contains("zzzz"));
    const auto stamp=QDateTime::fromString(QString::fromUtf8(all.split('\t').front()),Qt::ISODateWithMs);
    assert(stamp.isValid() && stamp.timeSpec()==Qt::UTC);
    struct stat s{};
    assert(::stat(QFile::encodeName(path).constData(),&s)==0 && (s.st_mode&permissionMask)==fileMode);
}
void overflowAndFlush(const QString &path) {
    assert(QFile::remove(path));
    {
        OasisLog widget;
        auto *table=widget.findChild<QTableWidget *>("oasisLogEntries");
        auto *status=widget.findChild<QLabel *>("oasisLogStatus");
        for (int i=0;i<=log_view::entryLimit;++i) widget.append(Level::Info,QString::number(i));
        assert(table->rowCount()==log_view::entryLimit && table->item(0,2)->text()=="1");
        assert(status->text().contains("Puffer voll"));
        // Close before the batch timer has run. The accepted lines must still arrive.
    }
    waitForDisk();
    const auto all=read(path);
    assert(all.count('\n')==log_view::entryLimit);
    assert(all.contains("\tINFO\t0\n"));
    assert(!all.contains("\tINFO\t"+QByteArray::number(log_view::entryLimit)+"\n"));
}
void closeWithJobQueued(const QString &path) {
    auto *pool=QThreadPool::globalInstance();
    const auto threads=pool->maxThreadCount();
    pool->setMaxThreadCount(1);
    QSemaphore inWorker,releaseWorker;
    pool->start([&]{inWorker.release();releaseWorker.acquire();});
    assert(inWorker.tryAcquire(1,timeoutMs));
    {
        OasisLog widget;
        widget.append(Level::Info,"First pending entry");
        // The global pool cannot start the writer until the widget is gone.
        auto *status=widget.findChild<QLabel *>("oasisLogStatus");
        until([&]{return status->text()=="Wird gespeichert …";});
        widget.append(Level::Error,"Last pending entry");
    }
    releaseWorker.release();
    waitForDisk();
    pool->setMaxThreadCount(threads);
    const auto all=read(path);
    assert(all.count("First pending entry")==1 && all.count("Last pending entry")==1);
    assert(all.indexOf("First pending entry")<all.indexOf("Last pending entry"));
}
void rotateAndRejectUnsafe(const QString &path,const QString &scratch) {
    const auto previous=path+".1";
    assert(QFile::resize(path,fileBytes));
    {
        OasisLog log;
        log.append(Level::Warning,"rotate");
    }
    waitForDisk();
    assert(QFileInfo(previous).size()==fileBytes);
    assert(read(path).contains("rotate"));
    QFile other(scratch);
    assert(other.open(QIODevice::WriteOnly|QIODevice::NewOnly));
    assert(other.write("protected")==9);
    other.close();
    const auto refuse=[&] {
        OasisLog log;
        auto *status=log.findChild<QLabel *>("oasisLogStatus");
        log.append(Level::Error,"must stay in memory");
        until([&]{return status->text().contains("ohne Schreibbestätigung");});
        assert(read(scratch)=="protected");
    };
    // A concurrent writer owns the entire check/rotate/write transaction.
    const auto directory=QFile::encodeName(QFileInfo(path).absolutePath());
    const int lock=::open(directory.constData(),O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    assert(lock>=0 && ::flock(lock,LOCK_EX|LOCK_NB)==0);
    const auto before=read(path);
    refuse();
    assert(read(path)==before);
    assert(::close(lock)==0);
    assert(QFile::remove(previous) && QFile::link(scratch,previous));
    assert(QFile::resize(path,fileBytes));
    refuse();
    assert(QFileInfo(path).size()==fileBytes);
    assert(QFile::remove(path) && QFile::link(scratch,path));
    refuse();
    assert(QFile::remove(path));
    assert(::link(QFile::encodeName(scratch).constData(),QFile::encodeName(path).constData())==0);
    refuse();
    assert(QFile::remove(path));
    assert(::mkfifo(QFile::encodeName(path).constData(),fileMode)==0);
    refuse();
    assert(QFile::remove(path));
}
}

int main(int argc,char **argv) {
    QTemporaryDir tmp;
    assert(tmp.isValid());
    qputenv("HOME",QFile::encodeName(tmp.path()));
    qputenv("XDG_STATE_HOME",QFile::encodeName(tmp.path()));
    qputenv("XDG_CONFIG_HOME",QFile::encodeName(tmp.path()));
    qputenv("XDG_RUNTIME_DIR",QFile::encodeName(tmp.path()));
    QApplication app(argc,argv);
    const auto path=tmp.filePath("KeyTempControl/oasis.log");
    filterAndWrite(path);
    overflowAndFlush(path);
    closeWithJobQueued(path);
    rotateAndRejectUnsafe(path,tmp.filePath("other"));
    waitForDisk();
}
