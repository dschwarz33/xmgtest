#include "fanclient.hpp"
#include "fanlimits.h"
#include "fanread.h"
#include "sampleclock.hpp"
#include <limits>
#include "../driver/ktc_uapi.h"
#include <cassert>
#include <cerrno>
#include <fcntl.h>
#include <type_traits>
#include <thread>
#include <vector>

#ifndef KTC_FANCLIENT_SIMULATOR
#error "This test must be linked only to the isolated simulator."
#endif

namespace {
using Requests=std::vector<unsigned long>;
constexpr ktc_status ready{KTC_ABI,KTC_MAINBOARD,0,-1,-1,-1,-1,0};
constexpr int directFlags=O_RDONLY|O_CLOEXEC|O_NOFOLLOW;
constexpr int backgroundFlags=directFlags|O_NONBLOCK;
constexpr int sessionFlags=O_RDWR|O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW;
struct OpenFile {
    int flags;
    bool closed=false;
};
struct Driver {
    int openError=0;
    int descriptors=0;
    int owner=-1;
    std::vector<OpenFile> files; // fd 0 is also valid
    int startError=0;
    int stepError=0;
    int getError=0;
    unsigned lockConflicts=0;
    int stopError=0;
    int capsError=-ENOTTY;
    __u32 caps=0;
    int cpuC=45;
    int gpuC=40;
    bool ignoreFloor=false;
    bool quiet=false;
    bool forceFull=false;
    bool badDuty=false;
    bool loseOwner=false;
    ktc_status state=ready;
    std::optional<ktc_status> checkOverride;
    Requests calls;
} driver;

void reset() {
    assert(driver.descriptors==0);
    driver=Driver{};
}

void expect(const Requests &calls) {
    assert(driver.calls==calls);
    driver.calls.clear();
}
}

namespace ktc::fan_io {
// This target is compiled without open(2), close(2) or ioctl(2) in fanclient.
int openDevice(int flags) {
    assert(flags==directFlags || flags==backgroundFlags || flags==sessionFlags);
    if (driver.openError) return driver.openError;
    ++driver.descriptors;
    driver.files.push_back({flags});
    return int(driver.files.size()-1);
}
void closeDevice(int fd) {
    auto &file=driver.files.at(fd);
    assert(driver.descriptors>0 && !file.closed);
    file.closed=true;
    --driver.descriptors;
    if (driver.owner==fd) {
        driver.owner=-1;
        if (driver.state.mode==KTC_PROGRAM) driver.state=ready;
    }
}
int call(int fd,unsigned long request,void *data) {
    const auto &file=driver.files.at(fd);
    assert(!file.closed);
    if ((file.flags&O_ACCMODE)==O_RDONLY)
        assert(request==KTC_GET || request==KTC_CHECK || request==KTC_QUIET_CAPS);
    driver.calls.push_back(request);
    switch (request) {
    case KTC_GET:
    case KTC_CHECK: {
        if (driver.lockConflicts) {
            assert(file.flags==backgroundFlags);
            --driver.lockConflicts;
            return -EAGAIN;
        }
        if (driver.getError) return driver.getError;
        auto &reply=*static_cast<ktc_status *>(data);
        reply=driver.state;
        reply.owner=driver.owner==fd && !driver.loseOwner;
        if (driver.badDuty && reply.owner) --reply.pwm2;
        if (request==KTC_CHECK) {
            if (driver.checkOverride) {
                reply=*driver.checkOverride;
                return 0;
            }
            reply.cpu_c=70;
            reply.gpu_c=55;
            if (reply.mode==KTC_MAINBOARD) {
                reply.pwm1=55;
                reply.pwm2=53;
            }
        }
        return 0;
    }
    case KTC_QUIET_CAPS:
        if (driver.capsError) return driver.capsError;
        *static_cast<__u32 *>(data)=driver.caps;
        return 0;
    case KTC_START_QUIET:
        assert(driver.caps&KTC_QUIET_V1);
        [[fallthrough]];
    case KTC_START:
        driver.quiet=request==KTC_START_QUIET;
        assert(!data && driver.owner<0 && driver.state.mode==KTC_MAINBOARD);
        if (driver.startError) return driver.startError;
        driver.owner=fd;
        driver.state={KTC_ABI,KTC_PROGRAM,0,100,100,-1,-1,0};
        return 0;
    case KTC_STEP: {
        assert(fd==driver.owner);
        const auto &values=*static_cast<ktc_step *>(data);
        const unsigned minimum=driver.quiet ? KTC_QUIET_MIN : KTC_PERCENT_MIN;
        assert(values.abi==KTC_ABI && values.fan1>=minimum && values.fan1<=KTC_PERCENT_MAX);
        assert(values.fan2>=minimum && values.fan2<=KTC_PERCENT_MAX);
        if (driver.stepError) {
            driver.owner=-1;
            driver.state=ready;
            return driver.stepError;
        }
        unsigned floor=0;
        if (driver.quiet) {
            driver.state.cpu_c=driver.cpuC;
            driver.state.gpu_c=driver.gpuC;
            if (!driver.ignoreFloor) floor=ktc_quiet_floor(std::max(driver.cpuC,driver.gpuC));
        }
        driver.state.pwm1=driver.forceFull ? KTC_PERCENT_MAX : std::max(values.fan1,floor);
        driver.state.pwm2=driver.forceFull ? KTC_PERCENT_MAX : std::max(values.fan2,floor);
        return 0;
    }
    case KTC_STOP:
        assert(!data);
        if (fd!=driver.owner) return -EPERM;
        driver.owner=-1;
        driver.state=ready;
        if (driver.stopError) driver.state.mode=KTC_RECOVERY;
        return driver.stopError;
    default:
        assert(false);
        return -ENOTTY;
    }
}
}

