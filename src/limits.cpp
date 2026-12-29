#include "limits.hpp"
#include "telemetry.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QMap>
#include <QSet>
#include <QtEndian>
#include <array>
#include <algorithm>
#include <chrono>
#include <limits>
#include <numeric>
#include <sys/stat.h>

namespace ktc {
namespace {
using namespace Qt::StringLiterals;
using namespace std::chrono_literals;
constexpr qint64 scanUs = std::chrono::microseconds(15s).count();
constexpr qint64 longestIntervalUs = std::chrono::microseconds(10s).count();
// Bound uncertainty to 5 % of the shortest supported sampling period.
// Multiple packages must also fit inside this common read window.
constexpr qint64 maxReadSpanUs = qint64(minIntervalMs)*usPerMs/20;
constexpr qint64 maxTextBytes = 4096;
constexpr double plausiblePackageWatts = 1500.0; // corruption guard, not a hardware limit
constexpr quint64 edgeDivisor = 10; // accept a wrap only across the outer tenths
const auto valid = u"valid"_s;
const auto unsupported = u"unsupported"_s;
const auto unavailable = u"unavailable"_s;
const auto error = u"error"_s;
const auto stale = u"stale"_s;

QByteArray attr(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Unbuffered)) return {};
    return f.read(maxTextBytes).trimmed();
}

bool digits(const QByteArray &text) {
    return !text.isEmpty() && std::all_of(text.begin(),text.end(),[](char c){return c>='0' && c<='9';});
}

struct Count {
    quint64 value{};
    quint64 inode{};
    QString state;
};

Count counter(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Unbuffered)) return {0,0,unavailable};
    struct stat st{};
    if (::fstat(f.handle(), &st)) return {0,0,unavailable};
    const auto bytes = f.read(maxTextBytes).trimmed();
    bool ok = false;
    const auto value = bytes.toULongLong(&ok);
    if (f.error()!=QFileDevice::NoError) return {0,0,unavailable};
    if (!ok || !digits(bytes)) return {0,0,error};
    return {value,st.st_ino,valid};
}

void add(QJsonObject &values, QJsonObject &quality, const QString &key, const QJsonValue &value,
         const QString &state, const QString &source, const QString &unit) {
    values[key] = state==valid ? value : QJsonValue(QJsonValue::Null);
    quality[key] = QJsonObject{{"source",source},{"state",state},{"unit",unit},
                                {"age_ms",state==valid ? QJsonValue(0) : QJsonValue(QJsonValue::Null)}};
}

struct Thermal {
    QString path, scope, cpu;
    QByteArray package;
    Count count;
};

struct Energy {
    QString path;
    Count reading, range;
};

struct Metrics {
    QString state = unsupported;
    QJsonValue bits, soc;
    QString socState;
};

// Linux kgd_pp_interface.h gpu_metrics_v2_1, populated by smu_v13_0_5_ppt.c.
// Read offsets explicitly rather than overlaying a compiler-specific struct.
constexpr int v21Size = 120;
constexpr int formatOffset = 2, contentOffset = 3, socOffset = 6, throttleOffset = 108;
constexpr int formatVersion = 2, contentVersion = 1;
constexpr auto unavailableWord = std::numeric_limits<quint16>::max();
constexpr int maxTemperatureCenti = 15000;
constexpr double centiPerDegree = 100.0;
Metrics metrics(const QString &device) {
    Metrics out;
    if (device.isEmpty()) return out;
    out.state=unavailable;
    const auto power = attr(device + u"/power/runtime_status"_s);
    if (power=="suspended" || power=="suspending" || power=="resuming") return out;
    QFile f(device + u"/gpu_metrics"_s);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Unbuffered)) return out;
    const auto bytes=f.read(v21Size+1);
    if (f.error()!=QFileDevice::NoError) return out;
    out.state=error;
    if (bytes.size()<contentOffset+1) return out;
    if (bytes.at(formatOffset)!=formatVersion || bytes.at(contentOffset)!=contentVersion) {
        out.state=unsupported;
        return out;
    }
    if (bytes.size()!=v21Size || qFromLittleEndian<quint16>(bytes.constData())!=v21Size) return out;
    const auto raw=qFromLittleEndian<quint32>(bytes.constData()+throttleOffset);
    const auto temp=qFromLittleEndian<quint16>(bytes.constData()+socOffset);
    // ThrottlerStatus originates in a 16-bit field, even though the ABI slot is u32.
    if (raw<unavailableWord) {
        out.state=valid;
        out.bits=static_cast<qint64>(raw);
    } else if (raw==unavailableWord || raw==std::numeric_limits<quint32>::max()) out.state=unavailable;
    if (temp<=maxTemperatureCenti) {
        out.socState=valid;
        out.soc=temp/centiPerDegree;
    } else out.socState=(temp==unavailableWord ? unavailable : error);
    return out;
}

