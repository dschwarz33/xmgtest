#include "gaming_log.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <algorithm>
#include <array>
#include <barrier>
#include <cassert>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace {
using namespace ktc::gaming;
using namespace log_limits;

QString useBase(const QString &base) {
    assert(qputenv("XDG_STATE_HOME",QFile::encodeName(base)));
    const auto path = base + "/KeyTempControl/gaming.jsonl";
    assert(Log::path() == path);
    return path;
}

QByteArray read(const QString &path) {
    QFile f(path);
    assert(f.open(QIODevice::ReadOnly));
    return f.readAll();
}

void verifyPrivate(const QString &path) {
    struct stat s{};
    assert(::lstat(QFile::encodeName(path).constData(),&s) == 0);
    assert(S_ISREG(s.st_mode) && s.st_uid == ::geteuid() && s.st_nlink == 1);
    assert((s.st_mode & 07777) == 0600 && s.st_size <= fileBytes);
}

void fieldsAndSnapshots(const QString &root) {
    const auto path = useBase(root + "/nested/state");
    Log log;
    assert(log.recent().isEmpty() && !QFile::exists(path));
    assert(!log.append({Level::Info,Event::Scan,-1}));
    assert(!log.append({Level::Info,Event::Scan,lastUtcMs+1}));
    assert(!log.append({Level::Info,Event::Scan,0,noDuration-1}));
    assert(!log.append({Level(-1),Event::Scan,0}));
    assert(!log.append({Level::Warning,Event(int(Event::Stale)+1),0}));
    assert(log.recent().isEmpty() && !QFile::exists(path));

    const Entry start{Level::Info,Event::GameStart,0};
    assert(log.append(start));
    const auto snapshot = log.recent();
    assert(log.append({Level::Warning,Event::Spike,1000,0}));
    assert(log.append({Level::Error,Event::Failed,lastUtcMs}));
    verifyPrivate(path);
    const auto lines = read(path).split('\n');
    assert(lines.size() == 4 && lines.back().isEmpty());
    const QJsonObject expected[] = {
        {{"schema",1},{"utc_ms",0},{"level","INFO"},{"event","game_start"}},
        {{"schema",1},{"utc_ms",1000},{"level","WARN"},{"event","spike"},{"value_ms",0}},
        {{"schema",1},{"utc_ms",lastUtcMs},{"level","ERROR"},{"event","failed"}}
    };
    for (qsizetype i=0; i<qsizetype(std::size(expected)); ++i)
        assert(QJsonDocument::fromJson(lines[i]).object() == expected[i]);
    for (qsizetype i=0; i<=entries; ++i) assert(log.append({Level::Info,Event::Scan,i}));
    assert(snapshot == QList<Entry>{start});
    assert(log.recent().size() == entries && log.recent().front().utcMs == 1);
    assert(log.recent().back().utcMs == entries);
    assert(read(path).count('\n') == entries+4);
}

void rotationAndLinks(const QString &root) {
    const auto path = useBase(root + "/rotate");
    const auto before = path + ".1";
    const Entry next{Level::Info,Event::Active,1000};
    Log log;
    assert(log.append(next));
    const auto line = read(path);
    QFile file(path);
    assert(file.resize(fileBytes-line.size()));
    assert(log.append(next));
    assert(file.size() == fileBytes && !QFile::exists(before));

    const auto other = root + "/untouched";
    assert(QFile::copy(path,other));
    assert(QFile::link(other,before));
    assert(!log.append(next));
    assert(QFileInfo(before).isSymLink() && file.size() == fileBytes);
    assert(QFile::remove(before));
    assert(log.append(next));
    assert(QFileInfo(before).size() == fileBytes);
    verifyPrivate(before);
    verifyPrivate(path);
    assert(read(path) == line);
    assert(file.resize(fileBytes));
    assert(log.append(next));
    assert(QFileInfo(before).size() == fileBytes && read(path) == line);

    assert(file.remove());
    assert(QFile::link(other,path));
    assert(!log.append(next) && QFileInfo(path).isSymLink());
    assert(file.remove());
    assert(::link(QFile::encodeName(other).constData(),QFile::encodeName(path).constData()) == 0);
    assert(!log.append(next));
    assert(file.remove());
    assert(QFileInfo(other).size() == fileBytes);
    assert(::mkfifo(QFile::encodeName(path).constData(),0600) == 0);
    assert(!log.append(next));
    assert(file.remove());
    assert(log.append(next));
    assert(file.setPermissions(QFile::ReadOwner|QFile::WriteOwner|QFile::ReadGroup));
    assert(!log.append(next));
    assert(read(path) == line);
}

