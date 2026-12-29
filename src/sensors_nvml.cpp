#include "sensors_nvml.hpp"
#include "telemetry.hpp"
#include <cstdlib>

#include <QLibrary>
#include <QDir>
#include <QFile>
#include <algorithm>
#include <array>
#include <utility>

#if __has_include(<nvml.h>)
#include <nvml.h>
#endif

namespace ktc::detail {
using namespace Qt::StringLiterals;

namespace {
#if __has_include(<nvml.h>)
constexpr bool nvmlAvailable=true;

QByteArray attribute(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Unbuffered)) return {};
    constexpr qint64 maxAttributeSize=64;
    return f.read(maxAttributeSize).trimmed();
}

QStringList runtimePaths(const QString &root) {
    const QDir cards(root+u"/class/drm"_s);
    QStringList result;
    for (const auto &entry:cards.entryInfoList({u"card[0-9]*"_s},QDir::Dirs)) {
        if (entry.fileName().contains('-')) continue;
        const auto dev=entry.filePath()+u"/device"_s;
        if (attribute(dev+u"/vendor"_s)=="0x10de")
            result.append(dev+u"/power/runtime_status"_s);
    }
    // During early login the PCI device may exist before any DRM card.
    if (result.isEmpty()) {
        const QDir pci(root+u"/bus/pci/devices"_s);
        for (const auto &entry:pci.entryInfoList(QDir::Dirs|QDir::NoDotAndDotDot)) {
            const auto dev=entry.filePath();
            if (attribute(dev+u"/vendor"_s)=="0x10de" && attribute(dev+u"/class"_s).startsWith("0x03"))
                result.append(dev+u"/power/runtime_status"_s);
        }
    }
    return result;
}

enum class Power { Awake, Sleeping, Unknown };

Power runtimePower(const QStringList &paths) {
    if (paths.isEmpty()) return Power::Unknown;
    for (const auto &path:paths) {
        const auto value=attribute(path);
        if (value=="suspended" || value=="suspending" || value=="resuming") return Power::Sleeping;
        if (value!="active" && value!="unsupported") return Power::Unknown;
    }
    return Power::Awake;
}
#else
constexpr bool nvmlAvailable=false;
#endif
}

#if __has_include(<nvml.h>)
struct Nvidia::Library {
    QLibrary driver;

    template<typename Fn>
    Fn resolve(const char *symbol) {
        return reinterpret_cast<Fn>(driver.resolve(symbol));
    }

    decltype(&nvmlShutdown) shutdown{};
    decltype(&nvmlDeviceGetPowerUsage) power{};
    decltype(&nvmlDeviceGetPowerManagementLimit) configuredLimit{};
    decltype(&nvmlDeviceGetEnforcedPowerLimit) enforcedLimit{};
#ifdef NVML_FI_DEV_POWER_CURRENT_LIMIT
    decltype(&nvmlDeviceGetFieldValues) fields{};
#endif
    decltype(&nvmlDeviceGetClockInfo) clock{};
    decltype(&nvmlDeviceGetUtilizationRates) utilization{};
    decltype(&nvmlDeviceGetMemoryInfo) memory{};
#ifdef nvmlMemory_v2
    decltype(&nvmlDeviceGetMemoryInfo_v2) memoryV2{};
#endif
    decltype(&nvmlDeviceGetFanSpeed) fan{};
#ifdef nvmlTemperature_v1
    decltype(&nvmlDeviceGetTemperatureV) temperature{};
#endif
    // Resolve the legacy symbol at runtime, including with a newer header.
    using LegacyTemperature=nvmlReturn_t (*)(nvmlDevice_t,nvmlTemperatureSensors_t,unsigned int *);
    LegacyTemperature legacyTemperature{};
#ifdef nvmlClocksEventReasonSwThermalSlowdown
    decltype(&nvmlDeviceGetCurrentClocksEventReasons) events{};
#else
    decltype(&nvmlDeviceGetCurrentClocksThrottleReasons) events{};
#endif
    decltype(events) supported{};
    nvmlDevice_t device{};

