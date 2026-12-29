#include "fanrun.hpp"
#include "fanclient.hpp"
#include "fanlimits.h"
#include "fans.hpp"
#include "sensors.hpp"
#include "readchannel.hpp"
#include "telemetry.hpp"
#include "../driver/ktc_uapi.h"
#include "../driver/xne16a25.h"
#include <QJsonArray>
#include <QTemporaryDir>
#include <QFile>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <thread>
#include <sys/socket.h>
#include <unistd.h>

#ifndef KTC_FANCLIENT_SIMULATOR
#error "Only the mock driver may be used for this test."
#endif

namespace {
using namespace std::chrono_literals;
enum class Scenario { CancelGet, SlowGet, ExpiredRpm, CancelStart, CancelAck, FailedReturn,
                      Complete, LostLease, StopError, Trace, Power, StaleGpu };
// The simulated tachometer reacts immediately, at 50 RPM per percentage point.
constexpr int rpmPerPercent=50;
struct Device {
    Scenario scenario;
    bool open=false, writable=false, owner=false, recovery=false;
    int starts=0, stops=0, checks=0;
    ktc::curve::Duty current{60,63};
    qint64 clockOffsetUs=0;
} device{};
std::atomic_bool interrupted{false};

void preflight() {
    if (device.scenario==Scenario::CancelGet) {
        // Reproduce the original slow GET, with cancellation during the call.
        std::jthread cancel([] {
            std::this_thread::sleep_for(150ms);
            interrupted=true;
        });
        std::this_thread::sleep_for(1700ms);
    } else if (device.scenario==Scenario::SlowGet) {
        std::this_thread::sleep_for(ktc::fan_limits::startWindow);
    } else if (device.scenario==Scenario::ExpiredRpm) {
        // GET finishes within the command timeout but after the tachometers expire.
        device.clockOffsetUs=ktc::usPerSecond;
    }
}
}

namespace ktc::fan_io {
int openDevice(int flags) {
    assert(!device.open);
    device.open=true;
    device.writable=(flags&O_ACCMODE)==O_RDWR;
    return 0;
}
void closeDevice(int fd) {
    assert(fd==0 && device.open && !device.owner);
    device.open=false;
}

int call(int fd,unsigned long request,void *data) {
    assert(fd==0 && device.open);
    assert(device.writable || request==KTC_CHECK);
    switch (request) {
    case KTC_GET:
    case KTC_CHECK: {
        if (request==KTC_CHECK) ++device.checks;
        else if (!device.owner) preflight();
        else if (device.scenario==Scenario::CancelAck) interrupted=true;
        auto &status=*static_cast<ktc_status *>(data);
        status={KTC_ABI,device.owner ? KTC_PROGRAM : KTC_MAINBOARD,
                unsigned(device.owner),device.current.fan1,device.current.fan2,60,50,0};
        if (device.recovery) {
            status.mode=KTC_RECOVERY;
            status.error=-EIO;
        }
        return 0;
    }
    case KTC_START:
        assert(!device.owner);
        ++device.starts;
        device.owner=true;
        device.current=fan_limits::fullDuty;
        if (device.scenario==Scenario::CancelStart || device.scenario==Scenario::FailedReturn)
            interrupted=true;
        return 0;
    case KTC_STEP: {
        assert(device.owner && data);
        const auto &command=*static_cast<const ktc_step *>(data);
        device.current={int(command.fan1),int(command.fan2)};
        return 0;
    }
    case KTC_STOP:
        assert(device.owner);
        ++device.stops;
        device.owner=false;
        if (device.scenario==Scenario::LostLease) return -EPERM;
        if (device.scenario==Scenario::StopError) return -EIO;
        device.recovery=device.scenario==Scenario::FailedReturn;
        return device.recovery ? -EIO : 0;
    case KTC_QUIET_CAPS:
        return -ENOTTY;
    default:
        assert(false);
        return -EINVAL;
    }
}
}

