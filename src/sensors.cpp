#include "sensors.hpp"
#include "energypolicy.hpp"
#include "sensorlimits.h"
#include "limits.hpp"
#include "readchannel.hpp"
#include "fanclient.hpp"
#include "fans.hpp"
#include "fanlimits.h"
#include "fanread.h"
#include "records.hpp"
#include "sensors_nvml.hpp"
#include "../driver/xne16a25.h"

#include "sampleclock.hpp"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QJsonArray>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <numeric>
#include <optional>
#include <vector>
#include <unistd.h>

namespace ktc {
namespace {
using namespace Qt::StringLiterals;
using namespace std::chrono_literals;
using namespace sensor_limits;
using Clock = std::chrono::steady_clock;
using Instant = Clock::time_point;

// CPPC measures the whole intended interval. Only the sparse CLI can
// extend the normal gap bound. A resume still always reseeds the counters.
constexpr auto counterGap(std::chrono::milliseconds period) {
    return std::max(normalCounterGap,
                    std::min(period,std::chrono::milliseconds(maxIntervalMs))+schedulingSlack);
}
static_assert(counterGap(250ms)==3s);
static_assert(counterGap(3s)>3s && counterGap(5s)>5s && counterGap(6s)<6s);

QByteArray attribute(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Unbuffered)) return {};
    return file.read(attributeBytes).trimmed();
}

// QFile owns the descriptor. Use read(2) to distinguish EAGAIN from an
// empty attribute and from permanent failures. No bytes were consumed on
// EAGAIN, so the retry stays on the same device and file position.
QByteArray benchmarkRpm(const QString &path,detail::fan_read::ReadWindow &window) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Unbuffered)) return {};
    std::array<char,attributeBytes> bytes;
    const auto size=window.run([&]() -> ssize_t {
        const auto n=::read(file.handle(),bytes.data(),bytes.size());
        return n<0 ? -errno : n;
    });
    if (size<=0 || size>=ssize_t(bytes.size())) return {};
    return QByteArray(bytes.data(),size).trimmed();
}

qint64 sampleUs() {
    return sample_clock::readUs(CLOCK_MONOTONIC);
}

QJsonValue temperature(const QString &path,const QString &key,QJsonObject &states) {
    const auto data=attribute(path);
    bool ok=false;
    const int raw=data.toInt(&ok);
    if (!ok || raw<minTemperatureMilli || raw>maxTemperatureMilli) {
        states[key]=data.isEmpty() ? "unavailable" : "error";
        return QJsonValue::Null;
    }
    return raw/milliDegreesPerDegree;
}

struct Counters {
    quint64 reference;
    quint64 delivered;
};

std::optional<Counters> counters(const QString &path) {
    const auto line = attribute(path).simplified();
    constexpr auto ref = "ref:"_L1;
    constexpr auto del = " del:"_L1;
    const auto split = line.indexOf(del.data());
    if (!line.startsWith(ref.data()) || split < ref.size()) return {};
    bool refOk = false;
    bool delOk = false;
    const QByteArrayView view{line};
    const auto r = view.sliced(ref.size(), split - ref.size()).toULongLong(&refOk);
    const auto d = view.sliced(split + del.size()).toULongLong(&delOk);
    if (!refOk || !delOk) return {};
    return Counters{r, d};
}

struct Cpu {
    int id;
    bool primary;
    QString feedback;
    double referenceMHz;
    std::optional<Counters> previous;
};