QString findAmd(const QString &root) {
    const QDir cards(root+u"/class/drm"_s);
    for (const auto &card : cards.entryInfoList({u"card[0-9]*"_s},QDir::Dirs)) {
        if (!digits(card.fileName().mid(4).toLatin1())) continue;
        const auto device=QFileInfo(card.filePath()+u"/device"_s).canonicalFilePath();
        if (device.isEmpty() || attr(device+u"/vendor"_s)!="0x1002") continue;
        const auto ip=device+u"/ip_discovery/die/0/MP1/0/"_s;
        if (attr(ip+u"major"_s)=="13" && attr(ip+u"minor"_s)=="0" &&
            attr(ip+u"revision"_s)=="5" && QFileInfo::exists(device+u"/gpu_metrics"_s)) return device;
    }
    return {};
}
}

QStringList amdFlags(quint32 raw) {
    // AMD smu13_driver_if_v13_0_5.h, THROTTLER_STATUS_BIT_*.
    static constexpr std::array flags{"SPL","FPPT","SPPT","SPPT_APU","THM_CORE","THM_GFX",
        "THM_SOC","TDC_VDD","TDC_SOC","PROCHOT_CPU","PROCHOT_GFX","EDC_CPU","EDC_GFX"};
    QStringList result;
    for (size_t n=0;n<flags.size();++n) {
        if (raw & (quint32{1}<<n)) result.append(QString::fromLatin1(flags[n]));
    }
    return result;
}

struct Limits::Impl {
    Impl(const QString &base, Clock sampleUs) : root(base), clockUs(sampleUs) {}
    qint64 energyAt=-1,energyInterval=0;
    QString root, boot, amd;
    const Clock clockUs;
    int currentSegment{};
    qint64 last=-1, nextScan=0, retryEnergy=0;
    QMap<QString,Thermal> previous;
    QStringList topology;
    QMap<QString,Energy> packages;
    bool thermalPresent=false;
    QString energyState=unsupported;