namespace ktc {
// No sysfs, live sensor worker or configuration file is needed.
struct Sensors::Impl {};
Sensors::Sensors()=default;
Sensors::~Sensors()=default;
qint64 monotonicUs() {
    using namespace std::chrono;
    return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count()+device.clockOffsetUs;
}
QJsonObject Sensors::read(bool) {
    const auto now=monotonicUs();
    const bool power=device.scenario==Scenario::Power || device.scenario==Scenario::StaleGpu;
    return {{"cpu_c",power?78:55},{"gpu_c",62},{"gpu_w",165},
            {"_states",QJsonObject{{"gpu_w",device.scenario==Scenario::StaleGpu?"stale":"valid"}}},
            {"_times",QJsonObject{{"gpu_w",now},{"fans.ktc_xmg fan1",now},{"fans.ktc_xmg fan2",now},
                                    {fan_limits::rpmBootKey,sample_clock::readUs(CLOCK_BOOTTIME)}}},
            {"fans",QJsonObject{{"ktc_xmg fan1",rpmPerPercent*device.current.fan1},
                                {"ktc_xmg fan2",rpmPerPercent*device.current.fan2}}}};
}
QJsonObject fans(const QStringList &args) {
    assert(args==QStringList{"control"});
    return {{"control",fanControlStatus(true)}};
}
}

static void verifyTrace() {
    device={Scenario::Trace};
    const auto result=ktc::runFans({"test","--apply"},interrupted);
    assert(result["ok"]==true && device.starts==1 && device.stops==1 && !device.open);
    const auto trace=result["samples"].toArray();
    assert(!trace.isEmpty() && trace.size()==result["cycles"].toInteger());
    auto previous=result["before"].toObject();
    qint64 previousUs=previous["mono_us"].toInteger();
    bool differentiated=false;
    for (auto value:trace) {
        const auto sample=value.toObject();
        assert(sample["mode"]==(previous.contains("mode")?"mainboard":"program"));
        assert(sample["pwm1"]==previous["pwm1"] && sample["pwm2"]==previous["pwm2"]);
        assert(sample["pwm_us"].toInteger()==previousUs);
        assert(sample["fans"]["ktc_xmg fan1"].toInt()==rpmPerPercent*previous["pwm1"].toInt());
        assert(sample["fans"]["ktc_xmg fan2"].toInt()==rpmPerPercent*previous["pwm2"].toInt());
        assert(sample["cache_ms"]==KTC_CACHE_MS);
        for (const auto *name:{"fan1_us","fan2_us"})
            assert(sample[name].toInteger()>=previousUs && sample[name].toInteger()<=sample["request_us"].toInteger());
        assert(sample["requested"]==sample["confirmed"] && sample["confirmed"].isObject());
        previous=sample["confirmed"].toObject();
        previousUs=sample["confirmed_us"].toInteger();
        assert(previousUs>=sample["request_us"].toInteger());
        if (previous["pwm1"]!=previous["pwm2"]) differentiated=true;
    }
    assert(differentiated && previous==result["last_confirmed"].toObject());
}
static int simulatedPackage() {
    qint64 previous=0;
    return ktc::detail::serveReadings([&](ktc::detail::Query query)->QJsonObject {
        assert(query.group==ktc::detail::ReadGroup::Package);
        if (qEnvironmentVariableIsSet("KTC_TEST_STALLED_POWER")) {
            // The controller must continue on temperature alone while this
            // worker is blocked, including across timeout and retirement.
            for (;;) ::pause();
        }
        const auto now=ktc::monotonicUs();
        const auto start=previous;
        previous=now;
        if (!start) return {};
        return {{"cpu_w",75},{"mono_us",now},{"interval_us",now-start}};
    });
}