// Group by the kernel's shared L3 lists. Selecting the largest group by capacity
// keeps this independent of APIC numbering and of the current game's affinity.
std::vector<Cpu> discoverCpus(const QString &root) {
    struct Group {
        int kib = 0;
        std::vector<Cpu> members;
    };
    QMap<QByteArray, Group> groups;
    const auto cpus = QDir(root).entryList({u"cpu[0-9]*"_s}, QDir::Dirs, QDir::Name);
    for (const auto &id : cpus) {
        const QString path = root + '/'_L1 + id;
        const QString cache = path + u"/cache/index3/"_s;
        const auto sharing = attribute(cache + u"shared_cpu_list"_s);
        const auto size = attribute(cache + u"size"_s);
        if (sharing.isEmpty() || !size.endsWith('K')) continue;
        const auto kib = size.chopped(1).toInt();
        const QString cppc = path + u"/acpi_cppc/"_s;
        const auto nominal = attribute(cppc + u"nominal_freq"_s).toInt();
        if (kib <= 0 || nominal <= 0) continue;
        const auto referencePerf = attribute(cppc + u"reference_perf"_s).toInt();
        const auto nominalPerf = attribute(cppc + u"nominal_perf"_s).toInt();
        const auto ratio = referencePerf > 0 && nominalPerf > 0
            ? static_cast<double>(referencePerf) / nominalPerf : 1.0;
        auto &group = groups[sharing];
        group.kib = kib;
        bool ok=false;
        const auto number=id.mid(3).toInt(&ok);
        if (ok && number>=0 && number<maxLogicalCpus)
            group.members.push_back({number,false,cppc + u"feedback_ctrs"_s,nominal*ratio,{}});
    }
    if (groups.isEmpty()) return {};
    const auto best = std::max_element(groups.begin(), groups.end(),
        [](const Group &left, const Group &right) { return left.kib < right.kib; });
    std::vector<Cpu> result;
    for (auto &group:groups)
        for (auto &cpu:group.members) {
            cpu.primary=(&group==&best.value());
            result.push_back(std::move(cpu));
        }
    return result;
}

class CpuClock {
public:
    explicit CpuClock(const QString &root) : cpus_(discoverCpus(root)) {
        valid_.reserve(cpus_.size());
        for (const auto &cpu:cpus_) logical_=std::max(logical_,cpu.id+1);
    }

    QJsonValue read(Instant now,QJsonArray &cores,std::chrono::milliseconds maxCounterGap) {
        for (int i=0;i<logical_;++i) cores.append(QJsonValue::Null);
        const auto gap = now - last_;
        last_ = now;
        const auto seconds = std::chrono::duration<double>(gap).count();
        valid_.clear();
        for (auto &cpu : cpus_) {
            const auto previous = cpu.previous;
            cpu.previous = counters(cpu.feedback);
            if (!previous || !cpu.previous || seconds <= 0 || gap > maxCounterGap) continue;
            const auto current = *cpu.previous;
            if (current.reference <= previous->reference ||
                current.delivered <= previous->delivered) continue;
            const auto ref = static_cast<double>(current.reference - previous->reference);
            const auto activeThreshold = cpu.referenceMHz * cyclesPerMHz * seconds * minimumBusyFraction;
            if (ref < activeThreshold) continue;
            const auto del = static_cast<double>(current.delivered - previous->delivered);
            const auto mhz = cpu.referenceMHz * del / ref;
            if (std::round(mhz) >= 1 && mhz <= maxCoreMHz) {
                cores[cpu.id]=std::round(mhz);
                if (cpu.primary) valid_.push_back(mhz);
            }
        }
        if (valid_.empty()) return QJsonValue::Null;
        std::sort(valid_.begin(), valid_.end());
        const auto midpoint = std::midpoint(valid_[(valid_.size()-1)/2], valid_[valid_.size()/2]);
        return std::round(midpoint);
    }

private:
    int logical_=0;
    std::vector<Cpu> cpus_;
    std::vector<double> valid_;
    Instant last_{};
};

struct Input {
    QString key;
    QString path;
};

QString friendlyName(const QString &driver) {
    if (driver == u"spd5118") return u"RAM"_s;
    if (driver == u"nvme") return u"NVMe"_s;
    if (driver == u"amdgpu") return u"AMD iGPU"_s;
    if (driver == u"acpitz") return u"ACPI"_s;
    if (driver.startsWith(u"iwlwifi")) return u"WLAN"_s;
    return {};
}

struct Hwmon {
    std::vector<Input> temperatures;
    std::vector<Input> fans;
    std::vector<Input> extra;

    enum class Scope { All, FansOnly };

