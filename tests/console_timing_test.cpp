#include "console.hpp"
#include "console_history.hpp"
#include "console_history_limits.h"
#include "console_metrics.hpp"
#include "sampleclock.hpp"
#include "self_monitor.hpp"
#include "sessionlimits.h"
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QJsonDocument>
#include <algorithm>
#include <cassert>
#include <chrono>
#include <limits>

namespace {
using namespace ktc;
// Start far enough from boot to fit the complete history and stale process sample, in ms.
constexpr qint64 originMs=1'000'000;
// Four full pages expose a shortened final timeout while each page is individually timely.
constexpr int rows=4*console::limits::pageRows;
// Handshake delay in ms, below a single method deadline but significant for the entire query.
constexpr int delayedMs=1500;
// Four pages at this duration in ms consume nine seconds of the shared budget.
constexpr int slowPageMs=2250;
// Let the receiver reach both expiration boundaries in the same round trip, in ms.
constexpr int almostExpiredMs=100;
// A valid CPU reading in degrees Celsius, unaffected by thermal alert thresholds.
constexpr int validTemperature=70;
// Collection time in ms. Counting it twice would expire a valid sensor reading.
constexpr int collectionMs=800;
struct Script {
    qint64 now=originMs,asleep=0;
    int lookupMs=0,capsMs=0,snapshotMs=0,pageMs=0,suspendMs=0;
    int lookups=0,capabilities=0,snapshots=0,pages=0,lastTimeout=0;
    bool disconnect=false,stalled=false,restarted=false,clockError=false,watch=false;
    IncidentRing ring;
} peer;

QJsonObject call(const QStringList &args) {
    return console::command(args,std::atomic_bool{false});
}

void acquisition() {
    peer={};
    const auto start=sample_clock::bootMs();
    const auto begin=peer.now*usPerMs;
    peer.now+=collectionMs;
    const QJsonObject q{{"state","valid"},{"mono_us",begin},{"age_ms",collectionMs},{"source","hwmon/CPU"},{"unit","°C"}};
    const QJsonObject row{{"begin_us",begin},{"mono_us",peer.now*usPerMs},{"segment",0},{"seq",1},{"session_id","one"},
        {"boot_id","boot"},{"schema",telemetrySchema},{"cpu_c",validTemperature},{"quality",QJsonObject{{"cpu_c",q}}}};
    IncidentRing ring;
    ring.push(row);
    SelfMonitor monitor;
    const auto completed=completedBootMs(row,start);
    const auto age=[&]{return sessionAgeMs(row,completed*usPerMs);};
    assert(age()==0 && monitor.report(ring,age()).value("quality")["valid"]==1);
    assert(console::compact(row,age())["cpu_c"]==validTemperature);
    assert(monitor.report(ring,age()).value("quality")["expiry_ms"].toArray().size()==1);
    assert(!monitor.report(ring,age(),SelfMonitor::Audience::Local)["quality"].toObject().contains("expiry_ms"));
    peer.now+=curve::maxAgeMs-collectionMs;
    assert(console::compact(row,age())["cpu_c"]==validTemperature);
    ++peer.now;
    assert(console::compact(row,age())["cpu_c"].isNull());
    peer.asleep=maxIntervalMs+1;
    assert(!sessionFresh(age()));
    assert(completedBootMs({},start)<0 && completedBootMs(row,-1)<0);
    assert(completedBootMs(row,std::numeric_limits<qint64>::max())<0);
    auto reversed=row;
    reversed["mono_us"]=begin-1;
    assert(completedBootMs(reversed,start)<0);
}

void deadline() {
    const QStringList history{"history",QString::number(rows-1),"--summary"};
    peer={};
    assert(call(history).value("complete")==true && peer.pages==4);
    peer={};
    peer.pageMs=slowPageMs;
    peer.capsMs=console::limits::historyTimeout.count()-4*slowPageMs-1;
    assert(call(history).value("complete")==true && peer.lastTimeout==slowPageMs+1);
    peer={};
    peer.pageMs=slowPageMs;
    peer.capsMs=console::limits::historyTimeout.count()-4*slowPageMs;
    assert(call(history).value("ok")==false && peer.lastTimeout==slowPageMs);
    peer={};
    peer.capsMs=delayedMs;
    peer.pageMs=slowPageMs;
    // Even a peer that ignores the shorter last timeout cannot make a late page valid.
    const auto late=call(history);
    assert(late["ok"]==false && !late.contains("summary"));
    assert(peer.pages==4 && peer.lastTimeout==console::limits::historyTimeout.count()-delayedMs-3*slowPageMs);
    peer={};
    peer.lookupMs=peer.snapshotMs=delayedMs;
    peer.pageMs=slowPageMs;
    assert(call({"events",history[1]}).value("ok")==false);
    assert(peer.lastTimeout==console::limits::historyTimeout.count()-2*delayedMs-3*slowPageMs);
    peer={};
    peer.lookupMs=session_limits::methodTimeout.count();
    assert(call(history).value("ok")==false && peer.capabilities==0);
    peer={};
    peer.clockError=true;
    assert(call(history).value("ok")==false && peer.lookups==0);
}

void identity() {
    peer={};
    peer.disconnect=true;
    // A second name lookup would target a different, stalled owner.
    assert(call({"health"}).value("ok")==false && peer.lookups==1);
    peer={};
    peer.stalled=true;
    const auto stalled=call({"health"});
    assert(stalled["ok"]==true && stalled["ready"]==false && stalled["system"].isNull());
    assert(peer.snapshots==0 && peer.lookups==1);
    peer={};
    peer.stalled=peer.disconnect=true;
    const auto changed=call({"health"});
    assert(changed["ok"]==true && changed["session_id"]=="A" && changed["system"].isNull());
    assert(peer.snapshots==1 && peer.capabilities==2 && peer.lookups==1);
    peer={};
    peer.stalled=peer.disconnect=peer.restarted=true;
    assert(call({"health"}).value("ok")==false && peer.lookups==1);
}

void transit() {
    for (const auto *op:{"self","health"}) {
        peer={};
        peer.capsMs=almostExpiredMs;
        const auto boundary=call({op});
        assert(boundary["ok"]==true && boundary["self"]["age_ms"]==maxIntervalMs);
        assert(boundary["self"]["process"]["rss_mib"]==85);
        assert(boundary["self"]["process"]["age_ms"].toInteger()==self_limits::maxAge.count());
        assert(boundary["self"]["quality"]["valid"]==1);
        assert(boundary["self"]["quality"]["stale"]==1);
        peer={};
        if (QString(op)=="health") peer.snapshotMs=delayedMs;
        else peer.capsMs=delayedMs;
        const auto after=call({op});
        const auto self=after["self"].toObject();
        assert(after["ok"]==true && self["age_ms"]==maxIntervalMs-almostExpiredMs+delayedMs);
        assert(self["readers"].toObject().isEmpty() && self["quality"]["valid"]==0);
        assert(self["process"]["rss_mib"].isNull() && self["process"]["state"]=="stale");
        assert(!self["quality"].toObject().contains("expiry_ms"));
        if (QString(op)=="self") assert(after["ready"]==false);
        else {
            assert(after["ready"]==true && after["system"]["seq"]==rows);
            assert(after["app"]["trace"]["available"]==false);
        }
        peer={};
        // Brief suspend is shorter than a method timeout, but breaks process continuity.
        peer.suspendMs=sample_clock::millis(sensor_limits::resumeGap.count())+1;
        assert(call({op}).value("ok")==false);
    }
}
void watchIntervals() {
    // Replay the same four samples through the live and history commands.
    // Include a duplicate poll, a pause with no missing sequence numbers,
    // the exact two-second boundary and a sequence gap without a long pause.
    constexpr auto limitMs=sample_clock::millis(console::limits::gap.count());
    const auto observe=[](qint64 pauseMs,bool skip,bool longPause) {
        peer={};
        peer.watch=true;
        const auto append=[](int seq,qint64 offsetMs) {
            peer.ring.push({{"session_id","A"},{"schema",telemetrySchema},{"segment",0},{"boot_id","boot"},
                            {"seq",seq},{"mono_us",(originMs+offsetMs)*usPerMs}});
        };
        append(1,0);
        append(2,defaultIntervalMs);
        append(3+int(skip),defaultIntervalMs+pauseMs);
        append(4+int(skip),4*millisecondsPerSecond);
        const auto live=call({"watch","5"});
        const auto history=call({"history","4","--summary"});
        assert(live["ok"]==true && history["ok"]==true && live["duplicates"].toInteger()>0);
        assert(live["summary"]["samples"]==4 && live["summary"]==history["summary"]);
        assert(live["gaps"]==int(skip) && live["gaps"]==history["gaps"]);
        assert(live["complete"]==(!skip && !longPause) && live["complete"]==history["complete"]);
        assert(live["long_intervals"]==int(longPause) && live["long_intervals"]==history["long_intervals"]);
    };
    observe(3*millisecondsPerSecond,false,true);
    observe(limitMs,false,false);
    observe(limitMs+1,false,true);
    observe(limitMs,true,false);
}
}
extern "C" int __wrap_nanosleep(const timespec *requested,timespec *) {
    using namespace std::chrono;
    const auto elapsed=ceil<milliseconds>(seconds(requested->tv_sec)+nanoseconds(requested->tv_nsec));
    assert(peer.watch && elapsed.count()>0);
    peer.now+=elapsed.count();
    return 0;
}
extern "C" int __real_clock_gettime(clockid_t,timespec *);
extern "C" int __wrap_clock_gettime(clockid_t id,timespec *ts) {
    if (id!=CLOCK_MONOTONIC && id!=CLOCK_BOOTTIME) return __real_clock_gettime(id,ts);
    if (peer.clockError) return -1;
    const auto ms=peer.now+(id==CLOCK_BOOTTIME?peer.asleep:0);
    ts->tv_sec=ms/millisecondsPerSecond;
    ts->tv_nsec=std::chrono::nanoseconds(std::chrono::milliseconds(ms%millisecondsPerSecond)).count();
    return 0;
}

