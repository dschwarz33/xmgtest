#include "telemetry.hpp"
#include "curve.hpp"
#include "fanlimits.h"
#include "../driver/ktc_policy.h"
#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <atomic>
#include <cassert>
#include <cmath>
#include <fcntl.h>
#include <limits>
#include <sys/file.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace {
using namespace ktc::curve;

QJsonObject sample(qint64 when,double cpu=65,double gpu=50) {
    return {{"elapsed_ms",when},{"cpu_c",cpu},{"gpu_c",gpu},
            {"fans",QJsonObject{{KTC_DRIVER " fan1",4200},{KTC_DRIVER " fan2",4100}}}};
}

void curves() {
    const Curve independent{gaming().fan1,early().fan2};
    assert(valid(gaming()) && valid(early()) && valid(independent));
    for (size_t i=0;i<temperatures.size();++i) {
        const auto duty=preview(independent,temperatures[i],25);
        assert(duty && duty->fan1==independent.fan1[i] && duty->fan2==independent.fan2[i]);
    }
    auto previous=Duty{minDuty,minDuty};
    for (int tenths=1;tenths<=1100;++tenths) {
        const double c=tenths/10.;
        const auto duty=preview(independent,c,0.1);
        assert(duty && duty==preview(independent,0.1,c));
        assert(duty->fan1>=previous.fan1 && duty->fan2>=previous.fan2);
        assert(duty->fan2>=duty->fan1 && duty->fan2<=maxDuty);
        if (c>=temperatures.back()) assert(duty->fan1==maxDuty && duty->fan2==maxDuty);
        previous=*duty;
    }
    // No standard curve, including the least aggressive valid one, may weaken
    // the existing minimum duty or bypass the hot-temperature override.
    const Points minimum{minDuty,minDuty,minDuty,minDuty,maxDuty};
    for (int pct=0;pct<minDuty;++pct) {
        for (size_t i=0;i<temperatures.size();++i) {
            auto points=minimum;
            points[i]=pct;
            assert(!valid({points,minimum}) && !valid({minimum,points}));
        }
    }
    const Duty full{maxDuty,maxDuty};
    assert(preview({minimum,minimum},temperatures.back(),50)==full);
    assert(preview({minimum,minimum},50,temperatures.back())==full);
    assert(preview(gaming(),30,65)->fan1==76);
    assert(preview(gaming(),65.1,30)->fan1==77);
    for (const auto bad:{-1.,0.,255.,std::numeric_limits<double>::quiet_NaN(),
                         std::numeric_limits<double>::infinity()}) {
        assert(!preview(independent,bad,70) && !preview(independent,70,bad));
    }
    for (const auto points:{Points{59,60,70,80,100},Points{60,70,69,99,100},
                            Points{60,70,80,90,99},Points{100,100,100,100,101}}) {
        const Curve invalid{points,gaming().fan2};
        assert(!valid(invalid) && !valid({gaming().fan1,points}));
        assert(!preview(invalid,80,70) && !fromJson(toJson(invalid)));
    }
}

void quietCurve() {
    const auto config=quiet();
    constexpr Points expected{30,30,35,40,50,65,80,95,100};
    constexpr Points floors{30,30,35,40,50,60,80,95,100};
    constexpr std::array knots{40,50,55,60,65,70,75,80,85};
    static_assert(knots==quietTemperatures);
    static_assert(quietMinDuty==KTC_QUIET_MIN && minDuty==KTC_PERCENT_MIN);
    static_assert(quietTemperatures.back()==KTC_EC_FULL_C);
    assert(valid(config) && config.layout==Layout::Quiet);
    assert(config.fan1==expected && config.fan2==expected);
    assert(anchors(config).size()==knots.size() && anchors(gaming()).size()==temperatures.size());
    assert((valid({floors,floors,Layout::Quiet})));
    for (size_t i=0;i<knots.size();++i) {
        const Duty duty{expected[i],expected[i]};
        assert(minimumAt(config,i)==floors[i]);
        assert(preview(config,knots[i],25)==duty && preview(config,25,knots[i])==duty);
        auto less=floors;
        --less[i];
        assert(!valid({less,floors,Layout::Quiet}) && !valid({floors,less,Layout::Quiet}));
    }
    assert((preview(config,25,25)==Duty{30,30}));
    assert((preview(config,52.25,50)==Duty{33,33}));
    assert((preview(config,50,72.5)==Duty{73,73}));
    assert((preview(config,90,25)==Duty{100,100}));
    auto altered=config;
    altered.fan2[5]=60;
    assert((preview(altered,70,25)==Duty{65,60}));
    assert(fromJson(toJson(altered))==altered);
    auto noncanonical=gaming();
    noncanonical.fan1.back()=1;
    assert(!valid(noncanonical) && toJson(noncanonical).isEmpty());
    noncanonical.layout=static_cast<Layout>(42);
    assert(anchors(noncanonical).empty() && !valid(noncanonical));
    const auto encoded=toJson(config);
    assert(encoded["version"]==2 && fromJson(encoded)==config);
    auto wrong=encoded;
    wrong["version"]=1;
    assert(!fromJson(wrong));
    wrong=encoded;
    wrong["temperatures"]=toJson(gaming())["temperatures"];
    assert(!fromJson(wrong));
    wrong=encoded;
    wrong["fan2"]=toJson(gaming())["fan2"];
    assert(!fromJson(wrong));
    wrong=encoded;
    wrong["fan1"]=QJsonArray{30,30,35,39,50,65,80,95,100};
    assert(!fromJson(wrong));
    wrong=toJson(early());
    wrong["version"]=2;
    assert(!fromJson(wrong));
    // Existing login fingerprints are over the exact compact JSON.
    assert(QJsonDocument(toJson(gaming())).toJson(QJsonDocument::Compact)==
        R"({"fan1":[60,70,82,94,100],"fan2":[60,70,82,94,100],"temperatures":[45,60,70,78,85],"version":1})");
}

