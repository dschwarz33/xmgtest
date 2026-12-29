#include "monitor.hpp"
#include "monitor_limits.h"
#include <utility>
#include "fans.hpp"
#include "monitor_gate.hpp"
#include "present.hpp"
#include "sensors.hpp"
#include "telemetry.hpp"
#include "../driver/ktc_uapi.h"

#include <QApplication>
#include <QEvent>
#include <QJsonDocument>
#include <QPixmap>
#include <QProcess>
#include <QTemporaryDir>
#include <cassert>
#include <cerrno>
#include <limits>
#include <semaphore>
#include <thread>
#include <vector>

#ifndef KTC_FANCLIENT_SIMULATOR
#error "Only the simulated fan client may run these transition tests."
#endif

namespace {
using namespace ktc;
using namespace ktc::monitor_test;
enum class Pause { None, Preflight, Capabilities, Dispatch, Confirmation, Release, Step };
enum class Recovery { Idle, Foreign, Mainboard };
using Calls=std::vector<unsigned long>;
struct Reply {
    quint64 token;
    bool active,board;
    bool operator==(const Reply &) const = default;
};

// The worker owns the simulated device. The caller touches the trace only
// after joining it. Semaphores deliberately stall one specified transaction.
struct Device {
    Pause pause=Pause::None;
    bool rejectStart=false,failCheck=false,owner=false;
    bool predictive=false;
    std::vector<bool> budgets;
    curve::Duty duty=fan_limits::fullDuty;
    int descriptors=0;
    std::binary_semaphore entered{0},resume{0};
    std::atomic<Recovery> recover=Recovery::Idle;
    Calls calls;
    qint64 clockOffsetUs=0;
    std::size_t dispatches=0;
    std::size_t traces=0;
    void block(Pause point) {
        if (pause!=point) return;
        pause=Pause::None;
        entered.release();
        assert(resume.try_acquire_for(fan_limits::startWindow+fan_limits::startWindow));
    }
};
Device *device=nullptr;
}