    explicit Hwmon(const QString &root, Scope scope = Scope::All) {
        QStringList filters{u"fan[0-9]*_input"_s};
        if (scope == Scope::All) filters.push_back(u"temp[0-9]*_input"_s);
        // Use canonical device paths, not probe order. Keep hot-plug changes
        // from silently reusing an old hwmon number for an unrelated source.
        QStringList devices;
        for (const auto &info : QDir(root).entryInfoList({u"hwmon*"_s}, QDir::Dirs)) {
            const auto device = info.canonicalFilePath();
            if (!device.isEmpty()) devices.push_back(device);
        }
        devices.sort();
        QMap<QString, int> counts;
        for (const auto &device : devices) {
            const auto driver = QString::fromUtf8(attribute(device + u"/name"_s));
            if (driver.isEmpty()) continue;
            const auto inputs = QDir(device).entryList(filters, QDir::Files, QDir::Name);
            for (const auto &file : inputs) {
                const auto path = device + '/'_L1 + file;
                const auto prefix = file.section('_'_L1, 0, 0);
                const auto label = QString::fromUtf8(attribute(device + '/'_L1 + prefix + u"_label"_s));
                if (prefix.startsWith(u"fan")) {
                    QString key = driver + ' '_L1 + prefix;
                    if (!label.isEmpty()) key += u" · "_s + label;
                    const int index = ++counts[key];
                    if (index > 1) key += QString::number(index).prepend(u" #"_s);
                    fans.push_back({key, path});
                } else if (driver == u"k10temp" || driver == u"zenpower") {
                    if (label == u"Tctl") temperatures.push_back({u"cpu_c"_s,path});
                    if (label == u"Tccd1") temperatures.push_back({u"ccd1_c"_s,path});
                    if (label == u"Tccd2") temperatures.push_back({u"ccd2_c"_s,path});
                } else {
                    auto name = friendlyName(driver);
                    if (name.isEmpty()) continue;
                    if (driver == u"nvme" && !label.isEmpty() && label.toLower() != u"composite")
                        continue;
                    const int index = ++counts[name];
                    if (index > 1 || driver == u"nvme" || driver == u"spd5118" || driver == u"acpitz")
                        name += ' '_L1 + QString::number(index);
                    extra.push_back({name, path});
                }
            }
        }
    }
    QJsonObject readFans(QJsonObject *states=nullptr,QJsonObject *times=nullptr,
                         const std::atomic_bool *benchmarkStop=nullptr) const {
        QJsonObject values;
        std::optional<detail::fan_read::ReadWindow> window;
        for (const auto &[name, path] : fans) {
            bool valid = false;
            const bool internal=name.startsWith(KTC_DRIVER " ");
            if (times) {
                if (internal && !times->contains(fan_limits::rpmBootKey)) {
                    const auto first=sample_clock::readUs(CLOCK_BOOTTIME);
                    times->insert(fan_limits::rpmBootKey,first);
                    if (benchmarkStop) window.emplace(detail::fan_read::Source::Tachometers,first,benchmarkStop);
                }
                times->insert("fans."+name,sampleUs());
            }
            const auto data=internal && window ? benchmarkRpm(path,*window) : attribute(path);
            const int rpm = data.toInt(&valid);
            if (valid && rpm >= 0 && (!internal || rpm<=KTC_MAX_RPM))
                values.insert(name,rpm);
            else if (states)
                states->insert("fans."+name, data.isEmpty() ? "unavailable" : "error");
        }
        return values;
    }
};

} // namespace

int detail::sensorWorker() {
    // Construct only passive readers. No path or command is accepted over IPC.
    detail::Nvidia gpu(true);
    std::optional<Hwmon> hw;
    std::optional<Limits> package;
    Instant scanAt{};
    return serveReadings([&](Query query) {
        if (query.group==ReadGroup::Package) {
            if (!package) package.emplace();
            return package->readPackage(sampleUs());
        }
        QJsonObject out,states,times;
        if (query.group==ReadGroup::Gpu) {
            gpu.appendTo(out);
            return out;
        }
        if (query.rpm || query.group==ReadGroup::Peripheral) {
            const auto now=Clock::now();
            if (!hw || query.rescan || now>=scanAt) {
                hw.emplace(u"/sys/class/hwmon"_s,query.rpm?Hwmon::Scope::FansOnly:Hwmon::Scope::All);
                scanAt=now+topologyPeriod;
            }
        }
        if (query.group==ReadGroup::Peripheral) {
            QJsonObject extra;
            for (const auto &[name,path]:hw->extra) {
                const auto key="extra."+name;
                times[key]=sampleUs();
                extra[name]=temperature(path,key,states);
            }
            out["extra"]=extra;
        } else {
            if (query.rpm) out["fans"]=hw->readFans(&states,&times);
            if (query.capabilities) {
                const auto started=sample_clock::currentStamp();
                auto caps=backgroundFans(query.check,query.prefetchedFans);
                caps["profile_mono_us"]=started.monoUs;
                caps["profile_boot_us"]=started.bootUs;
                out["capabilities"]=caps;
                if (query.check) out["status"]=caps["control"];
            } else if (query.check) {
                out["status"]=fanControlStatus(true,Capabilities::Read,StatusAccess::SensorWorker);
            }
        }
        out["_states"]=states;
        out["_times"]=times;
        return out;
    });
}