void quietControl() {
    const auto config=quiet();
    // Even a jump from idle must satisfy the independent driver limits.
    for (int celsius=KTC_EC_MIN_C;celsius<=KTC_EC_MAX_C;++celsius) {
        Controller jump;
        assert(jump.update(config,sample(0,30,30),0));
        const auto duty=jump.update(config,sample(500,celsius,30),500);
        const int minimum=static_cast<int>(ktc_quiet_floor(celsius));
        assert(duty && duty->fan1>=minimum && duty->fan2>=minimum);
    }
    const Duty idle{30,30}, full{100,100};
    Controller c;
    auto update=[&](qint64 ms,double cpu,double gpu=30.0) {
        return c.update(config,sample(ms,cpu,gpu),ms);
    };
    assert(update(0,50)==idle);
    // A single short spike is attenuated. The same elapsed time gives the
    // same result at two different polling rates.
    const auto spike=update(500,54);
    assert(spike && spike->fan1>30 && spike->fan1<34);
    const auto afterSecond=update(1000,54);
    assert(afterSecond && afterSecond->fan1>spike->fan1 && afterSecond->fan1<34);
    c.reset();
    assert(update(0,50)==idle && update(1000,54)==afterSecond);
    c.reset();
    assert(update(0,40)==idle);
    assert((update(500,40,59)==Duty{35,35})); // unsmoothed floor
    assert(update(1000,60)==preview(config,60,30));
    assert(update(1500,30,70)==preview(config,70,30));
    assert(update(2000,75)==preview(config,75,30));
    assert(update(2500,30,85)==full);
    assert((update(3000,40)==Duty{99,99})); // bounded decay
    c.reset();
    assert(update(0,40)==idle);
    auto thermal=sample(500,40,40);
    thermal["gpu_thermal"]=true;
    assert(c.update(config,thermal,500)==full);
    c.reset();
    assert(update(0,40)==idle && c.acknowledge(full,0));
    for (int t=500;t<=40000;t+=500) {
        const auto duty=update(t,40);
        assert(duty && c.acknowledge(duty,t));
        if (t<=startupHoldMs) assert(*duty==full);
        if (t==40000) assert(*duty==idle);
    }
    // An EC reading one degree above a boundary must not seed a full ramp.
    assert(update(40500,40)==idle && c.acknowledge(Duty{35,35},40500,55));
    assert((update(41000,40)==Duty{34,34}));
    assert(c.acknowledge(Duty{35,35},41000,55));
    assert((update(41500,40)==Duty{34,34}) && c.acknowledge(full,41500,85));
    assert((update(42000,40)==Duty{99,99}));
    auto missing=sample(42500,40,40);
    missing.remove("fans");
    assert(!c.update(config,missing,42500));
    assert(!update(43000,40));
}