// Provide only synthetic samples. No sensor or telemetry backend is linked.
namespace ktc {
qint64 monotonicUs() {return sample_clock::readUs(CLOCK_MONOTONIC)+device->clockOffsetUs;}
QString expectedUnit(const QString &key) {return key.endsWith("_w") ? QStringLiteral("W") : QString{};}
QJsonObject eventAt(const QJsonObject &,const QString &,const QString &,const QString &) {return {};}
QJsonObject makeSample(QJsonObject raw,const QString &,qint64 elapsed) {
    raw["elapsed_ms"]=elapsed;
    return raw;
}
struct Sensors::Impl {};
Sensors::Sensors(std::chrono::milliseconds,Mode) {}
Sensors::~Sensors()=default;
QJsonObject Sensors::read(bool waitForGpu) {
    device->budgets.push_back(waitForGpu);
    const auto now=monotonicUs();
    // The third GPU read has a number but lacks its original timestamp.
    QJsonObject gpu;
    if (device->predictive && device->dispatches!=2) gpu["gpu_w"]=now;
    return {{"cpu_c",75},{"gpu_c",66},{"mono_us",now},{"gpu_w",165},
            {"_states",QJsonObject{{"gpu_w","valid"}}},
            {"_times",QJsonObject{{"gpu_w",gpu.value("gpu_w")},{"fans.ktc_xmg fan1",now},{"fans.ktc_xmg fan2",now},
                                    {fan_limits::rpmBootKey,sample_clock::readUs(CLOCK_BOOTTIME)}}},
            {"fans",QJsonObject{{"ktc_xmg fan1",4000},{"ktc_xmg fan2",3900}}}};
}
void Sensors::refreshHwmon() {}
QJsonObject Sensors::readerHealth() const {return {};}
QJsonObject Telemetry::boardReaderHealth() const {return {};}
struct Present::Impl {};
Present::Present()=default;
Present::~Present()=default;
void Present::append(QJsonObject &) {}
struct Telemetry::State {};
Telemetry::Telemetry(bool) {}
Telemetry::~Telemetry()=default;
void Telemetry::prefetchBoard(qint64,bool,bool) {}
QJsonObject Telemetry::readBoard(QJsonObject &,int) {return {};}
QJsonObject Telemetry::boardStatus() const {
    const auto recovery=device->recover.exchange(Recovery::Idle);
    if (recovery==Recovery::Idle) return {};
    auto status=fanControlStatus(true);
    if (recovery==Recovery::Foreign) {
        status["mode"]="program";
        status["available"]=false;
    }
    return status;
}
void Telemetry::handoff(const QJsonObject &) {}
void Telemetry::loginProbe(bool) {}
void Telemetry::complete(QJsonObject &row,qint64 begin,std::optional<curve::Duty> request,
                         std::optional<curve::Duty>,qint64 issued,qint64) {
    if (device->predictive) {
        // Package watts arrive only on completion. Neither a missing original
        // GPU timestamp nor a current CPU temperature can synthesize a pair.
        const auto t=monotonicUs();
        row["cpu_w"]=60;
        row["mono_us"]=t;
        row["schema"]=telemetrySchema;
        QJsonObject cpu{{"source","powercap"},{"unit","W"},{"mono_us",t},{"state","valid"},
                        {"age_ms",0},{"interval_us",defaultIntervalMs*usPerMs}};
        QJsonObject gpu{{"source","NVML"},{"unit","W"},{"mono_us",t},{"state","valid"},{"age_ms",0}};
        row["quality"]=QJsonObject{{"cpu_w",cpu},{"gpu_w",gpu}};
    }
    if (request) {
        ++device->traces;
        assert(issued>=begin && issued<=monotonicUs());
    } else assert(!issued);
    // Rejected preflight and withdrawn requests never reached the driver.
    assert(device->traces==device->dispatches);
}
QString Telemetry::pollProfile(bool) {return {};}
QJsonObject fans(const QStringList &args) {
    assert(args==QStringList{"control"});
    return {{"driver",QJsonObject{{"active",true}}},{"ok",true},{"control",fanControlStatus(true)}};
}

namespace fan_io {
int openDevice(int) {return ++device->descriptors;}
void closeDevice(int fd) {
    assert(fd==device->descriptors && !device->owner);
    --device->descriptors;
}
int call(int fd,unsigned long request,void *data) {
    auto &d=*device;
    assert(fd==d.descriptors);
    d.calls.push_back(request);
    switch (request) {
    case KTC_CHECK:
    case KTC_GET:
        if (request==KTC_GET) d.block(d.owner ? Pause::Confirmation : Pause::Preflight);
        if (request==KTC_CHECK && d.failCheck && d.calls.size()>1) {
            d.failCheck=false;
            return -EAGAIN;
        }
        *static_cast<ktc_status *>(data)={KTC_ABI,d.owner?KTC_PROGRAM:KTC_MAINBOARD,unsigned(d.owner),
                                         d.duty.fan1,d.duty.fan2,65,60,0};
        return 0;
    case KTC_QUIET_CAPS:
        d.block(Pause::Capabilities);
        *static_cast<__u32 *>(data)=KTC_QUIET_V1|KTC_QUIET_RECOVERY;
        return 0;
    case KTC_START:
    case KTC_START_QUIET:
        assert(!d.owner);
        ++d.dispatches;
        d.block(Pause::Dispatch);
        if (d.rejectStart) return -EAGAIN;
        d.owner=true;
        return 0;
    case KTC_STEP:
        if (d.predictive) {
            assert(d.owner);
            ++d.dispatches;
            const auto step=*static_cast<ktc_step *>(data);
            d.duty={int(step.fan1),int(step.fan2)};
            return 0;
        }
        assert(d.owner && d.pause==Pause::Step);
        ++d.dispatches;
        d.block(Pause::Step);
        return -EIO;
    case KTC_STOP:
        assert(d.owner);
        d.block(Pause::Release);
        d.owner=false;
        return 0;
    default:
        // No STEP is legal before the confirmation and withdrawal checks.
        assert(false);
        return -EINVAL;
    }
}
}
}