namespace {
using namespace ktc;
void basic() {
    static_assert(!std::is_copy_constructible_v<FanSession>);
    static_assert(!std::is_copy_assignable_v<FanSession>);
    const auto first=fanControlStatus();
    assert(first["available"]==true && first["mode"]=="mainboard" && first["probed"]==false);
    assert(!confirmedMainboard(first) && first["message"].toString().contains("ungeprüft"));
    assert(first["cpu_c"].isNull() && first["gpu_c"].isNull() && first["pwm1"].isNull());
    const auto probe=fanControlStatus(true);
    assert(probe["probed"]==true && probe["cpu_c"]==70 && probe["gpu_c"]==55);
    assert(confirmedMainboard(probe));
    assert(probe["pwm1"]==55 && probe["pwm2"]==53);
    expect({KTC_GET,KTC_CHECK});
    assert(driver.files.size()==2);
    for (const auto &file:driver.files) assert(file.flags==directFlags && file.closed);
    const auto background=fanControlStatus(true,Capabilities::Read,StatusAccess::Background);
    assert(confirmedMainboard(background));
    expect({KTC_CHECK,KTC_QUIET_CAPS});
    assert(driver.files.size()==3 && driver.files.back().flags==backgroundFlags && driver.files.back().closed);
    reset();

    FanSession owner,other;
    assert(!owner.confirmed());
    assert(!owner.active() && !owner.update({60,60}));
    assert(owner.stop() && driver.descriptors==0);
    expect({});
    assert(owner.start() && owner.active());
    assert((owner.confirmed()==curve::Duty{100,100}));
    assert(!owner.start() && owner.active());
    assert(!other.start() && !other.active());
    assert(!other.update({60,60}) && other.stop());
    expect({KTC_GET,KTC_START,KTC_GET,KTC_GET});
    const auto external=fanControlStatus();
    assert(external["mode"]=="program" && external["owner"]==false && external["available"]==false);
    assert(owner.update({72,89}));
    assert((owner.confirmed()==curve::Duty{72,89}));
    assert(driver.state.pwm1==72 && driver.state.pwm2==89);
    driver.forceFull=true;
    assert(owner.update({60,60}));
    assert((owner.confirmed()==curve::Duty{100,100}));
    assert(driver.state.pwm1==100 && driver.state.pwm2==100);
    expect({KTC_GET,KTC_STEP,KTC_GET,KTC_STEP,KTC_GET});
    assert(owner.stop() && !owner.active() && owner.stop() && owner.stoppedByOwner());
    assert(!owner.confirmed());
    expect({KTC_STOP,KTC_CHECK,KTC_QUIET_CAPS});
    reset();
    {
        FanSession temporary;
        assert(temporary.start());
    }
    assert(driver.state.mode==KTC_MAINBOARD && driver.descriptors==0);
    reset();
}

void retryBounds() {
    using namespace ktc::detail::fan_read;
    struct Time {
        qint64 us=1;
        qint64 advance=pause.count();
        int waits=0;
        std::atomic_bool stop=false;
    };
    struct Clock {
        Time &t;
        bool cancel=false;
        qint64 now() const {return t.us;}
        void wait() const {
            t.us+=t.advance;
            ++t.waits;
            if (cancel) t.stop=true;
        }
    };
    // The first of two concurrent observers on the NEO completed after
    // 239 ms. Only a rejected CHECK can wait across this interval.
    Time blocked;
    ReadWindow observer(Source::Check,blocked.us);
    const auto contested=[&] {
        return blocked.us-1<std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::milliseconds{239}).count() ? -EAGAIN : 0;
    };
    assert(observer.run(contested,Clock{blocked})==0);