    explicit Library(const QString &name) : driver(name) {
        if (!driver.load()) return;
        const auto init = resolve<decltype(&nvmlInit_v2)>("nvmlInit_v2");
        const auto close = resolve<decltype(&nvmlShutdown)>("nvmlShutdown");
        const auto getDevice = resolve<decltype(&nvmlDeviceGetHandleByIndex_v2)>(
            "nvmlDeviceGetHandleByIndex_v2");
        if (!init || !close || !getDevice || init() != NVML_SUCCESS) return;
        shutdown = close;
        constexpr unsigned int firstDevice = 0;
        nvmlDevice_t handle{};
        if (getDevice(firstDevice, &handle) != NVML_SUCCESS || !handle) return;
        device = handle;
        power = resolve<decltype(power)>("nvmlDeviceGetPowerUsage");
        configuredLimit = resolve<decltype(configuredLimit)>("nvmlDeviceGetPowerManagementLimit");
        enforcedLimit = resolve<decltype(enforcedLimit)>("nvmlDeviceGetEnforcedPowerLimit");
#ifdef NVML_FI_DEV_POWER_CURRENT_LIMIT
        fields = resolve<decltype(fields)>("nvmlDeviceGetFieldValues");
#endif
        clock = resolve<decltype(clock)>("nvmlDeviceGetClockInfo");
        utilization = resolve<decltype(utilization)>("nvmlDeviceGetUtilizationRates");
        memory = resolve<decltype(memory)>("nvmlDeviceGetMemoryInfo");
#ifdef nvmlMemory_v2
        memoryV2 = resolve<decltype(memoryV2)>("nvmlDeviceGetMemoryInfo_v2");
#endif
        fan = resolve<decltype(fan)>("nvmlDeviceGetFanSpeed");
#ifdef nvmlTemperature_v1
        temperature = resolve<decltype(temperature)>("nvmlDeviceGetTemperatureV");
#endif
        legacyTemperature = resolve<LegacyTemperature>("nvmlDeviceGetTemperature");
#ifdef nvmlClocksEventReasonSwThermalSlowdown
        events = resolve<decltype(events)>("nvmlDeviceGetCurrentClocksEventReasons");
        supported = resolve<decltype(supported)>("nvmlDeviceGetSupportedClocksEventReasons");
#endif
        if (!events) events=resolve<decltype(events)>("nvmlDeviceGetCurrentClocksThrottleReasons");
        if (!supported) supported=resolve<decltype(supported)>("nvmlDeviceGetSupportedClocksThrottleReasons");
    }

    Library(const Library &) = delete;
    Library &operator=(const Library &) = delete;

    ~Library() {
        if (shutdown) shutdown();
    }

    static QString state(nvmlReturn_t rc) {
        switch (rc) {
        case NVML_SUCCESS: return u"valid"_s;
        case NVML_ERROR_NOT_SUPPORTED: return u"unsupported"_s;
        case NVML_ERROR_NO_PERMISSION:
        case NVML_ERROR_GPU_IS_LOST:
        case NVML_ERROR_DRIVER_NOT_LOADED:
        case NVML_ERROR_UNINITIALIZED: return u"unavailable"_s;
        default: return u"error"_s;
        }
    }

    // A missing field is local to the field. A broken connection invalidates
    // the entire sample, including values already read from the old handle.
    struct Reading {
        Library &lib;
        const Runtime &rt;
        QJsonObject &out,&states,&times;
        bool connected=true;
        qint64 oldestUs=0;
        static constexpr qint64 maxAgeUs=qint64(curve::maxAgeMs)*usPerMs;
        static constexpr double milliWattsPerWatt=1000.;
        // Corruption guards for laptop telemetry. These do not set limits.
        static constexpr unsigned maxMilliWatts=1'500'000;
        static constexpr unsigned maxGraphicsMHz=10'000;
        static constexpr unsigned fullPercent=100;
        static constexpr qint64 maxTemperatureC=150;

        struct Result { nvmlReturn_t rc; qint64 at; };
        qint64 mono() const {
            return std::chrono::duration_cast<std::chrono::microseconds>(
                rt.now().time_since_epoch()).count();
        }

