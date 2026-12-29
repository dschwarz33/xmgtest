#include "oasis_log.hpp"
#include "oasis_log_limits.h"
#include "language.hpp"

#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QThreadPool>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrentRun>

#include <cerrno>
#include <fcntl.h>
#include <mutex>
#include <sys/file.h>
#include <unistd.h>
#include <utility>

namespace ktc {
namespace {
using namespace oasis_log;
using Level=OasisLog::Level;
struct Severity {
    QString text;
    const char *tag;
    QColor color;
};
Severity describe(Level level) {
    switch (level) {
    case Level::Info:return {"Info","INFO",QColor("#73e5ce")};
    case Level::Warning:return {ui::tr("Warnung","Warning"),"WARN",QColor("#ffc578")};
    case Level::Error:break;
    }
    return {ui::tr("Fehler","Error"),"ERROR",QColor("#ff9499")};
}

QString summary(const QString &message) {
    if (message.size()>maxInputChars)
        return ui::tr("Überlange Meldung ausgeblendet","Oversized message suppressed");
    auto line=message.simplified();
    for (auto &ch:line)
        if (!ch.isPrint() && !ch.isSurrogate()) ch=QChar::ReplacementCharacter;
    // Defend against accidental addresses, masked device labels, BlueZ paths,
    // UUIDs and the compact selection or binding identifiers. Redact before clipping.
    static const QRegularExpression identifiers(QStringLiteral(
        R"((?:[a-f0-9]{2}[:_-]){5}[a-f0-9]{2}|(?:…|\.{3}):[a-f0-9]{2}:[a-f0-9]{2}|[a-f0-9]{32,}|[a-f0-9]{8}(?:-[a-f0-9]{4}){3}-[a-f0-9]{12})"),
        QRegularExpression::CaseInsensitiveOption);
    line.replace(identifiers,QStringLiteral("[…]"));
    if (line.size()>log_view::excerptChars) {
        line.truncate(log_view::excerptChars);
        if (line.back().isHighSurrogate()) line.chop(1);
        line+=u'…';
    }
    return line;
}

QString stateBase() {
    const auto path=qEnvironmentVariable("XDG_STATE_HOME");
    return QDir::isAbsolutePath(path) ? QDir::cleanPath(path) : QDir::homePath()+"/.local/state";
}

struct Descriptor {
    int fd;
    explicit Descriptor(int handle):fd(handle) {}
    ~Descriptor() { if (fd>=0) ::close(fd); }
    Descriptor(const Descriptor &)=delete;
    Descriptor &operator=(const Descriptor &)=delete;
};
bool safeDirectory(int fd) {
    struct stat s{};
    return fd>=0 && ::fstat(fd,&s)==0 && S_ISDIR(s.st_mode) && s.st_uid==::geteuid() &&
        !(s.st_mode&(S_IWGRP|S_IWOTH));
}
bool privateFile(const struct stat &s) {
    return S_ISREG(s.st_mode) && s.st_uid==::geteuid() && s.st_nlink==1 &&
        (s.st_mode&permissionMask)==fileMode;
}
bool writeBytes(int fd,const QByteArray &block) {
    qsizetype offset=0;
    while (offset<block.size()) {
        const auto count=::write(fd,block.constData()+offset,size_t(block.size()-offset));
        if (count<0 && errno==EINTR) continue;
        if (count<=0) return false;
        offset+=count;
    }
    return true;
}

enum class Failure { None, Directory, Busy, Unsafe, Write };
Failure writeBatch(const QString &base,const QByteArray &block) {
    if (!QDir::isAbsolutePath(base) || !QDir().mkpath(base)) return Failure::Directory;
    const int dirFlags=O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW;
    const Descriptor root(::open(QFile::encodeName(base).constData(),dirFlags));
    if (!safeDirectory(root.fd) ||
        (::mkdirat(root.fd,directoryName,directoryMode)<0 && errno!=EEXIST)) return Failure::Directory;
    const Descriptor dir(::openat(root.fd,directoryName,dirFlags));
    if (!safeDirectory(dir.fd)) return Failure::Directory;
    // Serialize the size check, rotation and append between independent instances.
    // Never wait behind a different writer or follow user-supplied log links.
    if (::flock(dir.fd,LOCK_EX|LOCK_NB)!=0) return Failure::Busy;
    const int flags=O_WRONLY|O_APPEND|O_CREAT|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK;
    const Descriptor file(::openat(dir.fd,currentName,flags,fileMode));
    struct stat state{};
    if (file.fd<0 || ::fstat(file.fd,&state)<0 || !privateFile(state)) return Failure::Unsafe;
    if (state.st_size<=fileBytes-block.size())
        return writeBytes(file.fd,block) ? Failure::None : Failure::Write;

    struct stat previous{};
    if (::fstatat(dir.fd,previousName,&previous,AT_SYMLINK_NOFOLLOW)==0) {
        if (!privateFile(previous)) return Failure::Unsafe;
    } else if (errno!=ENOENT) return Failure::Unsafe;
    if (::renameat(dir.fd,currentName,dir.fd,previousName)<0) return Failure::Write;
    const Descriptor next(::openat(dir.fd,currentName,flags|O_EXCL,fileMode));
    if (next.fd<0 || ::fstat(next.fd,&state)<0 || !privateFile(state)) return Failure::Unsafe;
    return writeBytes(next.fd,block) ? Failure::None : Failure::Write;
}

struct Result {
    qsizetype unconfirmed=0;
    Failure issue=Failure::None;
};

// The pool job owns no QWidget, timer or borrowed pointers. It empties the
// bounded queue even if the view is destroyed during a write.
struct Journal {
    const QString base=stateBase();
    std::mutex mutex;
    QByteArray pending;
    int count=0;
    bool running=false;