    Time frozen;
    frozen.advance=0;
    ReadWindow pair(Source::Tachometers,frozen.us);
    int reads=0;
    const auto busy=[&] {++reads;return -EAGAIN;};
    assert(pair.run(busy,Clock{frozen})==-EAGAIN);
    assert(reads==rpmBudget/pause+1 && frozen.waits==rpmBudget/pause);
    // The other tachometer gets one initial read, not a new retry budget.
    assert(pair.run(busy,Clock{frozen})==-EAGAIN && reads==rpmBudget/pause+2);
    assert(pair.run([]{return 0;},Clock{frozen})==0);

    Time t;
    ReadWindow window(Source::Tachometers,t.us,&t.stop);
    reads=0;
    assert(window.run([]{return -EIO;},Clock{t})==-EIO && t.waits==0);
    t.us=0;
    assert(window.run(busy,Clock{t})==-EAGAIN && reads==1 && !t.waits);
    t.us=1+(rpmBudget-pause).count();
    assert(window.run(busy,Clock{t})==-EAGAIN && reads==2 && !t.waits);
    t.us=1;
    t.advance=rpmBudget.count();
    assert(window.run(busy,Clock{t})==-EAGAIN && reads==3 && t.waits==1);
    t.us=1;
    t.advance=pause.count();
    assert(window.run(busy,Clock{t,true})==-EAGAIN && reads==4 && t.waits==2);
    assert(window.run(busy,Clock{t})==-EAGAIN && reads==5 && t.waits==2);
}

void transientBusy() {
    driver.lockConflicts=1;
    const auto sample=fanControlStatus(true,Capabilities::Skip,StatusAccess::SensorWorker);
    assert(confirmedMainboard(sample));
    expect({KTC_CHECK,KTC_CHECK});
    assert(driver.files.size()==1 && driver.files.front().closed);
    reset();

    const auto worker=[] {
        return fanControlStatus(true,Capabilities::Read,StatusAccess::SensorWorker);
    };
    // The driver completed CHECK but observed inconsistent mode bytes.
    // Retrying this error could hide a real loss of control.
    driver.checkOverride=ktc_status{KTC_ABI,KTC_UNAVAILABLE,0,-1,-1,-1,-1,-EAGAIN};
    const auto conflict=worker();
    assert(!confirmedMainboard(conflict) && conflict["error"]==-EAGAIN);
    expect({KTC_CHECK,KTC_QUIET_CAPS});
    reset();

    for (int code:{-EBUSY,-EIO,-ENODEV,-EINTR}) {
        driver.getError=code;
        const auto failed=worker();
        assert(failed["error"]==code && !confirmedMainboard(failed));
        expect({KTC_CHECK});
        reset();
    }
    driver.lockConflicts=1;
    driver.getError=-EIO;
    assert(worker()["error"]==-EIO);
    expect({KTC_CHECK,KTC_CHECK});
    reset();

    driver.getError=-EAGAIN;
    const auto persistent=worker();
    assert(persistent["error"]==-EAGAIN && !confirmedMainboard(persistent));
    assert(driver.calls.size()<=size_t(detail::fan_read::checkBudget/detail::fan_read::pause+1));
    assert(driver.files.size()==1 && driver.files.front().closed);
    reset();

    driver.getError=-EAGAIN;
    assert(!confirmedMainboard(fanControlStatus(true)));
    expect({KTC_CHECK});
    assert(fanControlStatus(false,Capabilities::Skip,StatusAccess::SensorWorker)["error"]==-EAGAIN);
    expect({KTC_GET});
    reset();
}