// Wrap the Qt 6 synchronous method only in this test executable.
QDBusMessage wrappedCall(const QDBusConnection *,const QDBusMessage &,QDBus::CallMode,int)
    asm("__wrap__ZNK15QDBusConnection4callERK12QDBusMessageN5QDBus8CallModeEi");
QDBusMessage wrappedCall(
    const QDBusConnection *,const QDBusMessage &msg,QDBus::CallMode mode,int timeout) {
    assert(mode==QDBus::Block && timeout>0 && timeout<=session_limits::methodTimeout.count());
    if (msg.member()=="GetNameOwner") {
        peer.now+=peer.lookupMs;
        return msg.createReply(QVariant(++peer.lookups==1 || peer.watch?":1.55":":1.66"));
    }
    const bool other=msg.service()==":1.66";
    assert(other || msg.service()==":1.55");
    const auto id=other || (peer.restarted && peer.capabilities>0)?"B":"A";
    QJsonObject data;
    if (msg.member()=="GetCapabilities") {
        ++peer.capabilities;
        const bool ready=!other && !(peer.stalled && (!peer.disconnect || peer.snapshots));
        constexpr int rowAge=maxIntervalMs-almostExpiredMs;
        constexpr qint64 processAge=self_limits::maxAge.count()-almostExpiredMs;
        QJsonObject process{{"state","valid"},{"age_ms",processAge},{"mono_us",(peer.now-processAge)*usPerMs},
                            {"max_age_ms",qint64(self_limits::maxAge.count())},{"rss_mib",85}};
        QJsonObject self{{"seq",rows},{"age_ms",rowAge},{"process",process},{"readers",QJsonObject{{"board",true}}},
            {"quality",QJsonObject{{"valid",2},{"stale",0},{"expiry_ms",QJsonArray{maxIntervalMs,maxIntervalMs+1}}}}};
        data={{"api",apiVersion},{"ready",ready},{"sources",QJsonObject{}},{"session_id",id},{"seq",rows},
              {"bound_actions",true},{"host",QJsonObject{{"software",KTC_VERSION}}},{"self",self},{"age_ms",rowAge}};
        data["app"]=QJsonObject{{"trace",QJsonObject{{"available",ready}}}};
        if (peer.watch) data["seq"]=peer.snapshots?peer.ring.history().back()["seq"]:QJsonValue(1);
        peer.now+=peer.capsMs;
        peer.asleep+=peer.suspendMs;
    } else if (msg.member()=="GetSnapshot") {
        ++peer.snapshots;
        if (peer.disconnect) return msg.createErrorReply(QDBusError::Disconnected,"Receiver lost");
        peer.now+=peer.snapshotMs;
        if (peer.watch) {
            const auto &planned=peer.ring.history();
            const auto latest=std::find_if(planned.rbegin(),planned.rend(),[](const QJsonObject &row) {
                return row["mono_us"].toInteger()<=peer.now*usPerMs;
            });
            assert(latest!=planned.rend());
            data=*latest;
        } else for (int seq=1;seq<=rows;++seq) {
            data={{"session_id","A"},{"schema",telemetrySchema},{"segment",0},{"boot_id","boot"},
                  {"seq",seq},{"mono_us",peer.now*usPerMs-(rows-seq)*usPerSecond}};
            peer.ring.push(data);
        }
    } else if (msg.member()=="HistoryFor") {
        ++peer.pages;
        peer.lastTimeout=timeout;
        peer.now+=peer.pageMs;
        const auto args=msg.arguments();
        data=console::historyPage(peer.ring,id,args[3].toInt(),args[4].toLongLong(),args[5].toLongLong());
        data["api"]=apiVersion; data["version"]=KTC_VERSION; data["session_id"]=id;
        data["request_id"]=args[2].toString(); data["seconds"]=args[3].toInt();
        data["end_us"]=args[4].toLongLong(); data["cursor_us"]=args[5].toLongLong();
    } else assert(false);
    return msg.createReply(QVariant(QString::fromUtf8(QJsonDocument(data).toJson(QJsonDocument::Compact))));
}

int main(int argc,char **argv) {
    qputenv("DBUS_SESSION_BUS_ADDRESS","unix:path=/dev/null/ktc-test");
    QCoreApplication app(argc,argv);
    acquisition();
    deadline();
    identity();
    transit();
    watchIntervals();
}