namespace {
void approve(const curve::Curve &settings) {
    QString error;
    assert(curve::save(settings,error));
    assert(autostart(true)["enabled"]==true);
    assert(loginFans(true,curve::toJson(settings))["enabled"]==true);
}
void revokeFromCli() {
    QProcess cli;
    cli.start(QCoreApplication::applicationDirPath()+"/ktc",{"autostart","off","--apply"});
    assert(cli.waitForFinished(curve::maxAgeMs));
    const auto result=QJsonDocument::fromJson(cli.readAllStandardOutput()).object();
    assert(cli.exitStatus()==QProcess::NormalExit && !cli.exitCode());
    assert(result["api"]==apiVersion && result["command"]=="autostart" && result["ok"]==true);
    assert(result["enabled"]==false && loginFans()["configured"]==false);
}
struct Trial {
    Device driver;
    Monitor monitor;
    std::counting_semaphore<> responses{0};
    std::vector<Reply> replies;

    explicit Trial(Pause pause=Pause::None) {
        assert(!device);
        device=&driver;
        driver.pause=pause;
        QObject::connect(&monitor,&Monitor::backend,&monitor,
            [this](bool,bool active,QString,bool board,bool,quint64 id,qint64) {
                replies.push_back({id,active,board});
                responses.release();
            },Qt::DirectConnection);
        QObject::connect(&monitor,&Monitor::sample,&monitor,[this](QJsonObject,qint64 stamp) {
            monitor.acknowledgeSample(stamp);
            monitor.deliveryPending=false;
        },Qt::DirectConnection);
    }
    ~Trial() {assert(!monitor.isRunning());device=nullptr;}
    bool submit(bool start,quint64 token) {
        return monitor.selectControl(start,curve::gaming(),token,sample_clock::bootMs());
    }
    void begin() {
        monitor.acknowledgeSample(sample_clock::bootMs());
        monitor.start();
    }
    void wait() {assert(driver.entered.try_acquire_for(fan_limits::startWindow+fan_limits::startWindow));}
    void reply() {assert(responses.try_acquire_for(fan_limits::startWindow+fan_limits::startWindow));}
    void finish(const Calls &expected,const std::vector<Reply> &answers) {
        monitor.requestInterruption();
        assert(monitor.wait(curve::maxAgeMs));
        // Acquire the monitor's published result before inspecting the
        // final close, which may have run after the last command reply.
        assert(monitor.shutdownError().isEmpty());
        assert(!driver.descriptors && !driver.owner);
        assert(driver.calls==expected && replies==answers);
        assert(!submit(true,std::numeric_limits<quint64>::max()));
    }
};

// Render two identical windows with and without an earlier Tctl spike.
// Expired points must affect neither the curve nor the temperature scale.
void graphWindow() {
    Graph chart(nullptr),reference(nullptr);
    auto push=[](Graph &graph,qint64 ms,double tctl) {
        graph.push({{"elapsed_ms",ms},{"cpu_c",tctl},{"gpu_c",46},{"cpu_mhz",4400}});
    };
    auto sameImage=[&] {return chart.grab().toImage()==reference.grab().toImage();};
    push(chart,0,90);
    for (auto *graph:{&chart,&reference}) {
        push(*graph,1000,55);
        push(*graph,119500,55);
        push(*graph,120000,55);
    }
    assert(!sameImage()); // The exact left endpoint is still visible.
    for (auto *graph:{&chart,&reference}) push(*graph,120501,55);
    assert(sameImage()); // Delayed delivery, far fewer than 241 samples.

    push(chart,121000,105);
    push(reference,121000,55);
    assert(!sameImage());
    for (auto *graph:{&chart,&reference}) push(*graph,250000,55);
    assert(sameImage()); // A long gap also resets the scale.
    push(chart,250500,90);
    push(chart,250500,55);
    push(reference,250500,55);
    assert(sameImage()); // A replacement cannot draw a vertical spike.
    push(chart,-1,90);
    chart.push({{"cpu_c",90}});
    assert(sameImage());
    push(chart,0,55);
    Graph restarted(nullptr);
    push(restarted,0,55);
    assert(chart.grab().toImage()==restarted.grab().toImage());
}

// Submit immediately after a GUI update, before the worker enters its idle
// wait. Notification without a state predicate would lose this request.
void betweenSamples() {
    Trial t(Pause::Dispatch);
    std::binary_semaphore delivered{0},proceed{0};
    bool first=true;
    QObject::connect(&t.monitor,&Monitor::sample,&t.monitor,[&](QJsonObject,qint64) {
        if (!std::exchange(first,false)) return;
        delivered.release();
        assert(proceed.try_acquire_for(fan_limits::startWindow));
    },Qt::DirectConnection);
    t.begin();
    assert(delivered.try_acquire_for(fan_limits::startWindow));
    assert(t.submit(true,1));
    proceed.release();
    // Reserve the part of the window spent in CHECK and START on the A25.
    constexpr auto available=fan_limits::startWindow-measuredPreflight-measuredStart;
    static_assert(available>std::chrono::milliseconds(Telemetry::leadMs));
    assert(t.driver.entered.try_acquire_for(available));
    t.driver.resume.release();
    t.reply();
    assert(t.submit(false,2));
    t.reply();
    t.finish({KTC_CHECK,KTC_GET,KTC_START,KTC_GET,KTC_STOP,KTC_CHECK,KTC_QUIET_CAPS},
             {{1,true,false},{2,false,true}});
}
void externalCoolingBudget() {
    Trial t;
    std::binary_semaphore received{0};
    t.monitor.externalCooling=true;
    QObject::connect(&t.monitor,&Monitor::sample,&t.monitor,[&](QJsonObject,qint64) {
        if (t.driver.budgets.size()==1) t.monitor.externalCooling=false;
        if (t.driver.budgets.size()==2) received.release();
    },Qt::DirectConnection);
    t.begin();
    assert(received.try_acquire_for(fan_limits::startWindow+fan_limits::startWindow));
    t.finish({},{});
    assert(t.driver.budgets.front() && !t.driver.budgets.back());
}
void applicationProfile() {
    Trial t;
    t.driver.predictive=true;
    assert(t.submit(true,1));
    assert(!t.monitor.overlay(1,1,curve::gaming()));
    int steps=0;
    std::vector<std::pair<quint64,quint64>> applied;
    QObject::connect(&t.monitor,&Monitor::curveConfirmed,&t.monitor,
        [&](quint64 owner,quint64 rule,quint64 restored) {
            assert(owner==1);
            applied.emplace_back(rule,restored);
        },Qt::DirectConnection);
    QObject::connect(&t.monitor,&Monitor::backend,&t.monitor,
        [&](bool,bool active,QString text,bool,bool,quint64,qint64) {
            if (!active) return;
            ++steps;
            if (steps==1) {
                assert(!t.monitor.pinCooling(2));
                assert(t.monitor.pinCooling(1));
                assert(!t.monitor.overlay(2,1,curve::early()));
                assert(!t.monitor.overlay(1,1,curve::quiet()));
                assert(t.monitor.overlay(1,1,curve::early()));
                assert(!t.monitor.overlay(1,2,curve::gaming()));
            } else if (steps==2) {
                assert(text.contains("Anwendungsprofil"));
                assert(!t.monitor.overlay(1,2,std::nullopt));
                assert(t.monitor.overlay(1,1,std::nullopt));
            } else {
                assert(!text.contains("Anwendungsprofil"));
                assert(t.submit(false,2));
                assert(!t.monitor.pinCooling(1));
                assert(!t.monitor.overlay(1,2,curve::early()));
            }
        },Qt::DirectConnection);
    t.begin();
    for (int i=0;i<4;++i) t.reply();
    t.finish({KTC_CHECK,KTC_GET,KTC_START,KTC_GET,KTC_STEP,KTC_GET,KTC_STEP,KTC_GET,
              KTC_STOP,KTC_CHECK,KTC_QUIET_CAPS},
             {{1,true,false},{0,true,false},{0,true,false},{2,false,true}});
    assert(steps==3);
    assert((applied==decltype(applied){{1,0},{0,1}}));
}
void predictiveSession() {
    Trial t;
    t.driver.predictive=true;
    auto settings=curve::gaming();
    settings.predictive=true;
    std::vector<QString> status;
    QObject::connect(&t.monitor,&Monitor::backend,&t.monitor,
        [&](bool,bool active,QString text,bool,bool,quint64,qint64) {
            if (!active) return;
            status.push_back(text);
            // Reserve STOP synchronously on the fourth response. No timing
            // race with the next sample and no real device is involved.
            if (status.size()==4) assert(t.submit(false,2));
        },Qt::DirectConnection);
    assert(t.monitor.selectControl(true,settings,1,sample_clock::bootMs()));
    t.begin();
    for (int i=0;i<5;++i) t.reply();
    t.finish({KTC_CHECK,KTC_GET,KTC_START,KTC_GET,KTC_STEP,KTC_GET,KTC_STEP,KTC_GET,
              KTC_STEP,KTC_GET,KTC_STOP,KTC_CHECK,KTC_QUIET_CAPS},
             {{1,true,false},{0,true,false},{0,true,false},{0,true,false},{2,false,true}});
    assert(status.size()==4);
    assert(status[0].contains("Wattwerte fehlen") && status[1].contains("ohne Zuschlag"));
    assert(status[2].contains("+12 Prozentpunkte") && status[3].contains("Wattwerte fehlen"));
}
void guiDuringDispatch(bool processAck) {
    Trial t(Pause::Dispatch);
    assert(t.submit(true,1));
    t.begin();
    t.wait();
    // Simulate the previous displayed reading expiring while START owns
    // the worker. Only the GUI can deliver the queued, token-bound reply.
    t.monitor.acknowledgeSample(sample_clock::bootMs()-fan_limits::startWindow.count());
    if (processAck) QCoreApplication::sendPostedEvents(&t.monitor,QEvent::MetaCall);
    t.driver.resume.release();
    t.reply();
    if (processAck) {
        assert(t.submit(false,2));
        t.reply();
        t.finish({KTC_CHECK,KTC_GET,KTC_START,KTC_GET,KTC_STOP,KTC_CHECK,KTC_QUIET_CAPS},
                 {{1,true,false},{2,false,true}});
    } else {
        QCoreApplication::sendPostedEvents(&t.monitor,QEvent::MetaCall);
        t.finish({KTC_CHECK,KTC_GET,KTC_START,KTC_STOP,KTC_CHECK,KTC_QUIET_CAPS},{{1,false,true}});
    }
}
void beforeWorker() {
    Trial t;
    assert(!t.submit(true,0) && !t.submit(false,1));
    assert(t.submit(true,1) && !t.submit(true,2));
    t.begin();
    t.reply();
    assert(t.submit(false,2) && !t.submit(false,3));
    t.reply();
    t.finish({KTC_CHECK,KTC_GET,KTC_START,KTC_GET,KTC_STOP,KTC_CHECK,KTC_QUIET_CAPS},
             {{1,true,false},{2,false,true}});
}
void rejectedStart() {
    Trial t(Pause::Dispatch);
    t.driver.rejectStart=true;
    assert(t.submit(true,1));
    t.begin();
    t.wait();
    assert(!t.submit(true,1) && !t.submit(true,2));
    t.driver.resume.release();
    t.reply();
    assert(!t.submit(true,1));
    t.finish({KTC_CHECK,KTC_GET,KTC_START,KTC_CHECK,KTC_QUIET_CAPS},{{1,false,true}});
}
void expiredRpm(Pause pause) {
    Trial t(pause);
    const auto settings=pause==Pause::Capabilities ? curve::quiet() : curve::gaming();
    assert(t.monitor.selectControl(true,settings,1,sample_clock::bootMs()));
    t.begin();
    t.wait();
    // Advance only the sample clock during GET or CAPS. The command and
    // control page still have time left, but the RPM cache budget is spent.
    t.driver.clockOffsetUs=usPerSecond;
    t.driver.resume.release();
    t.reply();
    Calls commands{KTC_CHECK,KTC_GET};
    if (pause==Pause::Capabilities) commands.push_back(KTC_QUIET_CAPS);
    commands.insert(commands.end(),{KTC_CHECK,KTC_QUIET_CAPS});
    t.finish(commands,{{1,false,true}});
}
void duringStop(bool uncertain) {
    Trial t(Pause::Release);
    t.driver.failCheck=uncertain;
    assert(t.submit(true,1));
    t.begin();
    t.reply();
    assert(t.submit(false,2));
    t.wait();
    assert(!t.submit(true,3) && !t.submit(false,4));
    t.driver.resume.release();
    t.reply();
    if (!uncertain) {
        t.finish({KTC_CHECK,KTC_GET,KTC_START,KTC_GET,KTC_STOP,KTC_CHECK,KTC_QUIET_CAPS},
                 {{1,true,false},{2,false,true}});
        return;
    }
    // An unconfirmed release keeps both the local reservation and the
    // interprocess cooling gate until a new CHECK confirms firmware control.
    QLockFile gate(QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation)+"/ktc-cooling.lock");
    assert(!t.submit(true,5) && !t.submit(false,6) && !gate.tryLock(0));
    t.driver.recover=Recovery::Foreign;
    t.reply();
    assert(!t.submit(true,5) && !t.submit(false,6) && !gate.tryLock(0));
    t.driver.recover=Recovery::Mainboard;
    t.reply();
    assert(gate.tryLock(0));
    gate.unlock();
    assert(t.submit(true,7));
    t.reply();
    t.finish({KTC_CHECK,KTC_GET,KTC_START,KTC_GET,KTC_STOP,KTC_CHECK,KTC_CHECK,KTC_CHECK,
              KTC_CHECK,KTC_GET,KTC_START,KTC_GET,KTC_STOP,KTC_CHECK,KTC_QUIET_CAPS},
             {{1,true,false},{2,false,false},{0,false,false},{0,false,true},{7,true,false}});
}
void stopDuringFailure() {
    // A STEP error causes an automatic release. A concurrent user STOP must
    // share its confirmation without issuing another hardware transaction.
    Trial t(Pause::Step);
    assert(t.submit(true,1));
    t.begin();
    t.reply();
    t.wait();
    assert(t.submit(false,2) && !t.submit(false,3));
    t.driver.resume.release();
    t.reply();
    t.finish({KTC_CHECK,KTC_GET,KTC_START,KTC_GET,KTC_STEP,KTC_STOP,KTC_CHECK,KTC_QUIET_CAPS},
             {{1,true,false},{2,false,true}});
}
void withdraw(Pause pause) {
    Trial t(pause);
    bool first=false,second=false;
    {
        std::jthread a([&]{first=t.submit(true,1);});
        std::jthread b([&]{second=t.submit(true,1);});
    }
    assert(first!=second);
    t.begin();
    t.wait();
    {
        std::jthread a([&]{first=t.submit(false,2);});
        std::jthread b([&]{second=t.submit(false,2);});
    }
    assert(first!=second && !t.submit(false,3) && !t.submit(true,4));
    t.driver.resume.release();
    t.reply();
    t.reply();
    Calls commands{KTC_CHECK,KTC_GET};
    if (pause==Pause::Dispatch) commands.insert(commands.end(),{KTC_START,KTC_STOP});
    commands.insert(commands.end(),{KTC_CHECK,KTC_QUIET_CAPS});
    t.finish(commands,{{1,false,true},{2,false,true}});
}

