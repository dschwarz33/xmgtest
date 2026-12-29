#include "../driver/xne16a25.h"
#include "driver.hpp"
#include "fans.hpp"
#include "records.hpp"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <array>
#include <cassert>
#include <initializer_list>
#include <limits>
#include <span>

namespace {
struct Trace {
    int channel;
    std::span<const int> reply;
    size_t offset=0;
};
int readByte(void *context,ktc_sensor address) {
    auto &trace=*static_cast<Trace *>(context);
    assert(trace.offset<trace.reply.size());
    const auto high=trace.channel==0 ? KTC_MAIN_HIGH : KTC_SECOND_HIGH;
    const auto low=trace.channel==0 ? KTC_MAIN_LOW : KTC_SECOND_LOW;
    const std::array order{high,low,high};
    assert(address==order[trace.offset%order.size()]);
    return trace.reply[trace.offset++];
}
int sample(int channel,int high,int low,int last) {
    const std::array bytes{high,low,last};
    Trace trace{channel,bytes};
    const int rpm=ktc_fan_sample(channel,readByte,&trace);
    if (channel<0 || channel>=KTC_FAN_COUNT) {
        assert(trace.offset==0);
    } else {
        assert(trace.offset>=1);
        if (rpm>=0) assert(trace.offset==bytes.size());
    }
    return rpm;
}
void coherentReads() {
    static_assert(KTC_RPM_MAX_ATTEMPTS==3);
    auto check=[](int channel,std::initializer_list<int> bytes,int expected) {
        Trace trace{channel,bytes};
        assert(ktc_fan_read(channel,readByte,&trace)==expected);
        assert(trace.offset==bytes.size());
    };
    check(-1,{},-EINVAL);
    check(KTC_FAN_COUNT,{},-EINVAL);
    for (int channel=0;channel<KTC_FAN_COUNT;++channel) {
        check(channel,{0x15,0xe0,0x15},5600);
        check(channel,{0x0f,0xff,0x10, 0x10,0x02,0x10},4098);
        check(channel,{0x10,0x01,0x0f, 0x0f,0xff,0x10, 0x10,0x00,0x10},4096);
        check(channel,{0x0f,0xff,0x10, 0x10,0x00,0x0f, 0x0f,0xff,0x10},-EAGAIN);
        check(channel,{0x01,0x00,0x00, 0,0,0},0);
        check(channel,{0xff,0xff,0xff},-ERANGE);
        check(channel,{0x0f,0xff,0x10, 0xff,0xff,0xff},-ERANGE);
        // A callback error, even -EAGAIN, is not a torn tachometer sample.
        for (int error : {-EIO,-EAGAIN,256}) {
            check(channel,{error},-EIO);
            check(channel,{0x0f,0xff,0x10, 0x10,error},-EIO);
            check(channel,{0x0f,0xff,0x10, 0x10,0x00,error},-EIO);
        }
    }
}
void decoder() {
    assert(sample(-1,0,0,0)==-EINVAL);
    assert(sample(2,0,0,0)==-EINVAL);
    assert(sample(0,0x15,0xe0,0x15)==5600);
    assert(sample(1,0,0,0)==0);
    assert(sample(1,0x15,0xff,0x16)==-EAGAIN);
    for (const int failure: {-EIO,256,65535}) {
        assert(sample(0,failure,0,0)==-EIO);
        assert(sample(0,0,failure,0)==-EIO);
        assert(sample(0,0,0,failure)==-EIO);
    }
    for (int n=0; n<=0xffff; ++n) {
        const int expected=n<=KTC_MAX_RPM ? n : -ERANGE;
        for (int channel=0; channel<KTC_FAN_COUNT; ++channel)
            assert(sample(channel,n>>8,n&0xff,n>>8)==expected);
    }
}
void rpmCache() {
    static_assert(KTC_CONTROL_REFRESH_MS+ktc::defaultIntervalMs<KTC_CACHE_MS);
    // Model one tick per millisecond. The kernel supplies jiffies for both
    // timestamps and windows, including a wrap across the tick boundary.
    ktc_reading sample{};
    const auto hit=[&](unsigned long now,ktc_rpm_access access) {
        return ktc_rpm_hit(&sample,now,KTC_CACHE_MS,KTC_CONTROL_REFRESH_MS,access);
    };
    for (auto access:{KTC_RPM_OBSERVE,KTC_RPM_CONTROL,KTC_RPM_CACHE_ONLY}) {
        sample={};
        assert(!hit(0,access));
        sample={std::numeric_limits<unsigned long>::max()-10,2600,true};
        assert(hit(sample.updated+KTC_CONTROL_REFRESH_MS-1,access));
        assert(hit(sample.updated+KTC_CONTROL_REFRESH_MS,access)==(access!=KTC_RPM_CONTROL));
        assert(!hit(sample.updated+KTC_CACHE_MS,access));
        sample.result=-EIO;
        assert(hit(sample.updated+KTC_CACHE_MS-1,access));
        assert(!hit(sample.updated+KTC_CACHE_MS,access));
    }
    // A read 490 ms before START must not expire before the following
    // sample 520 ms later. STEP also refreshes before jitter can add up.
    sample={0,2400,true};
    for (unsigned long tick:{490ul,1010ul,1490ul,2030ul,2520ul}) {
        assert(hit(tick,KTC_RPM_CACHE_ONLY));
        assert(!hit(tick,KTC_RPM_CONTROL));
        sample.updated=tick;
    }
    assert(!hit(sample.updated+KTC_CACHE_MS,KTC_RPM_CACHE_ONLY));
}
void fixtures() {
    QTemporaryDir temp;
    assert(temp.isValid());
    const auto root=temp.path();
    const auto dmi=root+"/class/dmi/id/";
    const auto device=root+"/bus/platform/devices/" KTC_PLATFORM "/";
    const auto tach=root+"/class/hwmon/hwmon20/";
    const auto put=[](const QString &path,const QByteArray &data) {
        assert(QDir().mkpath(QFileInfo(path).absolutePath()));
        QFile f(path);
        assert(f.open(QIODevice::WriteOnly) && f.write(data+"\n")==data.size()+1);
    };
    auto inspect=[&] {return ktc::detail::fanCommand(root,{"status"})["driver"].toObject();};
    assert(inspect()["status"]=="other_model");
    put(dmi+"product_sku",KTC_PRODUCT_SKU);
    put(dmi+"board_vendor",KTC_BOARD_VENDOR);
    put(dmi+"sys_vendor",KTC_SYS_VENDOR);
    put(dmi+"board_name",KTC_BOARD_NAME);
    put(dmi+"bios_version",KTC_BIOS);
    assert(inspect()["status"]=="firmware_mismatch");
    put(dmi+"ec_firmware_release",KTC_EC);
    assert(inspect()["status"]=="no_acpi");
    put(device+"firmware_node/hid",KTC_HID);
    assert(inspect()["status"]=="unbound");
    const QString target=root+"/bus/platform/drivers/" KTC_DRIVER;
    assert(QDir().mkpath(target) && QFile::link(target,device+"driver"));
    assert(inspect()["status"]=="occupied");
    assert(QDir().mkpath(root+"/module/" KTC_DRIVER));
    put(tach+"name","case");
    put(tach+"fan1_input","4000");
    assert(inspect()["status"]=="incomplete");
    assert(inspect()["notebook_rpm"].toObject().isEmpty());
    put(tach+"name",KTC_DRIVER);
    put(tach+"fan2_input","65535");
    assert(inspect()["status"]=="incomplete");
    put(tach+"fan2_input","0");
    const auto result=inspect();
    assert(result["status"]=="reading" && result["read_only"].toBool());
    assert(result["notebook_rpm"].toObject()["fan2"].toInt(-1)==0);
    const QJsonObject early{{KTC_DRIVER " fan1",2400},{KTC_DRIVER " fan2",2500}};
    const auto matched=ktc::detail::fanCommand(root,{"status"},early);
    assert(matched["rpm"].toObject()==early);
    assert(matched["driver"].toObject()["notebook_rpm"].toObject()["fan2"]==2500);
    const auto missing=ktc::detail::fanCommand(root,{"status"},QJsonObject{});
    assert(missing["rpm"].toObject().isEmpty());
    assert(missing["driver"].toObject()["status"]=="incomplete");
    put(dmi+"board_name","different");
    assert(inspect()["status"]=="other_model" && !inspect()["active"].toBool());
}
void stats() {
    const ktc::Samples points{{{"fans",QJsonObject{{"fan1",0},{"fan2",3500}}}},
                              {{"fans",QJsonObject{{"fan1",4000},{"fan2",QJsonValue::Null}}}},
                              {{"fans",QJsonObject{{"fan2",-1}}}}};
    const auto report=ktc::summary(points)["fans"].toObject();
    assert(report["fan1"].toObject()["median"]==2000);
    assert(report["fan2"].toObject()["count"]==1);
    assert(report["fan2"].toObject()["max"]==3500);
}
}
int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    decoder();
    coherentReads();
    rpmCache();
    fixtures();
    stats();
}
