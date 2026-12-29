#pragma once
#include "language.hpp"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QTimer>
#include <QtConcurrent/QtConcurrentRun>
#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <optional>
#include <sys/file.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace ktc::curve_draft {
// Coalesce spinner, preset and drag changes for half a second after the last edit.
inline constexpr auto editDelay=std::chrono::milliseconds{500};
// Both editors share the existing curve directory lock. Accommodate brief
// collisions while bounding lock contention during the final shutdown flush.
inline constexpr auto lockRetry=std::chrono::milliseconds{2};
inline constexpr auto lockBudget=std::chrono::milliseconds{20};
// The notebook editor must never autosave to curves.json used by CLI and login.
inline constexpr auto notebookFile="curves-draft.json";
// Bound each private JSON read to the same 4 KiB as the existing curve formats.
inline constexpr qsizetype maxBytes=4096;
// Configuration files are private. Their parent also needs owner traversal.
inline constexpr mode_t filePermissions=S_IRUSR|S_IWUSR,dirPermissions=filePermissions|S_IXUSR;
// Validate special permission bits as well as owner, group and other rights.
inline constexpr mode_t permissionsMask=S_ISUID|S_ISGID|S_ISVTX|S_IRWXU|S_IRWXG|S_IRWXO;

// An absent draft is an expected initial state. Unreadable or invalid data
// must never be treated as absence, even if a subsequent edit is valid.
struct Snapshot {
    QByteArray bytes;
    dev_t device=0;
    ino_t inode=0;
    qint64 changedSec=0,changedNs=0;
    bool operator==(const Snapshot &) const=default;
};

