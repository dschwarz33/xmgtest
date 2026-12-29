#include "home_data.hpp"
#include <QCoreApplication>
#include <QFile>
#include <QProcess>
#include <cassert>
#include <unistd.h>

using namespace ktc::home;

int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    assert(!mayStop({1,1,"init"}) && !mayStop({::getpid(),1,"me"}));
    assert(!mayStop({42,12,"plasmashell"}) && !mayStop({42,0,"unknown"}));
    // Only address children created by this test, never a task found by name.
    QProcess first,second,other;
    const auto start=[](QProcess &child) {
        child.start("/usr/bin/sleep",{"30"});
        assert(child.waitForStarted());
        const int pid=int(child.processId());
        QFile file(QString("/proc/%1/stat").arg(pid));
        assert(file.open(QIODevice::ReadOnly));
        const auto info=parseTask(file.readAll(),{},::sysconf(_SC_PAGESIZE));
        assert(info && info->name=="sleep");
        return Target{pid,info->birth,info->name};
    };
    const auto a=start(first),b=start(second),c=start(other);
    auto stale=a;
    ++stale.birth;
    auto wrong=b;
    wrong.name="renamed";
    auto r=stopTasks({stale,wrong,{::getpid(),c.birth,"sleep"}});
    assert(r.changed==2 && r.failed==1 && !r.exited && !r.pending);
    r=stopTasks({a,b,a});
    assert(r.exited==2 && r.failed==1 && !r.pending && !r.changed);
    assert(first.waitForFinished(2000) && second.waitForFinished(2000));
    assert(stopTasks({a}).changed==1);
    assert(stopTasks({c}).exited==1 && other.waitForFinished(2000));
}