    QString thermal(qint64 now, QJsonArray &events, bool scan) {
        if (!scan && !thermalPresent) return unsupported;
        const QDir cpus(root+u"/devices/system/cpu"_s);
        QMap<QString,Thermal> fresh;
        QStringList mapping;
        QString state=unsupported;
        // Only CPUs providing the x86 thermal_throttle ABI participate.
        for (const auto &name : cpus.entryList({u"cpu[0-9]*"_s},QDir::Dirs,QDir::Name)) {
            if (!digits(name.mid(3).toLatin1())) continue;
            const auto path=cpus.filePath(name);
            const auto folder=path+u"/thermal_throttle/"_s;
            if (!QFileInfo::exists(folder) || attr(path+u"/online"_s)=="0") continue;
            const auto pkg=attr(path+u"/topology/physical_package_id"_s);
            const auto core=attr(path+u"/topology/core_id"_s);
            const auto die=attr(path+u"/topology/die_id"_s);
            mapping << name+'/'+QString::fromLatin1(pkg+'/'+core+'/'+die);
            for (const auto &scope : {u"core"_s,u"package"_s}) {
                const auto file=folder+scope+u"_throttle_count"_s;
                if (!QFileInfo::exists(file)) continue;
                if (scope==u"package" && !digits(pkg)) {state=error;continue;}
                const auto id=scope+'/'+(scope==u"package" ? QString::fromLatin1(pkg) : name);
                // Keep one stable representative per physical package.
                if (fresh.contains(id)) continue;
                const auto reading=counter(file);
                if (reading.state!=valid) {state=reading.state;continue;}
                if (state==unsupported) state=valid;
                fresh.insert(id,{file,scope,name,pkg,reading});
            }
        }
        thermalPresent=!mapping.isEmpty();
        if (topology==mapping) {
            for (auto it=fresh.cbegin();it!=fresh.cend();++it) {
                const auto old=previous.constFind(it.key());
                const auto &nowCount=it->count;
                if (old==previous.cend() || old->path!=it->path || old->count.inode!=nowCount.inode ||
                    nowCount.value<=old->count.value) continue;
                const auto delta=nowCount.value-old->count.value;
                const QJsonValue amount = delta<=quint64(std::numeric_limits<qint64>::max()) ?
                    QJsonValue(qint64(delta)) : QJsonValue(QString::number(delta));
                events.append(QJsonObject{{"boot_id",boot},{"mono_us",now},{"interval_start_us",last},
                    {"kind","thermal"},{"source","intel_thermal"},{"scope",it->scope},{"cpu",it->cpu},
                    {"package",QString::fromLatin1(it->package)},{"delta",amount},
                    {"counter",QString::number(nowCount.value)},
                    {"message",QStringLiteral("Thermische Ereignisse im Messintervall · %1 · +%2")
                       .arg(it.key()).arg(delta)}});
            }
        }
        previous=std::move(fresh);
        topology=std::move(mapping);
        return state;
    }

    QJsonValue energy(qint64 now) {
        if (now<retryEnergy) return {};
        const QDir zones(root+u"/class/powercap"_s);
        QMap<QString,Energy> fresh;
        auto reject=[&](const QString &reason)->QJsonValue {
            energyState=reason;
            retryEnergy=now+scanUs;
            packages.clear();
            return {};
        };
        qint64 firstRead=-1,lastRead=-1;
        const auto prefix=u"intel-rapl:"_s;
        for (const auto &entry:zones.entryInfoList({prefix+'*'},QDir::Dirs)) {
            // Exclude child domains, MMIO duplicates and non-package zones.
            if (!digits(entry.fileName().mid(prefix.size()).toLatin1())) continue;
            const auto path=entry.canonicalFilePath();
            if (path.isEmpty()) return reject(unavailable);
            const auto name=attr(path+u"/name"_s);
            if (name.isEmpty()) return reject(unavailable);
            if (!name.startsWith("package-") || !digits(name.mid(sizeof("package-")-1))) continue;
            const auto id=QString::fromLatin1(name);
            if (fresh.contains(id)) return reject(error);
            const auto before=clockUs();
            const auto reading=counter(path+u"/energy_uj"_s);
            const auto after=clockUs();
            if (reading.state!=valid) return reject(reading.state);
            if (firstRead<0) firstRead=before;
            if (before<0 || before<lastRead || after<before || after-firstRead>maxReadSpanUs) {
                // Uncertain counter time is not a persistent device failure.
                // Drop both sides of the ambiguous interval, then reseed.
                packages.clear();
                energyState=stale;
                return {};
            }
            lastRead=after;
            const auto range=counter(path+u"/max_energy_range_uj"_s);
            if (range.state!=valid) return reject(range.state);
            if (!range.value || reading.value>range.value) return reject(error);
            fresh.insert(id,{path,reading,range});
        }
        if (fresh.isEmpty()) return reject(unsupported);
        const auto measuredAt=std::midpoint(firstRead,lastRead);
        energyInterval=energyAt>=0 ? measuredAt-energyAt : 0;
        energyAt=measuredAt;
        energyState=packages.keys()==fresh.keys() && energyInterval>0 &&
            energyInterval<=longestIntervalUs ? valid : stale;
        double sum=0.0;
        for (auto it=fresh.cbegin();energyState==valid && it!=fresh.cend();++it) {
            const auto old=packages.constFind(it.key());
            const auto range=it->range.value;
            if (old==packages.cend() || it->path!=old->path || old->reading.inode!=it->reading.inode ||
                range!=old->range.value || old->range.inode!=it->range.inode) {energyState=stale;break;}
            const auto before=old->reading.value, after=it->reading.value;
            const bool wrap=after<before;
            if (wrap && (before<range-range/edgeDivisor || after>range/edgeDivisor)) {
                energyState=stale;break;
            }
            const auto delta=wrap ? (range-before)+after : after-before;
            const double watts=double(delta)/double(energyInterval); // microjoules per microsecond
            if (watts>plausiblePackageWatts) {energyState=error;break;}
            sum+=watts;
        }
        packages=std::move(fresh);
        return energyState==valid ? QJsonValue(sum) : QJsonValue(QJsonValue::Null);
    }