void busyObserver() {
    FanSession session;
    assert(session.start());
    expect({KTC_GET,KTC_START,KTC_GET});
    assert(driver.files.size()==1 && driver.files.front().flags==sessionFlags);
    for (bool probe:{false,true}) {
        driver.getError=-EAGAIN;
        const auto count=driver.files.size();
        const auto status=fanControlStatus(probe,Capabilities::Read,StatusAccess::Background);
        expect({probe ? KTC_CHECK : KTC_GET});
        assert(driver.files.size()==count+1);
        assert(driver.files.back().flags==backgroundFlags && driver.files.back().closed);
        assert(driver.descriptors==1 && driver.owner==0 && !driver.files.front().closed);
        assert(status["mode"]=="unavailable" && status["error"]==-EAGAIN &&
               status["available"]==false && status["probed"]==false &&
               status["owner"]==false && !confirmedMainboard(status));
        for (auto key:{"pwm1","pwm2","cpu_c","gpu_c"}) assert(status[key].isNull());
        const auto message=status["message"].toString();
        assert(message.contains("belegt") && message.contains("unbestätigt"));
    }
    driver.getError=0;
    assert(session.update({71,81}) && session.stop());
    expect({KTC_STEP,KTC_GET,KTC_STOP,KTC_CHECK,KTC_QUIET_CAPS});
    assert(driver.files.size()==3 && driver.files.front().closed);
    reset();
    driver.startError=-EAGAIN;
    assert(!session.start() && session.message().contains("vor der Übernahme geändert"));
    expect({KTC_GET,KTC_START,KTC_CHECK,KTC_QUIET_CAPS});
    assert(driver.files.size()==1 && driver.files.front().flags==sessionFlags &&
           driver.files.front().closed);
    reset();
}