class File {
    QString folder;
    QByteArray name;
    int directory() const {
        if (folder.isEmpty()) return -1;
        const int fd=::open(QFile::encodeName(folder).constData(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        if (fd<0) return -1;
        struct stat s{};
        if (::fstat(fd,&s)==0 && s.st_uid==::geteuid() && !(s.st_mode&(S_IWGRP|S_IWOTH))) return fd;
        ::close(fd);
        errno=EACCES;
        return -1;
    }
    static bool acquire(int fd) {
        const auto deadline=std::chrono::steady_clock::now()+lockBudget;
        while (::flock(fd,LOCK_EX|LOCK_NB)!=0) {
            if (errno!=EWOULDBLOCK || std::chrono::steady_clock::now()>=deadline) return false;
            std::this_thread::sleep_for(lockRetry);
        }
        return true;
    }
    std::optional<Snapshot> readAt(int dir) const {
        const int fd=::openat(dir,name.constData(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
        if (fd<0) return errno==ENOENT ? std::optional{Snapshot{}} : std::nullopt;
        const auto close=qScopeGuard([fd]{::close(fd);});
        struct stat s{};
        QFile input;
        if (::fstat(fd,&s)!=0 || !S_ISREG(s.st_mode) || s.st_uid!=::geteuid() || s.st_nlink!=1 ||
            (s.st_mode&permissionsMask)!=filePermissions || s.st_size<=0 || s.st_size>maxBytes ||
            !input.open(fd,QIODevice::ReadOnly)) return {};
        const auto data=input.read(maxBytes+1);
        if (input.error()!=QFile::NoError || data.size()!=s.st_size) return {};
        return Snapshot{data,s.st_dev,s.st_ino,s.st_ctim.tv_sec,s.st_ctim.tv_nsec};
    }
public:
    explicit File(const char *filename):name(filename) {
        const auto base=QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
        if (QDir::isAbsolutePath(base) && !name.isEmpty() && !name.contains('/'))
            folder=base+"/KeyTempControl";
    }
    std::optional<Snapshot> read() const {
        if (folder.isEmpty()) return {};
        const int fd=directory();
        if (fd<0) return errno==ENOENT ? std::optional{Snapshot{}} : std::nullopt;
        const auto close=qScopeGuard([fd]{::close(fd);});
        return readAt(fd);
    }
    std::optional<Snapshot> publish(const Snapshot &expected,const QByteArray &data) const {
        if (folder.isEmpty() || data.isEmpty() || data.size()>maxBytes) return {};
        if (!QDir().mkpath(QFileInfo(folder).path()) ||
            (::mkdir(QFile::encodeName(folder).constData(),dirPermissions)!=0 && errno!=EEXIST)) return {};
        const int fd=directory();
        if (fd<0) return {};
        const auto close=qScopeGuard([fd]{::close(fd);});
        // Prepare the replacement before taking the shared editor directory
        // lock. Never block another editor while populating the temporary file.
        QTemporaryFile temp(folder+"/.curve-draft-XXXXXX");
        if (!temp.open() || !temp.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner) ||
            temp.write(data)!=data.size() || !temp.flush()) return {};
        const auto source=QFile::encodeName(temp.fileName());
        temp.close();
        if (temp.error()!=QFile::NoError || !acquire(fd) || readAt(fd)!=expected) return {};
        const auto flags=expected.bytes.isEmpty() ? RENAME_NOREPLACE : 0;
        if (::renameat2(AT_FDCWD,source.constData(),fd,name.constData(),flags)!=0) return {};
        temp.setAutoRemove(false);
        const auto after=readAt(fd);
        if (!after || after->bytes!=data) return {};
        return after;
    }
};

// One GUI-thread owner. The worker receives only immutable file data and never
// references widgets. At most one write and one coalesced edit are outstanding.
template<class Curve>
class Autosave final:public QObject {
    File file;
    QJsonObject (*encode)(const Curve &);
    QLabel *label;
    QTimer timer;
    QFutureWatcher<std::optional<Snapshot>> writer;
    std::optional<Snapshot> baseline;
    Curve confirmed,latest;
    std::optional<Curve> running;
    bool changed=false;

    void status() {
        label->setText(!baseline ? ui::tr("Entwurf nicht gespeichert. Datei prüfen.",
                                          "Draft not saved. Check the file.") :
                       running || changed ? ui::tr("Entwurf wird gespeichert …","Saving draft …") :
                       baseline->bytes.isEmpty() ? ui::tr("Automatisches Speichern","Auto-save") :
                       ui::tr("Lokal gespeichert","Saved locally"));
    }
    QByteArray serialize() const {
        const auto data=encode(latest);
        return data.isEmpty() ? QByteArray{} : QJsonDocument(data).toJson(QJsonDocument::Compact);
    }
    void complete() {
        baseline=writer.result();
        if (baseline) confirmed=*running;
        running.reset();
        changed=baseline && latest!=confirmed;
    }
    void dispatch() {
        if (!running && baseline && changed) {
            running=latest;
            writer.setFuture(QtConcurrent::run([target=file,expected=*baseline,data=serialize()] {
                return target.publish(expected,data);
            }));
        }
        status();
    }
public:
    Autosave(const char *filename,QLabel *notice,const Curve &fallback,
             QJsonObject (*serializer)(const Curve &),
             std::optional<Curve> (*parse)(const QJsonObject &)):
        file(filename),encode(serializer),label(notice),baseline(file.read()),
        confirmed(fallback),latest(fallback) {
        if (baseline && !baseline->bytes.isEmpty()) {
            const auto draft=parse(QJsonDocument::fromJson(baseline->bytes).object());
            if (draft) latest=confirmed=*draft;
            else baseline.reset();
        }
        timer.setSingleShot(true);
        timer.setInterval(editDelay);
        connect(&timer,&QTimer::timeout,this,[this]{dispatch();});
        connect(&writer,&QFutureWatcherBase::finished,this,[this]{
            complete();
            if (!timer.isActive()) dispatch();
            else status();
        });
        status();
    }
    ~Autosave() override {
        timer.stop();
        // Drain only our own in-flight replacement. With the event loop gone,
        // publish the last pending snapshot once, still using the same guards.
        if (running) complete();
        if (baseline && changed) file.publish(*baseline,serialize());
    }
    [[nodiscard]] const Curve &initial() const {return confirmed;}
    void edit(const Curve &next) {
        if (!baseline || latest==next) return;
        latest=next;
        changed=next!=confirmed;
        if (running || changed) timer.start();
        else timer.stop();
        status();
    }
};
}
