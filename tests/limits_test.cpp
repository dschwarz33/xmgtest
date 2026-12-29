#include "limits.hpp"
#include "sensors_nvml.hpp"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QTemporaryDir>
#include <QtEndian>
#include <cassert>

namespace {
void writeFile(const QString &path,const QByteArray &data) {
    QFile f(path);
    if (!QDir().mkpath(QFileInfo(f).absolutePath()) ||
        !f.open(QIODevice::WriteOnly | QIODevice::Truncate) || f.write(data)!=data.size())
        qFatal("Cannot write sensor fixture");
}

void intel(const QString &root) {
    const auto cpu=root+"/devices/system/cpu/cpu";
    const auto first=cpu+"0/thermal_throttle/package_throttle_count";
    const auto second=cpu+"1/thermal_throttle/package_throttle_count";
    const auto core=cpu+"1/thermal_throttle/core_throttle_count";
    writeFile(cpu+"0/topology/physical_package_id","0");
    writeFile(cpu+"1/topology/physical_package_id","0");
    writeFile(cpu+"0/topology/core_id","0");
    writeFile(cpu+"1/topology/core_id","1");
    writeFile(first,"10");
    writeFile(second,"10");
    writeFile(core,"15");
    ktc::Limits probe(root);
    qint64 time=0;
    QString boot="boot1";
    int segment=0;
    auto read=[&](){return probe.read(boot,time+=500000,segment)["events"].toArray();};
    assert(read().isEmpty());
    writeFile(first,"12");
    writeFile(second,"12");
    writeFile(core,"16");
    auto events=read();
    assert(events.size()==2);
    assert(events.at(0)["scope"]=="core" && events.at(0)["delta"]==1);
    assert(events.at(1)["scope"]=="package" && events.at(1)["delta"]==2);
    assert(events.at(1)["interval_start_us"]==500000 && events.at(1)["mono_us"]==1000000);
    assert(read().isEmpty());
    writeFile(first,"2");
    assert(read().isEmpty());
    writeFile(first,"3");
    assert(read().at(0)["delta"]==1);
    writeFile(first,"10");
    ++segment;
    assert(read().isEmpty());
    boot="boot2";
    writeFile(first,"12");
    assert(read().isEmpty());
    writeFile(cpu+"0/online","0");
    writeFile(second,"50");
    assert(read().isEmpty());
    writeFile(second,"52");
    assert(read().at(0)["delta"]==2);
    writeFile(cpu+"1/topology/core_id","0");
    writeFile(core,"24");
    writeFile(second,"58");
    assert(read().isEmpty());
    writeFile(cpu+"1/topology/physical_package_id","1");
    writeFile(second,"67");
    assert(read().isEmpty());
    writeFile(second,"invalid");
    assert(read().isEmpty());
    writeFile(second,"300");
    assert(read().isEmpty());
    const bool moved=QFile::rename(second,second+".old");
    assert(moved);
    writeFile(second,"900");
    assert(read().isEmpty());
}

qint64 simulatedUs=0;
qint64 simulatedReadDurationUs=0;
qint64 counterClock() {
    const auto now=simulatedUs;
    simulatedUs+=simulatedReadDurationUs;
    return now;
}

void rapl(const QString &root) {
    const auto prefix=root+"/class/powercap/intel-rapl:";
    auto zone=[&](const QString &index,const QByteArray &name,const QByteArray &sample) {
        const auto path=prefix+index+'/';
        writeFile(path+"name",name);
        writeFile(path+"max_energy_range_uj","65536000000");
        writeFile(path+"energy_uj",sample);
        return path+"energy_uj";
    };
    const auto pkg=zone("0","package-0","65535000000");
    const auto sub=zone("0:0","core","0");
    zone("1","psys","0");
    ktc::Limits limits(root,counterClock);
    auto &time=simulatedUs;
    time=0;
    int segment=0;
    auto read=[&](){return limits.read("test",time+=500000,segment)["values"].toObject()["cpu_w"].toVariant();};
    assert(read().isNull());
    writeFile(pkg,"9000000");
    writeFile(sub,"5000000");
    const auto wrapped=limits.read("test",time+=500000,segment);
    assert(wrapped["values"].toObject()["cpu_w"]==20.);
    assert(wrapped["quality"].toObject()["cpu_w"].toObject()["interval_us"]==500000);
    writeFile(pkg,"1000");
    assert(read().isNull());
    assert(read().toDouble()==0.);
    auto pkg2=zone("2","package-1","100000");
    assert(read().isNull());
    writeFile(pkg,"5001000");
    writeFile(pkg2,"15100000");
    assert(read().toDouble()==40.);
    ++segment;
    writeFile(pkg2,"20100000");
    assert(read().isNull());
    writeFile(pkg,"3000000000");
    assert(read().isNull());
    writeFile(pkg,"-42");
    auto broken=limits.read("test",time+=500000,segment);
    assert(broken.value("status")["powercap"]=="error" && broken.value("values")["cpu_w"].isNull());
    writeFile(pkg,"1200");
    assert(read().isNull());
    time+=16000000;
    assert(read().isNull());
    writeFile(pkg,"5001200");
    assert(read().toDouble()==10.);
}

void packageOnly(const QString &root) {
    const auto zone=root+"/class/powercap/intel-rapl:0/";
    writeFile(zone+"name","package-0");
    writeFile(zone+"max_energy_range_uj","65536000000");
    ktc::Limits package(root,counterClock);
    auto read=[&](qint64 atUs,const QByteArray &energy) {
        simulatedUs=atUs;
        writeFile(zone+"energy_uj",energy);
        return package.readPackage(atUs);
    };
    assert(read(500'000,"0").isEmpty());
    const auto valid=read(1'000'000,"37500000");
    assert(valid.size()==3 && valid["cpu_w"]==75.0 && valid["mono_us"]==1'000'000 &&
           valid["interval_us"]==500'000);
    // One invalid counter breaks the baseline. Recovery needs two fresh reads.
    assert(read(1'500'000,"bad").isEmpty());
    assert(read(2'000'000,"40000000").isEmpty());
    assert(read(20'000'000,"50000000").isEmpty());
    assert(read(20'500'000,"60000000")["cpu_w"]==20.);
}

void counterTiming(const QString &root) {
    // Constant 60 W. A side query delays the second tick by 100 ms.
    // Its neighbours must each report 60 W, independent of the scheduling clock.
    constexpr qint64 powerW=60;
    constexpr qint64 rangeUj=65536000000;
    const auto zone=root+"/class/powercap/intel-rapl:0/";
    writeFile(zone+"name","package-0");
    writeFile(zone+"max_energy_range_uj",QByteArray::number(rangeUj));
    ktc::Limits limits(root,counterClock);
    const auto read=[&](qint64 scheduleUs,qint64 atUs,qint64 durationUs=0) {
        simulatedUs=atUs;
        simulatedReadDurationUs=durationUs;
        writeFile(zone+"energy_uj",QByteArray::number(((atUs+durationUs/2)*powerW)%rangeUj));
        return limits.read("boot",scheduleUs,0);
    };
    assert(read(250'000,250'000).value("values")["cpu_w"].isNull());
    const auto delayed=read(500'000,600'000);
    assert(delayed["values"]["cpu_w"]==powerW);
    assert(delayed["quality"]["cpu_w"]["mono_us"]==600'000);
    assert(delayed["quality"]["cpu_w"]["interval_us"]==350'000);
    const auto next=read(750'000,750'000);
    assert(next["values"]["cpu_w"]==powerW);
    assert(next["quality"]["cpu_w"]["interval_us"]==150'000);
    const auto bracket=read(1'000'000,1'000'000,100);
    assert(bracket["values"]["cpu_w"]==powerW);
    assert(bracket["quality"]["cpu_w"]["mono_us"]==1'000'050);
    assert(bracket["quality"]["cpu_w"]["interval_us"]==250'050);
    const auto uncertain=read(1'250'000,1'250'000,100'000);
    assert(uncertain["values"]["cpu_w"].isNull() && uncertain["status"]["powercap"]=="stale");
    assert(read(1'500'000,1'500'000).value("values")["cpu_w"].isNull());
    assert(read(1'750'000,1'750'000).value("values")["cpu_w"]==powerW);
    assert(read(2'000'000,1'750'000).value("values")["cpu_w"].isNull());
}

void amd(const QString &root) {
    const auto card=root+"/class/drm/card4/device/";
    const auto smu=card+"ip_discovery/die/0/MP1/0/";
    const auto metrics=card+"gpu_metrics";
    writeFile(card+"vendor","0x1002");
    writeFile(smu+"major","13");
    writeFile(smu+"minor","0");
    writeFile(smu+"revision","4");
    QByteArray buf(120,0);
    qToLittleEndian<quint16>(120,buf.data());
    buf[2]=2;
    buf[3]=1;
    qToLittleEndian<quint16>(7125,buf.data()+6);
    qToLittleEndian<quint32>(0x810,buf.data()+108);
    writeFile(metrics,buf);
    ktc::Limits probe(root);
    assert(probe.read("A",0,0).value("status")["amd_metrics"]=="unsupported");
    writeFile(smu+"revision","5");
    const auto read=probe.read("A",1000,1);
    assert(read.value("values")["amd_soc_c"]==71.25);
    assert(read.value("values")["amd_status"]==0x810);
    assert(read.value("quality")["amd_status"]["unit"]=="bitmask");
    assert(ktc::amdFlags(0x810)==QStringList({"THM_CORE","EDC_CPU"}));
    assert(ktc::amdFlags(0).isEmpty());
    buf[3]=2;
    writeFile(metrics,buf);
    assert(probe.read("A",2000,1).value("status")["amd_metrics"]=="unsupported");
    buf[3]=1;
    writeFile(metrics,buf.left(80));
    assert(probe.read("A",3000,1).value("status")["amd_metrics"]=="error");
    qToLittleEndian<quint32>(0xffffffffu,buf.data()+108);
    writeFile(metrics,buf);
    assert(probe.read("A",4000,1).value("values")["amd_status"].isNull());
    qToLittleEndian<quint32>(0,buf.data()+108);
    writeFile(metrics,buf);
    assert(probe.read("A",5000,1).value("values")["amd_status"]==0);
    writeFile(card+"power/runtime_status","suspended");
    assert(probe.read("A",6000,1).value("status")["amd_metrics"]=="unavailable");
}
}

int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    QTemporaryDir dir;
    assert(dir.isValid());
    const auto missing=ktc::Limits(dir.path()).read("test",0,0);
    assert(missing.value("status")["intel_thermal"]=="unsupported");
    assert(missing.value("status")["powercap"]=="unsupported");
    assert(missing.value("values")["cpu_w"].isNull());
    QJsonObject gpu;
    ktc::detail::Nvidia(false).appendTo(gpu);
    assert(gpu["gpu_power_cap"].isNull() && gpu["gpu_power_brake"].isNull());
    assert(gpu.value("_nvml_states")["gpu_thermal"]=="unsupported");
    intel(dir.path()+"/intel");
    rapl(dir.path()+"/rapl");
    packageOnly(dir.path()+"/cli");
    counterTiming(dir.path()+"/timing");
    amd(dir.path()+"/amd");
}