static int verifyPower() {
    using namespace ktc;
    int sockets[2];
    if (::socketpair(AF_UNIX,SOCK_SEQPACKET,0,sockets)) return 77;
    ucred peer{};
    socklen_t length=sizeof(peer);
    const bool denied=::getsockopt(sockets[0],SOL_SOCKET,SO_PEERCRED,&peer,&length)<0 && errno==EPERM;
    ::close(sockets[0]);
    ::close(sockets[1]);
    if (denied) return 77;
    detail::ReadChannel invalid;
    assert(!invalid.request({detail::ReadGroup::Package,true}));
    assert(!invalid.request({detail::ReadGroup::Frames}));
    auto settings=curve::gaming();
    settings.predictive=true;
    QString error;
    assert(curve::save(settings,error));
    auto run=[](Scenario scenario,bool full) {
        device={scenario};
        // At 78 degrees the ordinary gaming curve calls for 94 percent.
        // Four seconds includes the full-speed hold and multiple decay steps.
        const auto r=runFans({"run","--seconds","4","--apply"},interrupted);
        assert(r["ok"]==true && r["cycles"].toInt()>=5 && r["mainboard_confirmed"]==true);
        assert(device.starts==1 && device.stops==1 && !device.owner && !device.open);
        for (const auto *key:{"pwm1","pwm2"}) {
            const int pwm=r.value("last_confirmed")[key].toInt();
            assert(pwm>=94 && pwm<=curve::maxDuty && (pwm==curve::maxDuty)==full);
        }
    };
    assert(qunsetenv("KTC_TEST_STALLED_POWER"));
    run(Scenario::Power,true);
    run(Scenario::StaleGpu,false);
    assert(qputenv("KTC_TEST_STALLED_POWER","1"));
    run(Scenario::Power,false);
    return 0;
}

int main(int argc,char **argv) {
    if (argc==2 && QByteArrayView(argv[1])==ktc::detail::sensorWorkerArg)
        return simulatedPackage();
    // Use the default gaming curve without consulting any user configuration.
    QTemporaryDir config;
    assert(config.isValid() && qputenv("XDG_CONFIG_HOME",QFile::encodeName(config.path())));
    if (argc==2 && QByteArrayView(argv[1])=="--predictive") return verifyPower();
    device={Scenario::ExpiredRpm};
    const auto expired=ktc::runFans({"run","--seconds","1","--apply"},interrupted);
    assert(!device.starts && !device.stops && !device.open && expired["ok"]==false);
    assert(expired["mainboard_confirmed"]==true && expired["interrupted"]==false);
    verifyTrace();
    for (const auto scenario:{Scenario::Complete,Scenario::LostLease,Scenario::StopError}) {
        device={scenario};
        const auto result=ktc::runFans({"run","--seconds","1","--apply"},interrupted);
        assert(device.starts==1 && device.stops==1 && device.checks==2 && !device.open);
        assert(result["started"]==true && result["cycles"].toInt()>0);
        assert(result["ok"]==(scenario==Scenario::Complete));
        assert(result["mainboard_confirmed"]==true && result["interrupted"]==false);
    }
    for (const auto scenario:{Scenario::CancelGet,Scenario::SlowGet,Scenario::CancelStart,
                             Scenario::CancelAck,Scenario::FailedReturn}) {
        device={scenario};
        interrupted=false;
        const auto result=ktc::runFans({"test","--apply"},interrupted);
        const bool issued=scenario!=Scenario::CancelGet && scenario!=Scenario::SlowGet;
        assert(device.starts==int(issued) && device.stops==int(issued));
        assert(device.checks==2 && !device.owner && !device.open);
        assert(result["started"]==issued && result["ok"]==false && result["cycles"]==0);
        assert(result["interrupted"]==(scenario!=Scenario::SlowGet));
        assert(result["mainboard_confirmed"]==(scenario!=Scenario::FailedReturn));
        if (scenario==Scenario::FailedReturn)
            assert(result["after"].toObject()["mode"]=="recovery");
    }
}