    QJsonObject sample(const QString &bootId, qint64 now, int segment) {
        if (boot!=bootId || bootId.isEmpty() || segment!=currentSegment || now<=last ||
            (last>=0 && now-last>longestIntervalUs)) {
            previous.clear();
            packages.clear();
            nextScan=retryEnergy=0;
            boot=bootId;
            currentSegment=segment;
        }
        const bool scan=now>=nextScan;
        if (scan) {amd=findAmd(root);nextScan=now+scanUs;}
        QJsonArray events;
        QJsonObject values,quality;
        const auto intel=thermal(now,events,scan);
        const auto watts=energy(now);
        add(values,quality,u"cpu_w"_s,watts,energyState,u"powercap"_s,u"W"_s);
        if (energyState==valid) {
            auto powerQuality=quality.value("cpu_w").toObject();
            powerQuality["mono_us"]=energyAt;
            powerQuality["interval_us"]=energyInterval;
            quality["cpu_w"]=powerQuality;
        }
        const auto metricsAt=clockUs();
        const auto sample=metrics(amd);
        add(values,quality,u"amd_status"_s,sample.bits,sample.state,u"amd_metrics"_s,u"bitmask"_s);
        add(values,quality,u"amd_soc_c"_s,sample.soc,sample.socState.isEmpty()?sample.state:sample.socState,
            u"amd_metrics"_s,u"°C"_s);
        for (const auto &field:{u"amd_status"_s,u"amd_soc_c"_s}) {
            auto info=quality[field].toObject();
            info["mono_us"]=metricsAt;
            quality[field]=info;
        }
        last=now;
        QJsonObject status{{"intel_thermal",intel},{"powercap",energyState},{"amd_metrics",sample.state}};
        return {{"values",values},{"quality",quality},{"events",events},{"status",status}};
    }
};

Limits::Limits(const QString &root) : Limits(root,monotonicUs) {}
Limits::Limits(const QString &root,Clock sampleUs)
    : impl_(std::make_unique<Impl>(root,sampleUs ? sampleUs : monotonicUs)) {}
Limits::~Limits()=default;
QJsonObject Limits::readPackage(qint64 monoUs) {
    const auto watts=impl_->energy(monoUs);
    if (!watts.isDouble() || impl_->energyState!=valid) return {};
    return {{"cpu_w",watts},{"mono_us",impl_->energyAt},{"interval_us",impl_->energyInterval}};
}
QJsonObject Limits::read(const QString &bootId,qint64 monoUs,int segment) {
    return impl_->sample(bootId,monoUs,segment);
}
}