void rejectUnsafeBase(const QString &root) {
    const auto actual = root + "/actual";
    const auto redirect = root + "/symlink";
    assert(QDir().mkdir(actual) && QFile::link(actual,redirect));
    for (const auto &path : {redirect,redirect+"/nested",root+"/untrusted/../actual"}) {
        assert(qputenv("XDG_STATE_HOME",QFile::encodeName(path)));
        Log log;
        assert(!log.append({Level::Error,Event::Lost,0}));
        assert(log.recent().size() == 1);
        assert(QDir(actual).isEmpty() && !QDir(root+"/untrusted").exists());
    }
}

void busyWriter(const QString &root) {
    const auto path = useBase(root + "/busy");
    Log log;
    assert(log.append({Level::Info,Event::GameStart,1}));
    const auto dir = QFile::encodeName(QFileInfo(path).absolutePath());
    const auto lock = ::open(dir.constData(),O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    assert(lock >= 0 && ::flock(lock,LOCK_EX|LOCK_NB) == 0);
    const Entry lost{Level::Error,Event::Lost,2};
    assert(!log.append(lost));
    assert(log.recent().back() == lost);
    assert(::close(lock) == 0);
    assert(log.append({Level::Info,Event::Restored,3}));
    const auto data = read(path);
    assert(data.count('\n') == 2 && !data.contains("lost") && data.contains("restored"));
}

void shortWrite(const QString &root) {
    // Limit this test process only, before creating any worker threads.
    // Linux permits one byte of the next write, forcing the rollback path.
    const auto path = useBase(root + "/short");
    Log log;
    assert(log.append({Level::Info,Event::GameStart,1}));
    const auto first = read(path);
    struct rlimit saved{};
    assert(::getrlimit(RLIMIT_FSIZE,&saved) == 0);
    auto limit = saved;
    limit.rlim_cur = rlim_t(first.size())+1;
    assert(::setrlimit(RLIMIT_FSIZE,&limit) == 0);
    const bool success = log.append({Level::Warning,Event::GuardUnavailable,2});
    assert(::setrlimit(RLIMIT_FSIZE,&saved) == 0);
    assert(!success && log.recent().size() == 2 && read(path) == first);
    assert(log.append({Level::Info,Event::Disabled,3}));
    const auto lines = read(path).split('\n');
    assert(lines.size() == 3 && QJsonDocument::fromJson(lines[1]).object()["event"] == "disabled");
}

void simultaneousWriters(const QString &root) {
    const auto path = useBase(root + "/concurrent");
    // Independent instances share only the directory and start barrier.
    constexpr int writerCount = 4;
    // Repeated races exercise both successful writes and fast contention refusal.
    constexpr int perWriter = 30;
    std::barrier gate(writerCount);
    std::array<std::thread,writerCount> workers;
    std::array<bool,writerCount*perWriter> confirmed{};
    for (int w=0; w<writerCount; ++w) {
        workers[w] = std::thread([&,w] {
            Log log;
            for (int i=0; i<perWriter; ++i) {
                const int sequence = w*perWriter+i;
                gate.arrive_and_wait();
                confirmed[sequence] = log.append({Level::Warning,Event::Overlap,sequence});
            }
            assert(log.recent().size() == perWriter);
        });
    }
    for (auto &worker:workers) worker.join();
    verifyPrivate(path);
    std::array<bool,writerCount*perWriter> actual{};
    for (const auto &line:read(path).split('\n')) {
        if (line.isEmpty()) continue;
        const auto row = QJsonDocument::fromJson(line).object();
        const int sequence = row["utc_ms"].toInt(-1);
        assert(sequence >= 0 && sequence < int(actual.size()) && !actual[sequence]);
        actual[sequence] = true;
    }
    assert(std::count(confirmed.begin(),confirmed.end(),true) > 0 && confirmed == actual);
}
}

int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    ::umask(0077);
    QTemporaryDir tmp;
    assert(tmp.isValid());
    fieldsAndSnapshots(tmp.path());
    rotationAndLinks(tmp.path());
    rejectUnsafeBase(tmp.path());
    busyWriter(tmp.path());
    shortWrite(tmp.path());
    simultaneousWriters(tmp.path());
}