enum class Withdrawal { Cli, Replace, Curve, Local, None };
void login(Pause pause,Withdrawal withdrawal) {
    Trial t(pause);
    const auto settings=pause==Pause::Capabilities ? curve::quiet() : curve::gaming();
    approve(settings);
    LoginPermit permit;
    assert(loginFans(std::nullopt,{},&permit)["enabled"]==true && permit);
    assert(t.monitor.selectControl(true,settings,1,sample_clock::bootMs(),Monitor::Origin::Login,std::move(permit)));
    t.begin();
    t.wait();
    switch (withdrawal) {
    case Withdrawal::Cli: revokeFromCli(); break;
    case Withdrawal::Replace: revokeFromCli(); approve(settings); break;
    case Withdrawal::Curve: {
        QString error;
        assert(curve::save(curve::early(),error));
        break;
    }
    case Withdrawal::Local: t.monitor.withdrawLogin(); break;
    case Withdrawal::None: break;
    }
    t.driver.resume.release();
    t.reply();
    const Calls released{KTC_CHECK,KTC_GET,KTC_START,KTC_GET,KTC_STOP,KTC_CHECK,KTC_QUIET_CAPS};
    if (withdrawal==Withdrawal::None) {
        t.monitor.withdrawLogin();
        revokeFromCli();
        assert(t.submit(false,2));
        t.reply();
        t.finish(released,{{1,true,false},{2,false,true}});
    } else if (pause==Pause::Capabilities) {
        t.finish({KTC_CHECK,KTC_GET,KTC_QUIET_CAPS,KTC_CHECK,KTC_QUIET_CAPS},{{1,false,true}});
    } else if (pause==Pause::Preflight) {
        t.finish({KTC_CHECK,KTC_GET,KTC_CHECK,KTC_QUIET_CAPS},{{1,false,true}});
    } else {
        t.finish(released,{{1,false,true}});
    }
}
}