QJsonObject fanSnapshot(const QString &sysfsRoot) {
    return Hwmon(sysfsRoot + QStringLiteral("/class/hwmon"), Hwmon::Scope::FansOnly).readFans();
}

struct Sensors::Impl {
    QString cpuRoot;
    QString hwmonRoot;
    CpuClock clock;
    EnergyPolicies policies;
    bool refreshPolicy=false;
    const std::chrono::milliseconds maxGap;
    const bool observe;
    detail::Nvidia nvidia;
    detail::ReadChannel gpuReader,peripheral;
    bool gpuFirst=true;
    std::optional<QString> online;
    Hwmon hwmon;
    Instant nextScan;
    Instant nextPeripheral{};
    QJsonObject cached,extraTimes,extraStates;
    sample_clock::Timeline timeline;

    Impl(const QString &root, bool live, std::chrono::milliseconds period=0ms,Mode mode=Mode::Direct)
        : cpuRoot(root + u"/devices/system/cpu"_s), hwmonRoot(root + u"/class/hwmon"_s),
          clock(cpuRoot), policies(root), maxGap(counterGap(period)),
          observe(mode==Mode::Observe),nvidia(live && !observe),
          hwmon(hwmonRoot),nextScan(Clock::now()+topologyPeriod) {
        if (observe) prefetchPeripherals(Clock::now(),true);
    }

    void prefetchPeripherals(Instant now,bool rescan) {
        if (rescan) peripheral.invalidate();
        if (peripheral.request({detail::ReadGroup::Peripheral,false,false,false,rescan}))
            nextPeripheral=now+peripheralPeriod;
    }

