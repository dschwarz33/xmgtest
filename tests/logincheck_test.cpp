#include "logincheck.hpp"
#include "telemetry.hpp"
#include "../driver/xne16a25.h"
#include <cassert>

namespace {
using namespace ktc;
constexpr qint64 loginMs=60*millisecondsPerSecond;
constexpr qint64 monoBaseUs=30*usPerSecond;
constexpr auto fan1=KTC_DRIVER " fan1",fan2=KTC_DRIVER " fan2";
constexpr auto qualityFan1="fans." KTC_DRIVER " fan1";
constexpr auto qualityFan2="fans." KTC_DRIVER " fan2";
qint64 at(int ms) { return monoBaseUs+ms*usPerMs; }

QJsonObject sample(int seq,int ms) {
    const auto now=at(ms);
    QJsonObject row{{"schema",telemetrySchema},{"boot_id","boot"},{"session_id","monitor"},
                    {"segment",0},{"seq",seq},{"mono_us",now},{"begin_us",now-usPerMs},
                    {"cpu_c",61.5},{"gpu_c",52},{"fan_mode","mainboard"},{"fan_errno",0},
                    {"fans",QJsonObject{{fan1,3000},{fan2,3200}}}};
    QJsonObject quality;
    const auto add=[&](const QString &key,const QString &source,int cacheMs=0) {
        QJsonObject q{{"state","valid"},{"unit",expectedUnit(key)},{"source",source},
                      {"mono_us",now},{"age_ms",0}};
        if (cacheMs) q["cache_ms"]=cacheMs;
        quality[key]=q;
    };
    add("cpu_c","hwmon/CPU");
    add("gpu_c","NVML");
    add("fan_mode",KTC_DRIVER "/ABI1");
    add("fan_errno",KTC_DRIVER "/ABI1");
    add(qualityFan1,"hwmon/" KTC_DRIVER " fan1",millisecondsPerSecond);
    add(qualityFan2,"hwmon/" KTC_DRIVER " fan2",millisecondsPerSecond);
    row["quality"]=quality;
    return row;
}
void change(QJsonObject &row,const QString &group,const QString &key,const QJsonValue &value) {
    auto nested=row[group].toObject();
    nested[key]=value;
    row[group]=nested;
}
void quality(QJsonObject &row,const QString &key,const QString &field,const QJsonValue &value) {
    auto q=row["quality"].toObject();
    change(q,key,field,value);
    row["quality"]=q;
}
bool feed(LoginCheck &check,int seq,int ms) {
    return check.push(sample(seq,ms),loginMs+ms,at(ms));
}
void assertStopped(LoginCheck &check) {
    assert(!check.pending() && !check.message().isEmpty());
    check.arm(loginMs);
    for (int i=1;i<=12;++i) assert(!feed(check,i,i*defaultIntervalMs));
    assert(!check.pending() && !check.message().isEmpty());
}
void lifecycle() {
    LoginCheck check;
    assert(!check.pending() && check.message().isEmpty());
    for (int i=1;i<=12;++i) assert(!feed(check,i,i*defaultIntervalMs));
    assert(check.message().isEmpty());
    check.arm(loginMs);
    for (int i=1;i<=9;++i) {
        assert(!feed(check,i,i*defaultIntervalMs));
        assert(check.pending());
    }
    check.arm(loginMs+4500); // Repeated arm must not shift the deadline.
    assert(feed(check,10,5000));
    assert(!check.pending() && check.message().isEmpty());
    check.arm(loginMs+5000);
    for (int i=11;i<=23;++i) assert(!feed(check,i,i*defaultIntervalMs));
    assert(!check.pending() && check.message().isEmpty());

    LoginCheck late;
    late.arm(loginMs);
    for (int i=1;i<=3;++i) assert(!feed(late,i,5000+i*defaultIntervalMs));
    assert(feed(late,4,7000));
    LoginCheck cancelled;
    cancelled.arm(loginMs);
    cancelled.cancel();
    assertStopped(cancelled);
    LoginCheck invalid;
    invalid.arm(-1);
    assertStopped(invalid);
    LoginCheck expired;
    expired.arm(loginMs);
    for (int i=1;i<=4;++i) assert(!feed(expired,i,13000+i*defaultIntervalMs));
    assertStopped(expired);
}
void startup() {
    LoginCheck warming;
    warming.arm(loginMs);
    // The initial asynchronous probe can legitimately have no reply.
    auto first=sample(1,500);
    first["fan_mode"]="unavailable";
    first["fan_errno"]=QJsonValue::Null;
    first.remove("fans");
    quality(first,"fan_mode","state","unavailable");
    assert(!warming.push(first,loginMs+500,at(500)) && warming.pending());
    auto stale=sample(2,1000);
    stale["fans"]=QJsonObject{};
    quality(stale,qualityFan1,"state","stale");
    assert(!warming.push(stale,loginMs+1000,at(1000)) && warming.pending());
    for (int i=3;i<=9;++i) {
        auto missing=sample(i,i*defaultIntervalMs);
        missing["gpu_c"]=QJsonValue::Null;
        quality(missing,"gpu_c","state","unavailable");
        assert(!warming.push(missing,loginMs+i*defaultIntervalMs,at(i*defaultIntervalMs)));
        assert(warming.pending());
    }
    for (int i=10;i<=12;++i) assert(!feed(warming,i,i*defaultIntervalMs));
    assert(feed(warming,13,6500));
    assert(!feed(warming,14,7000));
    LoginCheck fault;
    fault.arm(loginMs);
    first["fan_errno"]=-5;
    assert(!fault.push(first,loginMs+500,at(500)));
    assertStopped(fault);
    LoginCheck timed;
    timed.arm(loginMs);
    first["fan_errno"]=QJsonValue::Null;
    assert(!timed.push(first,loginMs+500,at(500)));
    assert(!feed(timed,2,15000));
    assertStopped(timed);
}
void failures() {
    const auto reject=[](const QJsonObject &bad,int bootOffsetMs=1000,int monoOffsetMs=1000) {
        LoginCheck check;
        check.arm(loginMs);
        assert(!feed(check,1,500));
        assert(!check.push(bad,loginMs+bootOffsetMs,at(monoOffsetMs)));
        assertStopped(check);
    };
    const auto good=sample(2,1000);
    for (const auto *key:{"cpu_c","gpu_c","fan_mode","fan_errno","fans","quality","schema","mono_us",
                          "seq","segment","boot_id","session_id","begin_us"}) {
        auto row=good;
        row.remove(key);
        reject(row);
    }
    const QJsonObject invalid{{"boot_id","new"},{"session_id","new"},{"seq",3},{"skipped_gui",1},
                              {"segment",1},{"fan_mode","program"},{"fan_errno",-5},{"cpu_c",0},
                              {"gpu_c",131},{"begin_us",at(1001)},{"mono_us",at(1001)}};
    for (auto it=invalid.constBegin();it!=invalid.constEnd();++it) {
        auto row=good;
        row[it.key()]=it.value();
        reject(row);
    }
    for (const auto *key:{fan1,fan2}) {
        for (const int rpm:{0,curve::minFeedbackRpm-1,KTC_MAX_RPM+1}) {
            auto row=good;
            change(row,"fans",key,rpm);
            reject(row);
        }
    }
    for (const auto *key:{"cpu_c","gpu_c","fan_mode","fan_errno",qualityFan1,qualityFan2}) {
        for (const auto *field:{"source","unit","state","age_ms","mono_us"}) {
            auto row=good;
            quality(row,key,field,"invalid");
            reject(row);
        }
        auto stale=good;
        const auto ageMs=curve::maxAgeMs+1;
        quality(stale,key,"age_ms",ageMs);
        quality(stale,key,"mono_us",at(1000-ageMs));
        reject(stale);
    }
    auto cached=good;
    quality(cached,qualityFan1,"age_ms",501);
    quality(cached,qualityFan1,"mono_us",at(499));
    reject(cached);
    reject(good,1400); // BOOTTIME jumps while MONOTONIC stands still.
    reject(good,500);
    reject(good,1000,499);
    reject(good,2600,2600);
    reject(sample(2,500));
    reject(sample(2,2100),2100,2100);
    LoginCheck skipped;
    skipped.arm(loginMs);
    assert(!feed(skipped,2,500));
    assertStopped(skipped);
}
}
int main() { lifecycle(); startup(); failures(); }