int main(int argc,char **argv) {
    QTemporaryDir root;
    assert(root.isValid());
    for (const auto name:{"HOME","XDG_RUNTIME_DIR","XDG_CONFIG_HOME"})
        assert(qputenv(name,root.path().toUtf8()));
    assert(qputenv("QT_QPA_PLATFORM","offscreen"));
    QApplication app(argc,argv);
    graphWindow();
    assert(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)==root.path());
    externalCoolingBudget();
    betweenSamples();
    applicationProfile();
    predictiveSession();
    guiDuringDispatch(true);
    guiDuringDispatch(false);
    expiredRpm(Pause::Preflight);
    expiredRpm(Pause::Capabilities);
    beforeWorker();
    rejectedStart();
    duringStop(false);
    duringStop(true);
    stopDuringFailure();
    withdraw(Pause::Preflight);
    withdraw(Pause::Dispatch);
    login(Pause::Preflight,Withdrawal::Cli);
    login(Pause::Preflight,Withdrawal::Replace);
    login(Pause::Preflight,Withdrawal::Curve);
    login(Pause::Preflight,Withdrawal::Local);
    login(Pause::Capabilities,Withdrawal::Cli);
    login(Pause::Dispatch,Withdrawal::Cli);
    login(Pause::Confirmation,Withdrawal::Cli);
    login(Pause::Confirmation,Withdrawal::None);
}