void quietSessions() {
    using curve::Layout;
    FanSession session;
    for (int failure:{-ENOTTY,-EIO,0}) {
        driver.capsError=failure;
        assert(fanControlStatus(false,Capabilities::Read)["quiet_supported"]==false);
        assert(!session.start(Layout::Quiet));
        assert(!session.active() && driver.descriptors==0 && driver.state.mode==KTC_MAINBOARD);
        expect({KTC_GET,KTC_QUIET_CAPS,KTC_GET,KTC_QUIET_CAPS});
        reset();
    }
    driver.capsError=0;
    for (const auto missing:{KTC_QUIET_V1,KTC_QUIET_RECOVERY}) {
        driver.caps=missing;
        assert(!session.start(Layout::Quiet));
        assert(!session.active() && driver.descriptors==0);
        expect({KTC_GET,KTC_QUIET_CAPS});
    }
    driver.caps=KTC_QUIET_V1|KTC_QUIET_RECOVERY;
    assert(fanControlStatus(true,Capabilities::Read)["quiet_supported"]==true);
    expect({KTC_CHECK,KTC_QUIET_CAPS});
    driver.startError=-EBUSY;
    assert(!session.start(Layout::Quiet));
    expect({KTC_GET,KTC_QUIET_CAPS,KTC_START_QUIET,KTC_CHECK,KTC_QUIET_CAPS});
    driver.startError=0;
    assert(session.start(Layout::Quiet));
    expect({KTC_GET,KTC_QUIET_CAPS,KTC_START_QUIET,KTC_GET});
    assert(session.update({30,35}));
    assert((session.confirmed()==curve::Duty{30,35}) && session.quietEcC()==45);
    driver.gpuC=55;
    assert(session.update({34,57}));
    assert((session.confirmed()==curve::Duty{35,57}) && session.quietEcC()==55);
    driver.cpuC=70;
    assert(session.update({34,57}));
    assert((session.confirmed()==curve::Duty{60,60}) && session.quietEcC()==70);
    expect({KTC_STEP,KTC_GET,KTC_STEP,KTC_GET,KTC_STEP,KTC_GET});
    driver.cpuC=45;
    driver.gpuC=40;
    assert(session.update({30,35}));
    driver.forceFull=true;
    assert(session.update({40,45}));
    assert((session.confirmed()==curve::Duty{100,100}));
    assert(!session.update({29,60}) && !session.active());
    expect({KTC_STEP,KTC_GET,KTC_STEP,KTC_GET,KTC_STOP,KTC_CHECK,KTC_QUIET_CAPS});
    assert(!session.quietEcC());
    driver.forceFull=false;
    for (int temp:{-1,0,126,85,55}) {
        driver.gpuC=temp;
        driver.ignoreFloor=true;
        assert(session.start(Layout::Quiet) && !session.quietEcC());
        assert(!session.update({30,40}) && !session.active() && !session.confirmed());
        expect({KTC_GET,KTC_QUIET_CAPS,KTC_START_QUIET,KTC_GET,KTC_STEP,KTC_GET,KTC_STOP,KTC_CHECK,KTC_QUIET_CAPS});
    }
    assert(session.start() && !session.update({59,60}) && !session.active());
    expect({KTC_GET,KTC_START,KTC_GET,KTC_STOP,KTC_CHECK,KTC_QUIET_CAPS});
    reset();
}
void passiveConflict() {
    driver.state={KTC_ABI,KTC_PROGRAM,0,-1,-1,-1,-1,-ESTALE};
    const auto status=fanControlStatus();
    assert(status["mode"]=="program" && status["error"]==-ESTALE);
    assert(status["message"].toString().contains("außerhalb der Sitzung"));
    assert(status["pwm1"].isNull() && status["pwm2"].isNull());
    expect({KTC_GET});
    reset();
}
void guardedStart() {
    using curve::Layout;
    using fan_limits::timely;
    using fan_limits::rpmCurrent;
    // First and last microseconds of the feedback window, including cache.
    constexpr auto windowUs=fan_limits::rpmWindow.count();
    static_assert(rpmCurrent(1,1) && rpmCurrent(1,1+windowUs));
    static_assert(!rpmCurrent(1,2+windowUs) && !rpmCurrent(0,1) && !rpmCurrent(2,1));
    static_assert(!rpmCurrent(1,std::numeric_limits<qint64>::max()));
    // The two field clocks advance only one microsecond during simulated suspend.
    constexpr fan_limits::RpmTimes rpm{1,2,1};
    static_assert(rpm.current(2,1+windowUs));
    static_assert(!rpm.current(2,2+windowUs));
    static_assert(!fan_limits::RpmTimes{1,2,0}.current(2,2));
    static_assert(!timely(-1,0) && !timely(0,-1) && !timely(1,0));
    static_assert(timely(0,0) && timely(2000,3499) && !timely(2000,3500));
    static_assert(!timely(2000,3700) && !timely(0,std::numeric_limits<qint64>::max()));
    FanSession session;
    const auto boot=sample_clock::bootMs();
    assert(!session.start(Layout::Standard,boot,[]{return true;}));
    assert(!session.start(Layout::Standard,boot-curve::maxAgeMs,{}));
    // An expired GUI heartbeat can coincide with the actual command timeout.
    assert(!session.start(Layout::Standard,boot-curve::maxAgeMs,[]{return true;}));
    assert(session.message().contains("Frist"));
    // Simulate a preempted cancellation check that crosses the last fraction
    // of the request window. No preflight ioctl may follow it.
    const auto stamp=sample_clock::bootMs()-KTC_CACHE_MS;
    assert(!session.start(Layout::Standard,stamp,[] {
        std::this_thread::sleep_for(fan_limits::rpmWindow);
        return false;
    }));
    assert(driver.calls.empty() && session.message().contains("Frist"));
    assert(!session.start(Layout::Standard,std::numeric_limits<qint64>::max(),{}));
    assert(!session.hadControl() && driver.files.empty());
    reset();

    for (const auto layout:{Layout::Standard,Layout::Quiet}) {
        driver.capsError=0;
        driver.caps=KTC_QUIET_V1|KTC_QUIET_RECOVERY;
        const auto last=layout==Layout::Quiet ? KTC_QUIET_CAPS : KTC_GET;
        assert(!session.start(layout,sample_clock::bootMs(),[last] {
            return !driver.calls.empty() && driver.calls.back()==last;
        }));
        assert(!session.hadControl() && !session.active() && session.lastProbe().isEmpty());
        if (layout==Layout::Quiet) expect({KTC_GET,KTC_QUIET_CAPS});
        else expect({KTC_GET});
        reset();
    }
}
void transitions() {
    FanSession owner;
    assert(owner.start());
    // The previous lease was dropped. A third party raised the bit
    // again before STOP. GET alone still describes an unclaimed device.
    driver.owner=-1;
    driver.state=ready;
    driver.state.error=-EPIPE;
    driver.checkOverride=ktc_status{KTC_ABI,KTC_EXTERNAL,0,-1,-1,-1,-1,-EBUSY};
    assert(!owner.stop() && !owner.active() && !owner.confirmed());
    const auto lost=owner.lastProbe();
    assert(lost["mode"]=="external" && lost["error"]==-EBUSY && !confirmedMainboard(lost));
    assert(owner.message().contains("externe Steuerung"));
    assert(!owner.stop()); // no new result, no replay
    expect({KTC_GET,KTC_START,KTC_GET,KTC_STOP,KTC_CHECK,KTC_QUIET_CAPS});
    reset();
    // The old file may equally have lost its lease to the firmware itself.
    assert(owner.start() && owner.lastProbe().isEmpty());
    driver.owner=-1;
    driver.state=ready;
    assert(owner.stop() && confirmedMainboard(owner.lastProbe()) && !owner.stoppedByOwner());
    reset();
    driver.startError=-EIO;
    driver.checkOverride=ktc_status{KTC_ABI,KTC_RECOVERY,0,-1,-1,-1,-1,-EIO};
    assert(!owner.start() && !owner.active());
    assert(owner.lastProbe()["mode"]=="recovery" && !confirmedMainboard(owner.lastProbe()));
    expect({KTC_GET,KTC_START,KTC_CHECK,KTC_QUIET_CAPS});
    reset();
}
void invalidChecks() {
    auto valid=ktc_status{KTC_ABI,KTC_MAINBOARD,0,48,61,49,50,0};
    const auto reject=[](const ktc_status &state,int err) {
        driver.checkOverride=state;
        const auto result=fanControlStatus(true);
        assert(!confirmedMainboard(result) && result["mode"]=="unavailable" &&
               result["error"]==err && result["available"]==false);
        for (auto field:{"cpu_c","gpu_c","pwm1","pwm2"}) assert(result[field].isNull());
        expect({KTC_CHECK});
    };
    // A legacy driver can attach a sentinel and old PWM to a failed CHECK.
    reject({KTC_ABI,KTC_UNAVAILABLE,0,100,100,255,50,-ENODATA},-ENODATA);
    for (auto badTemp:{-1,0,KTC_EC_MAX_C+1,255}) {
        auto bad=valid;
        bad.cpu_c=badTemp;
        reject(bad,-EPROTO);
        bad=valid;
        bad.gpu_c=badTemp;
        reject(bad,-EPROTO);
    }
    for (auto badDuty:{-1,KTC_PERCENT_MAX+1}) {
        auto bad=valid;
        bad.pwm1=badDuty;
        reject(bad,-EPROTO);
        bad=valid;
        bad.pwm2=badDuty;
        reject(bad,-EPROTO);
    }
    reset();
}
void failures() {
    FanSession owner;
    driver.openError=-EACCES;
    assert(!fanControlStatus()["available"].toBool(true) && !owner.start());
    expect({});
    reset();
    for (auto mode:{KTC_UNAVAILABLE,KTC_EXTERNAL,KTC_RECOVERY,KTC_PROGRAM}) {
        driver.state.mode=mode;
        assert(!owner.start() && !owner.active());
        expect({KTC_GET});
        reset();
    }
    driver.state.abi=KTC_ABI+1;
    assert(!owner.start() && fanControlStatus()["error"]==-EPROTO);
    expect({KTC_GET,KTC_GET});
    reset();
    driver.startError=-EBUSY;
    assert(!owner.start() && !owner.active() && !owner.message().isEmpty());
    expect({KTC_GET,KTC_START,KTC_CHECK,KTC_QUIET_CAPS});
    reset();
    driver.badDuty=true;
    assert(!owner.start() && !owner.active());
    expect({KTC_GET,KTC_START,KTC_GET,KTC_STOP,KTC_CHECK,KTC_QUIET_CAPS});
    reset();

    assert(owner.start());
    assert(!owner.update({59,100}) && !owner.active());
    assert(!owner.update({100,100}));
    expect({KTC_GET,KTC_START,KTC_GET,KTC_STOP,KTC_CHECK,KTC_QUIET_CAPS});
    reset();
    assert(owner.start());
    driver.badDuty=true;
    assert(!owner.update({87,91}) && !owner.active());
    assert(!owner.confirmed() && owner.message().contains("87 % und 91 %"));
    expect({KTC_GET,KTC_START,KTC_GET,KTC_STEP,KTC_GET,KTC_STOP,KTC_CHECK,KTC_QUIET_CAPS});
    reset();
    assert(owner.start());
    driver.stepError=-EINTR;
    assert(!owner.update({78,90}) && !owner.active());
    expect({KTC_GET,KTC_START,KTC_GET,KTC_STEP,KTC_STOP,KTC_CHECK,KTC_QUIET_CAPS});
    reset();
    for (const auto &[code,hint]:std::vector<std::pair<int,QString>>{
            {-ESTALE,"außerhalb"}, {-EREMOTEIO,"schreiben"}, {-EBADMSG,"Rücklesen"},
            {-ENODATA,"Temperatur"}, {-EIO,"Lüftermodus"}, {-EPIPE,"unterbrochen"}}) {
        assert(owner.start());
        driver.stepError=code;
        assert(!owner.update({73,88}) && !owner.active() && !owner.confirmed());
        assert(owner.message().contains(hint) && owner.message().contains("73 % und 88 %"));
        expect({KTC_GET,KTC_START,KTC_GET,KTC_STEP,KTC_STOP,KTC_CHECK,KTC_QUIET_CAPS});
        reset();
    }
    assert(owner.start());
    driver.loseOwner=true;
    assert(!owner.update({68,70}) && !owner.active());
    reset();
    assert(owner.start());
    driver.getError=-EIO;
    assert(!owner.update({80,91}) && !owner.active());
    assert(owner.message().count("Lüftermodus")==1 && owner.message().count("Rückgabe")==1);
    reset();
    assert(owner.start());
    driver.stopError=-EIO;
    assert(!owner.stop() && !owner.active());
    const auto recovery=fanControlStatus();
    assert(recovery["mode"]=="recovery" && recovery["available"]==false);
    assert(!owner.start());
    reset();
}
}
int main() {
    basic();
    retryBounds();
    transientBusy();
    busyObserver();
    quietSessions();
    passiveConflict();
    guardedStart();
    transitions();
    invalidChecks();
    failures();
}