    bool enqueue(const QByteArray &line) {
        std::lock_guard lock(mutex);
        if (count>=log_view::entryLimit || line.size()>fileBytes-pending.size()) return false;
        // Own the bytes before publishing the batch to another thread.
        pending.append(line.constData(),line.size());
        ++count;
        return true;
    }
    bool claim() {
        std::lock_guard lock(mutex);
        if (!count || running) return false;
        running=true;
        return true;
    }
    Result drain() {
        Result result;
        for (;;) {
            QByteArray batch;
            int lines;
            {
                std::lock_guard lock(mutex);
                if (!count) {
                    running=false;
                    return result;
                }
                lines=std::exchange(count,0);
                batch.swap(pending);
            }
            const auto issue=writeBatch(base,batch);
            if (issue!=Failure::None) {
                result.unconfirmed+=lines;
                result.issue=issue;
            }
        }
    }
};

enum Column { Time,SeverityColumn,Message,Columns };
QString explain(Failure issue) {
    switch (issue) {
    case Failure::None:return ui::tr("Puffer voll","Buffer full");
    case Failure::Directory:return ui::tr("Ordner nicht verfügbar","Folder unavailable");
    case Failure::Busy:return ui::tr("Datei belegt","File busy");
    case Failure::Unsafe:return ui::tr("Datei oder Rechte prüfen","Check file permissions");
    case Failure::Write:return ui::tr("Schreibfehler","Write error");
    }
    return {};
}
}

struct OasisLog::State {
    std::shared_ptr<Journal> journal=std::make_shared<Journal>();
    QTimer batch;
    QFutureWatcher<Result> writer;
    // Includes the interval between worker completion and GUI delivery.
    bool watching=false;
    qsizetype unconfirmed=0;
    Failure issue=Failure::None;
    QComboBox *level=new QComboBox;
    QLineEdit *query=new QLineEdit;
    QLabel *count=new QLabel;
    QLabel *status=new QLabel;
    QTableWidget *table=new QTableWidget(0,Columns);
    void refresh() {
        const auto wanted=level->currentData();
        const auto term=query->text().trimmed();
        int visible=0;
        for (int i=0;i<table->rowCount();++i) {
            const bool match=(!wanted.isValid() || table->item(i,SeverityColumn)->data(Qt::UserRole)==wanted) &&
                table->item(i,Message)->text().contains(term,Qt::CaseInsensitive);
            table->setRowHidden(i,!match);
            if (match) ++visible;
        }
        count->setText(ui::tr("%1 von %2","%1 of %2").arg(visible).arg(table->rowCount()));
    }
    void progress() {
        if (unconfirmed) {
            status->setStyleSheet("color:#ffc578;");
            status->setText(ui::tr("%1 · %2 Einträge ohne Schreibbestätigung",
                                   "%1 · %2 entries without write confirmation").arg(explain(issue)).arg(unconfirmed));
        } else if (watching)
            status->setText(ui::tr("Wird gespeichert …","Saving …"));
        else if (batch.isActive())
            status->setText(ui::tr("Vorgemerkt","Pending"));
        else status->setText(ui::tr("Datei aktualisiert","File updated"));
    }
    void schedule() {
        if (!watching && !batch.isActive()) batch.start();
        progress();
    }
    void submit() {
        if (watching || !journal->claim()) {progress();return;}
        watching=true;
        writer.setFuture(QtConcurrent::run([job=journal] {return job->drain();}));
        progress();
    }
};

OasisLog::OasisLog(QWidget *parent):QWidget(parent),d(std::make_unique<State>()) {
    auto &s=*d;
    auto *layout=new QVBoxLayout(this);
    layout->setContentsMargins(0,0,0,0);
    auto *bar=new QHBoxLayout;
    auto *heading=new QLabel(ui::tr("OASIS-Protokoll","OASIS log"));
    heading->setObjectName("heading");
    bar->addWidget(heading);
    bar->addStretch();
    s.level->setObjectName("oasisLogLevel");
    s.level->setAccessibleName(ui::tr("Protokollstufe","Log level"));
    s.level->addItem(ui::tr("Alle Stufen","All levels"));
    for (const auto value:{Level::Info,Level::Warning,Level::Error})
        s.level->addItem(describe(value).text,int(value));
    bar->addWidget(s.level);
    s.query->setObjectName("oasisLogSearch");
    s.query->setPlaceholderText(ui::tr("Meldungen durchsuchen","Search messages"));
    s.query->setAccessibleName(s.query->placeholderText());
    s.query->setMaxLength(log_view::queryChars);
    s.query->setClearButtonEnabled(true);
    s.query->setStyleSheet("QLineEdit {background:#152935; padding:7px; border:1px solid #446274; border-radius:7px;}");
    bar->addWidget(s.query,1);
    s.count->setObjectName("sub");
    s.count->setMinimumWidth(s.count->fontMetrics().horizontalAdvance(
        ui::tr("%1 von %2","%1 of %2").arg(log_view::entryLimit).arg(log_view::entryLimit)));
    bar->addWidget(s.count);
    layout->addLayout(bar);

    auto *table=s.table;
    table->setObjectName("oasisLogEntries");
    table->setAccessibleName(heading->text());
    table->setMinimumHeight(tableHeightPx);
    table->setHorizontalHeaderLabels({ui::tr("Ortszeit","Local time"),ui::tr("Stufe","Level"),
                                      ui::tr("Meldung","Message")});
    table->setShowGrid(false);
    table->setAlternatingRowColors(true);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setStyleSheet(
        "QTableWidget {background:#12232e; alternate-background-color:#172c38; border:1px solid #304b58;"
        "border-radius:8px; selection-background-color:#245265; selection-color:white;}"
        "QTableWidget::item {padding:5px;}"
        "QHeaderView::section {background:#213c4c; color:#c6dce7; padding:7px; border:0px; font-weight:600;}");
    table->ensurePolished();
    auto *header=table->horizontalHeader();
    header->setDefaultAlignment(Qt::AlignLeft|Qt::AlignVCenter);
    header->setSectionResizeMode(QHeaderView::Fixed);
    header->setSectionResizeMode(Message,QHeaderView::Stretch);
    header->resizeSection(Time,table->fontMetrics().horizontalAdvance("00:00:00.000")+columnInsetPx);
    auto bold=table->font();
    bold.setBold(true);
    header->resizeSection(SeverityColumn,QFontMetrics(bold).horizontalAdvance(describe(Level::Warning).text)+columnInsetPx);
    table->verticalHeader()->setVisible(false);
    table->verticalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    layout->addWidget(table,1);

    auto *footer=new QHBoxLayout;
    auto *file=new QLineEdit(s.journal->base+"/"+directoryName+"/"+currentName);
    file->setObjectName("oasisLogFile");
    file->setAccessibleName(ui::tr("Pfad der Protokolldatei","Log file path"));
    file->setToolTip(ui::tr("Lokale Datei mit UTC-Zeit · 1 MiB und eine Vorgängerdatei",
                            "Local file in UTC · 1 MiB and one previous file"));
    file->setReadOnly(true);
    file->setFrame(false);
    file->setCursorPosition(file->text().size());
    file->setStyleSheet("color:#aac2cf; background:transparent;");
    footer->addWidget(file,1);
    s.status->setObjectName("oasisLogStatus");
    s.status->setText(ui::tr("Noch keine Einträge","No entries yet"));
    s.status->setStyleSheet("color:#73e5ce;");
    s.status->setSizePolicy(QSizePolicy::Minimum,QSizePolicy::Preferred);
    footer->addWidget(s.status);
    layout->addLayout(footer);

    connect(s.level,&QComboBox::currentIndexChanged,this,[this]{d->refresh();});
    connect(s.query,&QLineEdit::textChanged,this,[this]{d->refresh();});
    s.batch.setSingleShot(true);
    s.batch.setInterval(batchDelay);
    connect(&s.batch,&QTimer::timeout,this,[this]{d->submit();});
    connect(&s.writer,&QFutureWatcher<Result>::finished,this,[this] {
        const auto result=d->writer.result();
        d->watching=false;
        if (result.unconfirmed) {
            d->issue=result.issue;
            d->unconfirmed+=result.unconfirmed;
        }
        // Events can arrive after the final drain but before this callback.
        d->submit();
    });
    s.refresh();
}

OasisLog::~OasisLog() {
    d->batch.stop();
    // A widget can disappear before the coalescing deadline or before
    // finished() arrives. Exactly one worker may consume each pending line.
    if (d->journal->claim())
        QThreadPool::globalInstance()->start([job=d->journal]{job->drain();});
}

void OasisLog::append(Level level,const QString &message) {
    const auto line=summary(message);
    if (line.isEmpty()) return;
    const auto when=QDateTime::currentDateTime();
    const auto severity=describe(level);
    auto &s=*d;
    const auto record=when.toUTC().toString(Qt::ISODateWithMs)+'\t'+severity.tag+'\t'+line+'\n';
    if (!s.journal->enqueue(record.toUtf8())) {
        ++s.unconfirmed;
        s.issue=Failure::None;
    }
    s.schedule();

    const QSignalBlocker block(s.table);
    const auto row=s.table->rowCount();
    auto *scroll=s.table->verticalScrollBar();
    const bool follow=scroll->value()==scroll->maximum();
    s.table->insertRow(row);
    auto *time=new QTableWidgetItem(when.toString("HH:mm:ss.zzz"));
    time->setToolTip(when.toString(Qt::ISODateWithMs));
    time->setForeground(QColor("#a3c6dd"));
    s.table->setItem(row,Time,time);
    auto *tag=new QTableWidgetItem(severity.text);
    tag->setForeground(severity.color);
    auto bold=tag->font();
    bold.setBold(true);
    tag->setFont(bold);
    tag->setData(Qt::UserRole,int(level));
    s.table->setItem(row,SeverityColumn,tag);
    s.table->setItem(row,Message,new QTableWidgetItem(line));
    if (row>=log_view::entryLimit) s.table->removeRow(0);
    s.refresh();
    if (follow && isVisible()) s.table->scrollToBottom();
}
}