void control() {
    auto live=sample(0);
    auto now=ktc::monotonicUs();
    auto stamps=QJsonObject{{"fans." KTC_DRIVER " fan1",now},{"fans." KTC_DRIVER " fan2",now}};
    stamps[ktc::fan_limits::rpmBootKey]=ktc::sample_clock::readUs(CLOCK_BOOTTIME);
    live["_times"]=stamps;
    assert(Controller().update(gaming(),live,0));
    stamps["fans." KTC_DRIVER " fan1"]=now-(maxAgeMs-KTC_CACHE_MS+1)*ktc::usPerMs;
    live["_times"]=stamps;
    assert(!Controller().update(gaming(),live,0));
    const Curve curve{gaming().fan1,early().fan2};
    Controller controller;
    auto update=[&](qint64 t,double c) {return controller.update(curve,sample(t,c),t);};
    const Duty full{maxDuty,maxDuty};
    assert(update(0,60)==preview(curve,60,50));
    assert(update(500,85)==full);
    assert(update(1000,82)==full);
    assert(update(1250,60)==full); // retain fractional step across short updates
    assert((update(1500,60)==Duty{99,99}));
    assert((update(2500,60)==Duty{97,97}));
    for (int t=3000;t<=20000;t+=500) assert(update(t,60));
    assert(update(20500,60)==preview(curve,63,50));
    assert(update(21000,73)==preview(curve,73,50));
    auto hot=sample(21500,52,48);
    hot["gpu_thermal"]=true;
    assert(controller.update(curve,hot,21500)==full);

    auto fault=[&](QJsonObject bad,qint64 now) {
        controller.reset();
        assert(controller.update(curve,sample(10),10));
        assert(!controller.update(curve,bad,now));
        assert(!controller.update(curve,sample(1000),1000)); // no automatic re-arm
    };
    for (const auto key:{"cpu_c","gpu_c","fans","elapsed_ms"}) {
        auto data=sample(510);
        data.remove(key);
        fault(data,510);
        data[key]=QJsonValue::Null;
        fault(data,510);
        data[key]="510";
        fault(data,510);
    }
    for (const auto key:{KTC_DRIVER " fan1",KTC_DRIVER " fan2"}) {
        for (const auto &val:{QJsonValue(0),QJsonValue(minFeedbackRpm-1),QJsonValue(KTC_MAX_RPM+1),
                             QJsonValue(4500.1),QJsonValue("4300"),QJsonValue(QJsonValue::Null)}) {
            auto data=sample(510);
            auto rpm=data["fans"].toObject();
            rpm[key]=val;
            data["fans"]=rpm;
            fault(data,510);
        }
    }
    fault(sample(510,0),510);
    fault(sample(510,100,255),510);
    fault(sample(10),510);
    fault(sample(9),510);
    fault(sample(510),509);
    fault(sample(10+maxAgeMs+1),10+maxAgeMs+1);
    fault(sample(510),10+maxAgeMs+1);
    controller.reset();
    assert(!controller.update(curve,sample(0),maxAgeMs+1));
    controller.reset();
    assert(controller.update(curve,sample(0),maxAgeMs));
    controller.reset();
    assert(!controller.update({},sample(0),0));
    controller.reset();
    assert(controller.update(curve,sample(0,40,86),0)==full);
}

void handoff() {
    const Curve independent{gaming().fan1,early().fan2};
    Controller controller;
    const Duty full{maxDuty,maxDuty};
    // The owner sees the full-speed acknowledgement 300 ms after its sample.
    assert(controller.update(independent,sample(0),0)==preview(independent,65,50));
    constexpr qint64 firstAck=300;
    assert(controller.acknowledge(full,firstAck));
    // A slow ioctl can finish just as a distinct new sample is collected.
    assert(controller.update(independent,sample(firstAck),firstAck)==full);
    assert(controller.acknowledge(full,firstAck));
    auto step=[&](qint64 t,Duty expected) {
        assert(controller.update(independent,sample(t),t)==expected);
        assert(controller.acknowledge(expected,t));
    };
    for (qint64 t=500;t<=1500;t+=500) step(t,full);
    const auto holdEnd=firstAck+startupHoldMs;
    step(holdEnd,full);
    step(holdEnd+250,full);
    step(holdEnd+500,{99,99});
    step(holdEnd+1000,{98,98});
    // The driver can raise both channels independently of the user curve.
    assert((controller.update(independent,sample(3300),3300)==Duty{97,97}));
    assert(controller.acknowledge(full,3400));
    step(3800,full);
    step(3900,{99,99});
    step(4400,{98,98});
    assert(controller.update(independent,sample(4900,85),4900)==full);
    assert(controller.acknowledge(full,4900));
    step(5400,{99,99});
    for (qint64 t=5900;t<=20000;t+=500) {
        auto next=controller.update(independent,sample(t),t);
        assert(next && controller.acknowledge(next,t));
    }
    const auto target=preview(independent,65+hysteresisC,50);
    assert(target && target->fan1!=target->fan2);
    assert(controller.update(independent,sample(20500),20500)==target);
    assert(!controller.acknowledge(Duty{80,80},20500));
    assert(!controller.update(independent,sample(21000),21000));
    controller.reset();
    assert(controller.update(independent,sample(0),0));
    assert(!controller.acknowledge(target,0)); // initial ACK must be full
    assert(!controller.error().isEmpty());
    controller.reset();
    assert(controller.update(independent,sample(0),0));
    assert(!controller.acknowledge(full,maxAgeMs+1));
    controller.reset();
    assert(controller.update(independent,sample(0),0));
    assert(!controller.acknowledge({},0));
    controller.reset();
    assert(controller.error().isEmpty());
    auto missing=sample(0);
    missing["fans"]=QJsonObject{{KTC_DRIVER " fan1",3500}};
    assert(!controller.update(independent,missing,0));
    assert(controller.error().contains("Lüfter 2"));
}