        nvmlReturn_t observe(nvmlReturn_t rc) {
            if (rc==NVML_ERROR_GPU_IS_LOST || rc==NVML_ERROR_DRIVER_NOT_LOADED ||
                rc==NVML_ERROR_UNINITIALIZED) connected=false;
            return rc;
        }
        template<typename Fn,typename... Args>
        Result query(Fn &fn,Args... args) {
            const auto at=mono();
            if (!connected) return {NVML_ERROR_UNINITIALIZED,at};
            if (!fn) return {NVML_ERROR_NOT_SUPPORTED,at};
            const auto rc=observe(fn(lib.device,args...));
            // Retry transient errors, but do not probe unsupported APIs each tick.
            if (rc==NVML_ERROR_NOT_SUPPORTED) fn=nullptr;
            return {rc,at};
        }
        bool check(const QString &key,Result result) {
            times[key]=result.at;
            states[key]=state(result.rc);
            return result.rc==NVML_SUCCESS;
        }
        void number(const QString &key,Result result,double value,bool plausible) {
            if (!check(key,result)) return;
            if (plausible) out[key]=value;
            else states[key]=u"error"_s;
        }
        template<typename Fn>
        bool legacy(Fn &fn,Result result) {
            if (result.rc==NVML_ERROR_NOT_SUPPORTED) return true;
#if NVML_API_VERSION >= 12
            if (result.rc==NVML_ERROR_ARGUMENT_VERSION_MISMATCH) {
                fn=nullptr;
                return true;
            }
#else
            (void)fn;
#endif
            return false;
        }

#ifdef NVML_FI_DEV_POWER_CURRENT_LIMIT
        qint64 wall() const {
            return std::chrono::duration_cast<std::chrono::microseconds>(
                rt.wallNow().time_since_epoch()).count();
        }
        void powerFields() {
            // Retain the historical field ID 190 as-is. It can include external
            // limits, so it is not evidence of a user-configured setpoint.
            constexpr std::array ids{NVML_FI_DEV_POWER_CURRENT_LIMIT,NVML_FI_DEV_POWER_DEFAULT_LIMIT,
                                     NVML_FI_DEV_POWER_INSTANT
#ifdef NVML_FI_DEV_POWER_REQUESTED_LIMIT
                                     ,NVML_FI_DEV_POWER_REQUESTED_LIMIT
#endif
            };
            const std::array keys{u"gpu_limit_w"_s,u"gpu_default_limit_w"_s,u"gpu_instant_w"_s
#ifdef NVML_FI_DEV_POWER_REQUESTED_LIMIT
                                 ,u"gpu_requested_limit_w"_s
#endif
            };
            static_assert(ids.size()==keys.size());
            std::array<nvmlFieldValue_t,ids.size()> values{};
            for (size_t i=0;i<ids.size();++i) {
                values[i].fieldId=ids[i];
                values[i].scopeId=NVML_POWER_SCOPE_GPU;
            }
            // NVML timestamps use Unix microseconds. Bracket the query in
            // both clocks. Avoid assigning freshness across a clock step.
            const auto wallBefore=wall();
            const auto result=query(lib.fields,int(values.size()),values.data());
            const auto at=mono();
            const auto wallAfter=wall();
            constexpr qint64 clockToleranceUs=usPerMs;
            const bool coherent=wallAfter>=wallBefore && at>=result.at &&
                std::abs((wallAfter-wallBefore)-(at-result.at))<=clockToleranceUs;
            for (size_t i=0;i<ids.size();++i) {
                const auto &field=values[i];
                const auto &key=keys[i];
                const auto rc=result.rc==NVML_SUCCESS ? observe(field.nvmlReturn) : result.rc;
                if (!check(key,{rc,result.at})) continue;
                if (field.fieldId!=static_cast<unsigned>(ids[i]) || field.scopeId!=NVML_POWER_SCOPE_GPU ||
                    field.valueType!=NVML_VALUE_TYPE_UNSIGNED_INT || !field.value.uiVal ||
                    field.value.uiVal>maxMilliWatts || field.timestamp<=0 || field.timestamp>wallAfter) {
                    states[key]=u"error"_s;
                    continue;
                }
                const auto age=wallAfter-field.timestamp;
                if (!coherent || age>at) {
                    states[key]=u"stale"_s;
                    continue;
                }
                times[key]=at-age;
                if (age>maxAgeUs) states[key]=u"stale"_s;
                else {
                    oldestUs=std::min(oldestUs,at-age);
                    out[key]=field.value.uiVal/milliWattsPerWatt;
                }
            }
        }
#endif

