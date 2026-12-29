#include "gaming_log.hpp"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <array>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace ktc::gaming {
namespace {
using namespace log_limits;
// Fixed names and mode bits shared by every writer. Neither an application
// rule nor a name obtained from NetworkManager can affect these paths.
constexpr char directory[] = "KeyTempControl";
// Current journal path relative to the application state directory.
constexpr char current[] = "gaming.jsonl";
// Only the previous generation is retained alongside the current journal.
constexpr char previous[] = "gaming.jsonl.1";
// Files are readable and writable only by their owner.
constexpr mode_t fileMode = S_IRUSR | S_IWUSR;
// Newly created directories must also grant traversal to their owner.
constexpr mode_t directoryMode = S_IRWXU;
// Check Unix permissions including the special execution and sticky bits.
constexpr mode_t modeMask = S_IRWXU | S_IRWXG | S_IRWXO | S_ISUID | S_ISGID | S_ISVTX;
// Refuse symlinks and regular files at every level of the state path.
constexpr int directoryFlags = O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW;

// Persistent enum spelling for schema 1. Do not serialize enum ordinals.
constexpr std::array levels{"INFO", "WARN", "ERROR"};
// Use a fixed vocabulary to exclude arbitrary data from all persisted records.
constexpr std::array events{
    "enabled", "disabled", "game_start", "game_stop", "already_active", "activate",
    "active", "unavailable", "conflict", "lost", "restore", "restored", "failed",
    "guard_ready", "guard_unavailable", "guard_released", "scan", "spike", "overlap",
    "probe_unavailable", "stale"
};
static_assert(levels.size() == size_t(Level::Error) + 1);
static_assert(events.size() == size_t(Event::Stale) + 1);

QByteArray encode(const Entry &e) {
    const auto level = size_t(e.level), event = size_t(e.event);
    if (level >= levels.size() || event >= events.size() ||
        e.utcMs < 0 || e.utcMs > lastUtcMs || e.valueMs < noDuration) return {};
    QJsonObject row{{"schema",schema}, {"utc_ms",e.utcMs},
                    {"level",levels[level]}, {"event",events[event]}};
    if (e.valueMs != noDuration) row.insert("value_ms",e.valueMs);
    return QJsonDocument(row).toJson(QJsonDocument::Compact) + '\n';
}

QString stateBase() {
    const auto state = qEnvironmentVariable("XDG_STATE_HOME");
    const auto path = state.startsWith('/') ? state : QDir::homePath() + "/.local/state";
    if (!path.startsWith('/') || path.contains(QChar::Null) || path.split('/').contains(".."))
        return {};
    return QDir::cleanPath(path);
}

bool privateFile(const struct stat &s) {
    return S_ISREG(s.st_mode) && s.st_uid == ::geteuid() && s.st_nlink == 1 &&
           (s.st_mode & modeMask) == fileMode && s.st_size >= 0 && s.st_size <= fileBytes;
}

bool safeOrAbsent(int dir, const char *name) {
    struct stat s{};
    return ::fstatat(dir,name,&s,AT_SYMLINK_NOFOLLOW) == 0 ? privateFile(s) : errno == ENOENT;
}

// Resolve and create one directory at a time relative to pinned descriptors.
// O_NOFOLLOW on the last component alone would still allow redirected parents.
bool descend(int &dir, const char *name, bool requireOwner, uid_t rootOwner) {
    int next = ::openat(dir,name,directoryFlags);
    if (next < 0 && errno == ENOENT) {
        if (::mkdirat(dir,name,directoryMode) != 0 && errno != EEXIST) return false;
        next = ::openat(dir,name,directoryFlags);
    }
    if (next < 0) return false;
    ::close(dir);
    dir = next;
    struct stat s{};
    if (::fstat(dir,&s) != 0 || !S_ISDIR(s.st_mode)) return false;
    // Allow root's sticky temporary directory above a private state base.
    if (!requireOwner && s.st_uid == rootOwner && (s.st_mode & S_ISVTX)) return true;
    return (s.st_uid == ::geteuid() || (!requireOwner && s.st_uid == rootOwner)) &&
           !(s.st_mode & (S_IWGRP | S_IWOTH));
}

bool appendLine(int dir, const QByteArray &line) {
    // Match the existing per-directory writer lock, never queue behind it.
    if (::flock(dir,LOCK_EX | LOCK_NB) != 0 || !safeOrAbsent(dir,current)) return false;
    const int flags = O_WRONLY | O_APPEND | O_CREAT | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK;
    int fd = ::openat(dir,current,flags,fileMode);
    if (fd < 0) return false;
    const auto closeFile = qScopeGuard([&] { if (fd >= 0) ::close(fd); });
    struct stat s{};
    if (::fstat(fd,&s) != 0 || !privateFile(s)) return false;
    if (s.st_size > fileBytes - line.size()) {
        if (!safeOrAbsent(dir,previous) || ::renameat(dir,current,dir,previous) != 0)
            return false;
        ::close(fd);
        fd = ::openat(dir,current,flags | O_EXCL,fileMode);
        if (fd < 0 || ::fstat(fd,&s) != 0 || !privateFile(s)) return false;
    }

    // One short write per transition. A partial write must not become the
    // prefix of the next JSON record. Never retry an ambiguous append.
    const auto n = ::write(fd,line.constData(),size_t(line.size()));
    if (n != line.size()) {
        if (n > 0) {
            const int rollback = ::ftruncate(fd,s.st_size);
            if (rollback != 0) return false;
        }
        return false;
    }
    const int status = ::close(fd);
    fd = -1;
    return status == 0;
}

bool persist(const QString &base, const QByteArray &line) {
    if (base.isEmpty() || line.size() > fileBytes) return false;
    const auto bytes = QFile::encodeName(base);
    if (bytes.size() >= PATH_MAX) return false;
    const auto parts = bytes.split('/');
    int dir = ::open("/",directoryFlags);
    if (dir < 0) return false;
    const auto closeDir = qScopeGuard([&] { ::close(dir); });
    // A user namespace may map the root filesystem owner to an overflow UID.
    // The state base and journal directory must always belong to us.
    struct stat root{};
    if (::fstat(dir,&root) != 0) return false;
    for (qsizetype i = 1; i < parts.size(); ++i) {
        if (!descend(dir,parts[i].constData(),i == parts.size()-1,root.st_uid)) return false;
    }
    return descend(dir,directory,true,root.st_uid) && appendLine(dir,line);
}
}

Log::Log():base_(stateBase()) {}

QString Log::path() {
    const auto base = stateBase();
    return base.isEmpty() ? QString{} : base + '/' + directory + '/' + current;
}

bool Log::append(const Entry &entry) {
    const auto line = encode(entry);
    if (line.isEmpty()) return false;
    if (entries_.size() == entries) entries_.removeFirst();
    entries_.push_back(entry);
    return persist(base_,line);
}
}