void files(const QTemporaryDir &home) {
    QString error="previous error";
    const auto dir=home.filePath("KeyTempControl");
    const auto path=dir+"/curves.json";
    assert(load(error)==gaming() && error.isEmpty() && !QFile::exists(dir));
    assert(!save({},error) && !error.isEmpty() && !QFile::exists(dir));
    assert(save(early(),error) && error.isEmpty() && load(error)==early());
    auto fileInfo=[&] {
        struct stat st{};
        assert(::lstat(QFile::encodeName(path).constData(),&st)==0);
        assert((st.st_mode & 0777)==0600 && S_ISREG(st.st_mode));
        return st;
    };
    const auto first=fileInfo();
    assert(save(early(),error) && first.st_ino==fileInfo().st_ino);
    assert(!save({},error) && load(error)==early());
    const int lock=::open(QFile::encodeName(dir).constData(),O_RDONLY|O_DIRECTORY);
    assert(lock>=0 && !::flock(lock,LOCK_EX));
    assert(!save(gaming(),error) && load(error)==early());
    assert(!::close(lock));
    assert(save(gaming(),error) && load(error)==gaming());
    assert(first.st_ino!=fileInfo().st_ino);
    assert(save(quiet(),error) && loadSaved(error)==quiet());
    const auto quietInode=fileInfo().st_ino;
    assert(save(quiet(),error) && fileInfo().st_ino==quietInode);
    const auto source=toJson(early());
    assert(fromJson(source)==early());
    for (const auto key:{"version","temperatures","fan1","fan2","active"}) {
        auto invalid=source;
        invalid[key]=true;
        assert(!fromJson(invalid));
    }
    for (const auto &value:{QJsonValue("80"),QJsonValue(80.1),QJsonValue(999999.),QJsonValue(false)}) {
        auto invalid=source;
        invalid["fan1"]=QJsonArray{70,value,94,100,100};
        assert(!fromJson(invalid));
    }
    auto invalid=source;
    invalid["temperatures"]=QJsonArray{45,60,70,78,86};
    assert(!fromJson(invalid));
    for (const auto &bytes:{QByteArray("{"),QByteArray(),QByteArray(5000,'a'),
                            QJsonDocument(invalid).toJson()}) {
        QFile f(path);
        assert(f.open(QIODevice::WriteOnly) && f.write(bytes)==bytes.size());
        f.close();
        assert(!load(error) && !error.isEmpty());
        assert(save(early(),error) && error.isEmpty());
    }
    const auto away=home.filePath("outside");
    assert(QFile::rename(path,away));
    assert(QFile::link(away,path));
    assert(!load(error) && !save(gaming(),error));
    assert(QFile::remove(path) && QFile::rename(away,path));
    assert(load(error)==early());

    // A reader observing an atomic rename must always see a complete curve.
    std::atomic<bool> done{false};
    std::thread reader([&] {
        QString why;
        do {
            const auto loaded=load(why);
            assert(why.isEmpty() && (loaded==gaming() || loaded==early()));
        } while (!done.load());
    });
    for (int i=0;i<16;++i) assert(save(i%2?early():gaming(),error));
    done=true;
    reader.join();
}
}

int main(int argc,char **argv) {
    QTemporaryDir sandbox;
    assert(sandbox.isValid());
    qputenv("HOME",QFile::encodeName(sandbox.path()));
    qputenv("XDG_CONFIG_HOME",QFile::encodeName(sandbox.path()));
    QCoreApplication app(argc,argv);
    curves();
    quietCurve();
    quietControl();
    control();
    handoff();
    files(sandbox);
}