        void limit(const QString &key,decltype(configuredLimit) &getter) {
            unsigned milliwatts{};
            const auto result=query(getter,&milliwatts);
            number(key,result,milliwatts/milliWattsPerWatt,
                   milliwatts>0 && milliwatts<=maxMilliWatts);
        }

        void graphicsMemory() {
            constexpr double bytesPerMiB=1024.*1024.;
            const auto totalKey=u"gpu_used_mib"_s;
            const auto allocated=u"gpu_allocated_mib"_s;
            const auto reserved=u"gpu_reserved_mib"_s;
#ifdef nvmlMemory_v2
            nvmlMemory_v2_t mem{};
            mem.version=nvmlMemory_v2;
            const auto result=query(lib.memoryV2,&mem);
            if (!legacy(lib.memoryV2,result)) {
                // v2 drivers have reported both allocated-only and inclusive
                // used bytes. Require one consistent accounting equation.
                const bool ok=mem.total>0 && mem.free<=mem.total;
                const auto occupied=ok ? mem.total-mem.free : 0;
                const bool sane=ok && mem.reserved<=occupied &&
                    (mem.used==occupied-mem.reserved || mem.used==occupied);
                number(totalKey,result,double(occupied)/bytesPerMiB,sane);
                number(allocated,result,sane ? double(occupied-mem.reserved)/bytesPerMiB : 0.,sane);
                number(reserved,result,double(mem.reserved)/bytesPerMiB,sane);
                return;
            }
#endif
            // Preserve the meaning of the historical field on both APIs.
            nvmlMemory_t old{};
            const auto fallback=query(lib.memory,&old);
            number(totalKey,fallback,double(old.used)/bytesPerMiB,
                   old.total>0 && old.used<=old.total && old.free<=old.total-old.used);
            check(allocated,{NVML_ERROR_NOT_SUPPORTED,fallback.at});
            check(reserved,{NVML_ERROR_NOT_SUPPORTED,fallback.at});
        }

        void gpuTemperature() {
            const auto key=u"gpu_c"_s;
#ifdef nvmlTemperature_v1
            nvmlTemperature_t temp{};
            temp.version=nvmlTemperature_v1;
            temp.sensorType=NVML_TEMPERATURE_GPU;
            const auto result=query(lib.temperature,&temp);
            if (!legacy(lib.temperature,result)) {
                number(key,result,temp.temperature,temp.temperature>0 && temp.temperature<=maxTemperatureC);
                return;
            }
#endif
            unsigned raw{};
            const auto old=query(lib.legacyTemperature,NVML_TEMPERATURE_GPU,&raw);
            number(key,old,raw,raw>0 && raw<=maxTemperatureC);
        }

        void reasons() {
            constexpr auto thermalBits=nvmlClocksThrottleReasonSwThermalSlowdown |
                                       nvmlClocksThrottleReasonHwThermalSlowdown;
            unsigned long long flags{},mask{};
            const auto rc=query(lib.events,&flags);
            const auto caps=query(lib.supported,&mask);
            const auto reason=[&](const QString &key,unsigned long long bits) {
                if (!check(key,rc)) return;
                // A set bit is direct evidence. A zero requires advertised support.
                if (flags & bits) out[key]=true;
                else if (caps.rc!=NVML_SUCCESS) states[key]=state(caps.rc);
                else if (mask & bits) out[key]=false;
                else states[key]=u"unsupported"_s;
            };
            reason(u"gpu_thermal"_s,thermalBits);
            reason(u"gpu_power_cap"_s,nvmlClocksThrottleReasonSwPowerCap);
            reason(u"gpu_power_brake"_s,nvmlClocksThrottleReasonHwPowerBrakeSlowdown);
        }

