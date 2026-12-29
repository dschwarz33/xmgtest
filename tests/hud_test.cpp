#include "hud.hpp"

#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>
#include <cassert>
#include <sys/wait.h>

int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    using namespace ktc;
    using namespace ktc::hud;
    auto read=[] { return std::string_view(readStatus()); };
    QTemporaryDir tmp;
    assert(tmp.isValid());
    const auto dir=QFile::encodeName(tmp.path());
    assert(qputenv("XDG_RUNTIME_DIR",dir));
    const auto path=dir+"/"+filename;
    assert(chmod(dir.constData(),0700)==0);
    assert(read()==unavailable);
    auto sample=[] {
        return QJsonObject{{"mono_us",static_cast<qint64>(micros(CLOCK_MONOTONIC))},
                           {"diagnoses",QJsonArray{QJsonObject{{"kind","low_clock"}}}}};
    };
    {
        HudPublisher first;
        assert(first.ready());
        first.publish(sample());
        {
            HudPublisher second;
            assert(!second.ready());
        }
        assert(read().starts_with("HINWEIS CPU"));
        auto stale=sample();
        stale["mono_us"]=stale["mono_us"].toInteger()-maxAge-1;
        first.publish(stale);
        assert(read()==unavailable);
        auto valid=sample();
        auto notes=valid["diagnoses"].toArray();
        notes.append(QJsonObject{{"kind","thermal"}});
        valid["diagnoses"]=notes;
        first.publish(valid);
        assert(read().starts_with("WARNUNG Temperatur"));
    }
    assert(read()==unavailable);

    // Simulate process death, skipping destructors. The next publisher acquires
    // the persistent lock inode and resets the abandoned snapshot.
    const pid_t pid=fork();
    assert(pid>=0);
    if (pid==0) {
        HudPublisher child;
        child.publish(sample());
        _exit(child.ready()?0:1);
    }
    int result{};
    assert(waitpid(pid,&result,0)==pid && WIFEXITED(result) && WEXITSTATUS(result)==0);
    assert(read().starts_with("HINWEIS CPU"));
    {
        HudPublisher next;
        assert(next.ready() && read()==unavailable);
        next.publish(sample());
        assert(read().starts_with("HINWEIS CPU"));
        // Replacing the published pathname must not let the previous writer
        // remove a subsequent owner's data.
        const auto old=path+".old";
        assert(rename(path.constData(),old.constData())==0);
        QFile file(path);
        assert(file.open(QIODevice::WriteOnly|QIODevice::NewOnly));
        assert(file.write("other")==5);
        file.close();
        next.publish({});
        assert(!next.ready());
    }
    assert(QFile::exists(path) && read()==unavailable);
    assert(!HudPublisher().ready());
    assert(QFile::remove(path));
    assert(symlink("/dev/null",path.constData())==0);
    assert(!HudPublisher().ready() && read()==unavailable);
    assert(unlink(path.constData())==0);
    assert(chmod(dir.constData(),0755)==0);
    assert(!HudPublisher().ready() && read()==unavailable);
    assert(chmod(dir.constData(),0700)==0);
    assert(qunsetenv("XDG_RUNTIME_DIR"));
    assert(!HudPublisher().ready() && read()==unavailable);

    const std::string_view record="KTC1 42 live\n";
    assert(decode(record,42+maxAge)==std::string_view("DIAGNOSE AKTIV"));
    assert(decode(record,43+maxAge)==std::string_view(unavailable));
    assert(decode(record,41)==std::string_view(unavailable));
    for (const auto *line:{"","KTC2 42 live\n","KTC1 42 live","KTC1 42 invalid\n",
                           "KTC1 42 live\nsecond line\n","KTC1 -1 live\n"})
        assert(decode(line,42)==std::string_view(unavailable));
}