    void collectPeripherals() {
        auto data=peripheral.receive();
        if (!data.contains("extra")) return;
        cached=data["extra"].toObject();
        extraTimes=data["_times"].toObject();
        extraStates=data["_states"].toObject();
    }
    QJsonObject read(bool controlling,const std::atomic_bool *benchmarkStop=nullptr) {
        const auto now = Clock::now();
        const auto continuity=timeline.advance(sample_clock::currentStamp());
        const bool resumed=continuity!=sample_clock::Continuity::Continuous;
        if (resumed) {
            nextScan={};
            gpuReader.invalidate();
            peripheral.invalidate();
            cached={};extraTimes={};extraStates={};
        }
        QJsonObject times,states;
        const auto mark=[&](const QString &key) {times.insert(key,sampleUs());};
        bool gpuRequested=false;
        if (observe) {
            // Late GPU replies belong to a previous sample. Never shift them
            // forward to the new tick or build a queue behind a blocked call.
            if (gpuReader.busy()) (void)gpuReader.receive();
            gpuRequested=gpuReader.request({detail::ReadGroup::Gpu});
        }
        const auto policy=policies.sample(resumed || refreshPolicy);
        refreshPolicy=false;
        const auto current=policy["online"].toString();
        const bool rescan=now>=nextScan;
        if (resumed || (online && current!=*online) || (rescan && current.isEmpty()))
            clock=CpuClock(cpuRoot);
        online=current;
        if (rescan) {
            hwmon = Hwmon(hwmonRoot);
            nextScan = now + topologyPeriod;
            nextPeripheral = now;
        }
        mark("core_mhz");
        mark("cpu_mhz");
        QJsonArray cores;
        QJsonObject out{{u"cpu_c"_s, QJsonValue::Null}, {u"ccd1_c"_s, QJsonValue::Null},
                        {u"ccd2_c"_s, QJsonValue::Null}, {u"cpu_mhz"_s, clock.read(Clock::now(),cores,maxGap)}};
        out["core_mhz"]=cores;
        // Use the same CPUFreq observation for the legacy fields and for
        // policy-level energy diagnostics, even on systems with shared policies.
        times["cpu_boost"]=policy["mono_us"];
        times["cpu_epp"]=policy["mono_us"];
        // The stepped runner may project one policy ceiling to a legacy
        // scalar. Date that scalar from the same CPUFreq read boundary.
        times["cpu_limit_mhz"]=policy["mono_us"];
        out["cpu_boost"]=policy["boost"];
        out["cpu_epp"]=policy["cpu0_epp"];
        out["_policies"]=policy;
        for (const auto &[name,path] : hwmon.temperatures) {
            mark(name);
            out[name] = temperature(path,name,states);
        }
        if (observe) {
            collectPeripherals();
            if (now>=nextPeripheral) prefetchPeripherals(now,rescan);
        } else {
            out[u"fans"_s]=hwmon.readFans(&states,&times,benchmarkStop);
            if (now>=nextPeripheral) {
                cached={};extraTimes={};extraStates={};
                for (const auto &[name,path]:hwmon.extra) {
                    extraTimes.insert("extra."+name,sampleUs());
                    cached[name]=temperature(path,"extra."+name,extraStates);
                }
                nextPeripheral=now+peripheralPeriod;
            }
        }
        out[u"extra"_s] = cached;
        for (auto it=extraTimes.begin();it!=extraTimes.end();++it) times.insert(it.key(),it.value());
        for (auto it=extraStates.begin();it!=extraStates.end();++it) states.insert(it.key(),it.value());
        if (observe) {
            const auto budget=gpuFirst ? firstGpuBudget : controlling ? controlGpuBudget : passiveGpuBudget;
            const auto gpu=gpuRequested ? gpuReader.receive(static_cast<int>(budget.count())) : QJsonObject{};
            gpuFirst=false;
            if (!gpu.isEmpty()) {
                for (auto i=gpu.begin();i!=gpu.end();++i) out[i.key()]=i.value();
            } else {
                nvidia.appendTo(out); // Schema with null values, no live handle.
                auto unavailable=out.value("_nvml_states").toObject();
                for (auto i=unavailable.begin();i!=unavailable.end();++i) i.value()="unavailable";
                out["_nvml_states"]=unavailable;
            }
        } else nvidia.appendTo(out);
        const auto nvStates=out.take("_nvml_states").toObject();
        for (auto i=nvStates.begin();i!=nvStates.end();++i) states.insert(i.key(),i.value());
        const auto nvTimes=out.take("_nvml_times").toObject();
        for (auto i=nvTimes.begin();i!=nvTimes.end();++i) times.insert(i.key(),i.value());
        out["_times"]=times;
        out["_states"]=states;
        return out;
    }
};

Sensors::Sensors() : Sensors(std::chrono::milliseconds::zero()) {}
Sensors::Sensors(std::chrono::milliseconds interval, Mode mode)
    : impl_(std::make_unique<Impl>(u"/sys"_s,true,interval,mode)) {}
Sensors::Sensors(const QString &root) : impl_(std::make_unique<Impl>(root, false)) {}
Sensors::~Sensors() = default;
void Sensors::refreshPolicies() { impl_->refreshPolicy=true; }
void Sensors::refreshHwmon() { impl_->nextScan=Instant{}; }
void Sensors::prefetch(std::chrono::milliseconds untilNext) {
    if (!impl_->observe) return;
    // A GPU result after the sampling deadline can only belong to the
    // previous tick. Drain it before a long sleep triggers a false timeout.
    if (impl_->gpuReader.busy()) (void)impl_->gpuReader.receive();
    impl_->collectPeripherals();
    const auto now=Clock::now();
    if (now+untilNext>=impl_->nextPeripheral && untilNext<=std::chrono::milliseconds(defaultIntervalMs))
        impl_->prefetchPeripherals(now,false);
}
QJsonObject Sensors::read(bool controlling) { return impl_->read(controlling); }
QJsonObject Sensors::readerHealth() const {
    if (!impl_->observe) return {};
    return {{"gpu",impl_->gpuReader.health()},{"peripheral",impl_->peripheral.health()}};
}
QJsonObject Sensors::readForBenchmark(const std::atomic_bool &stop) {
    return impl_->read(false,&stop);
}

} // namespace ktc