        bool collect() {
            if (!lib.device) return false;
            unsigned raw{};
            const auto powerReading=query(lib.power,&raw);
            oldestUs=powerReading.at;
            number(u"gpu_w"_s,powerReading,raw/milliWattsPerWatt,raw<=maxMilliWatts);
#ifdef NVML_FI_DEV_POWER_CURRENT_LIMIT
            powerFields();
#endif
            // Use the already-open handle and the same runtime-power guard.
            // A missing limit must never inherit another source's reading.
            limit(u"gpu_configured_limit_w"_s,lib.configuredLimit);
            limit(u"gpu_enforced_limit_w"_s,lib.enforcedLimit);
            const auto frequency=query(lib.clock,NVML_CLOCK_GRAPHICS,&raw);
            number(u"gpu_mhz"_s,frequency,raw,raw<=maxGraphicsMHz);
            const auto fanReading=query(lib.fan,&raw);
            // NVML permits fan percentages above 100 relative to the noise limit.
            number(u"gpu_fan_pct"_s,fanReading,raw,raw!=static_cast<unsigned>(NVML_VALUE_NOT_AVAILABLE));
            nvmlUtilization_t usage{};
            const auto load=query(lib.utilization,&usage);
            number(u"gpu_pct"_s,load,usage.gpu,usage.gpu<=fullPercent);
            graphicsMemory();
            reasons();
            gpuTemperature();
            // The controller can inspect raw samples before telemetry annotates
            // them. Do not forward data stalled behind a slow later query.
            const auto end=mono();
            if (end-oldestUs>maxAgeUs) {
                for (auto it=times.constBegin();it!=times.constEnd();++it) {
                    if (end-it.value().toInteger()<=maxAgeUs || states.value(it.key())!="valid") continue;
                    states[it.key()]=u"stale"_s;
                    out[it.key()]=QJsonValue::Null;
                }
            }
            return connected;
        }
    };
};
#else
struct Nvidia::Library {};
#endif

Nvidia::Nvidia(bool enabled)
    : Nvidia(enabled,{u"/sys"_s,u"libnvidia-ml.so.1"_s}) {}

Nvidia::Nvidia(bool enabled,Runtime runtime)
    : enabled_(enabled), runtime_(std::move(runtime)) {}

Nvidia::~Nvidia() = default;

void Nvidia::reconnectLater() {
    using namespace std::chrono_literals;
    constexpr auto firstRetry=1s, maxRetry=60s;
    lib_.reset();
    powerPaths_.clear();
    delay_=std::clamp(delay_*2,firstRetry,maxRetry);
    retryAt_=runtime_.now()+delay_;
}

void Nvidia::appendTo(QJsonObject &out) {
    QJsonObject states,times;
    const auto initial=enabled_ && nvmlAvailable ? u"unavailable"_s : u"unsupported"_s;
    const auto clear=[&] {
        times={};
        for (const auto &key : {u"gpu_c"_s, u"gpu_pct"_s, u"gpu_mhz"_s, u"gpu_w"_s,
                                u"gpu_thermal"_s, u"gpu_power_cap"_s, u"gpu_power_brake"_s,
                                u"gpu_used_mib"_s, u"gpu_allocated_mib"_s,u"gpu_reserved_mib"_s,
                                u"gpu_fan_pct"_s, u"gpu_limit_w"_s,
                                u"gpu_default_limit_w"_s,u"gpu_instant_w"_s,
                                u"gpu_configured_limit_w"_s,u"gpu_enforced_limit_w"_s,
                                u"gpu_requested_limit_w"_s}) {
            out.insert(key,QJsonValue::Null);
            states[key]=initial;
        }
    };
    clear();
#if __has_include(<nvml.h>)
    // Even nvmlInit or opening a handle can wake a suspended discrete GPU.
    if (enabled_ && (delay_.count()==0 || runtime_.now()>=retryAt_)) {
        if (powerPaths_.isEmpty()) powerPaths_=runtimePaths(runtime_.sysfsRoot);
        switch (runtimePower(powerPaths_)) {
        case Power::Sleeping:
            break;
        case Power::Unknown:
            reconnectLater();
            break;
        case Power::Awake:
            if (!lib_) lib_=std::make_unique<Library>(runtime_.library);
            if (Library::Reading{*lib_,runtime_,out,states,times}.collect()) delay_={};
            else {
                clear();
                reconnectLater();
            }
            break;
        }
    }
#endif
    out[u"_nvml_states"_s]=states;
    out[u"_nvml_times"_s]=times;
}

} // namespace ktc::detail
