#include "monitor_gate.hpp"
#include "../driver/ktc_uapi.h"
#include <QCoreApplication>
#include <QTemporaryDir>
#include <cassert>
#include <limits>

int main(int argc,char **argv) {
    QTemporaryDir temp;
    assert(temp.isValid());
    assert(qputenv("XDG_RUNTIME_DIR",temp.path().toUtf8()));
    QCoreApplication app(argc,argv);
    assert(QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation)==temp.path());
    using ktc::detail::MonitorGate;
    QLockFile runner(temp.filePath("ktc-cooling.lock"));
    runner.setStaleLockTime(0);
    auto stamp=[](clockid_t id) -> qint64 {
        using namespace std::chrono;
        timespec now{};
        assert(clock_gettime(id,&now)==0);
        return duration_cast<microseconds>(seconds(now.tv_sec)+nanoseconds(now.tv_nsec)).count();
    };
    auto returned=[&]() -> QJsonObject {
        return {{"mode","mainboard"},{"owner",false},{"error",0},{"abi",KTC_ABI},
                {"probed",true},{"available",true},{"mono_us",stamp(CLOCK_MONOTONIC)},
                {"boot_us",stamp(CLOCK_BOOTTIME)}};
    };
    {
        MonitorGate gui;
        assert(runner.tryLock(0));
        assert(!gui.acquire(MonitorGate::bootMs()).isEmpty());
        assert(!gui.releaseIfReturned(returned()));
        runner.unlock();
        // Old requests, including those previously queued before sleep, expire.
        assert(!gui.acquire(MonitorGate::bootMs()-ktc::curve::maxAgeMs-1).isEmpty());
        assert(!gui.acquire(-1).isEmpty());
        assert(runner.tryLock(0));
        runner.unlock();
        auto previous=returned();
        previous["boot_us"]=previous["boot_us"].toInteger()-1;
        assert(gui.acquire(MonitorGate::bootMs()).isEmpty());
        assert(!runner.tryLock(0));
        assert(!gui.releaseIfReturned(previous));
        for (const auto *stampKey:{"boot_us","mono_us"}) {
            auto expired=returned();
            expired[stampKey]=1;
            assert(!gui.releaseIfReturned(expired));
            expired[stampKey]=std::numeric_limits<qint64>::max();
            assert(!gui.releaseIfReturned(expired));
            expired.remove(stampKey);
            assert(!gui.releaseIfReturned(expired));
        }
        const QJsonObject invalid{{"owner",true},{"error",-EPIPE},{"available",false},
                                  {"probed",false},{"abi",KTC_ABI+1}};
        for (auto it=invalid.cbegin();it!=invalid.cend();++it) {
            auto status=returned();
            status[it.key()]=it.value();
            assert(!gui.releaseIfReturned(status));
            assert(!runner.tryLock(0));
        }
        for (const auto *mode:{"program","recovery","unavailable","external"}) {
            auto status=returned();
            status["mode"]=mode;
            assert(!gui.releaseIfReturned(status));
            assert(!runner.tryLock(0));
        }
        assert(!gui.releaseIfReturned({{"mode","mainboard"}}));
        assert(!gui.releaseIfReturned({{"mode","mainboard"},{"owner",true}}));
        assert(!gui.acquire(MonitorGate::bootMs()).isEmpty());
        assert(!runner.tryLock(0));
        auto beforeFailure=returned();
        for (const auto *key:{"boot_us","mono_us"})
            beforeFailure[key]=beforeFailure[key].toInteger()-1;
        gui.requireFreshCheck();
        for (const auto *key:{"boot_us","mono_us"}) {
            auto delayed=returned();
            delayed[key]=beforeFailure[key];
            assert(ktc::confirmedMainboard(delayed));
            assert(!gui.releaseIfReturned(delayed) && !runner.tryLock(0));
        }
        auto pin=gui.pin();
        assert(pin && pin->isLocked());
        assert(gui.releaseIfReturned(returned()));
        assert(!gui.pin() && !runner.tryLock(0));
        pin.reset();
        assert(runner.tryLock(0));
        runner.unlock();
        assert(gui.acquire(MonitorGate::bootMs()).isEmpty());
        assert(!runner.tryLock(0));
    }
    assert(runner.tryLock(0));
}
