#include "curve.hpp"
#include "powercurve_limits.h"
#include "fanlimits.h"
#include "telemetry.hpp"
#include "records.hpp"
#include "../driver/xne16a25.h"
#include "../driver/ktc_uapi.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace ktc::curve {
namespace {
constexpr int standardSchema=1, quietSchema=2, fields=4, maxConfigBytes=4096;
static_assert(quietTemperatures.back()==KTC_EC_FULL_C);
static_assert(temperatures.back()==quietTemperatures.back());
static_assert(temperatures.size()<=quietTemperatures.size());
constexpr int maxPlausibleC=130;
constexpr int invalid=-1;
constexpr auto configFile="/curves.json";
constexpr auto configError="Lüfterkurven fehlen oder die Datei ist ungültig.";
constexpr auto directoryError="Der private Konfigurationsordner ist nicht zugänglich.";
constexpr auto fileError="Die Datei der Lüfterkurven lässt sich nicht sicher öffnen.";
constexpr auto privateMode=S_IRUSR|S_IWUSR;
constexpr auto directoryMode=privateMode|S_IXUSR;
constexpr auto permissionMask=S_IRWXU|S_IRWXG|S_IRWXO;

bool validPoints(const Curve &curve,const Points &points) {
    const auto count=anchors(curve).size();
    if (!count || points[count-1]!=maxDuty) return false;
    for (size_t i=0;i<count;++i)
        if (points[i]<minimumAt(curve,i) || (i && points[i]<points[i-1])) return false;
    return std::all_of(points.begin()+count,points.end(),[](int pct){return pct==0;});
}

bool validTemperature(double celsius) {
    // Reject zero and out-of-range sensor values, including NaN.
    return celsius>0 && celsius<=maxPlausibleC;
}

// A raw input can be older than the row itself (prefetch, driver cache).
// UI previews receive presentation data instead and never authorize an ioctl.
bool feedbackOnTime(const QJsonObject &sample) {
    if (!sample.contains("_times")) return true;
    return fan_limits::RpmTimes::fromSample(sample).current(monotonicUs());
}
bool validFeedback(const QJsonObject &fans,const QString &key) {
    const int rpm=fans.value(key).toInt(invalid);
    return rpm>=minFeedbackRpm && rpm<=KTC_MAX_RPM;
}

int interpolate(std::span<const int> knots,const Points &points,double celsius) {
    if (celsius<=knots.front()) return points.front();
    for (size_t i=1; i<knots.size(); ++i) {
        if (celsius>knots[i]) continue;
        const double fraction=(celsius-knots[i-1])/(knots[i]-knots[i-1]);
        return static_cast<int>(std::ceil(std::lerp(double(points[i-1]),double(points[i]),fraction)));
    }
    return maxDuty;
}

Duty at(const Curve &curve,double celsius) {
    const auto knots=anchors(curve);
    return {interpolate(knots,curve.fan1,celsius),interpolate(knots,curve.fan2,celsius)};
}

// Match the EC safety steps immediately, even when a brief spike is filtered.
int quietFloorAt(double celsius) {
    return static_cast<int>(ktc_quiet_floor(static_cast<int>(celsius)));
}

QJsonArray encode(std::span<const int> points) {
    QJsonArray out;
    for (int point:points) out.append(point);
    return out;
}

bool decode(const QJsonValue &value,std::span<int> points) {
    const auto array=value.toArray();
    if (array.size()!=static_cast<qsizetype>(points.size())) return false;
    for (size_t i=0; i<points.size(); ++i)
        points[i]=array.at(static_cast<qsizetype>(i)).toInt(invalid);
    return true;
}

QString directory(bool create,QString &error) {
    error.clear();
    const auto base=QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
    if (base.isEmpty() || !QDir::isAbsolutePath(base)) {
        error=directoryError;
        return {};
    }
    const auto path=base+"/KeyTempControl";
    const auto encoded=QFile::encodeName(path);
    if (create && (!QDir().mkpath(base) ||
                   (::mkdir(encoded.constData(),directoryMode)!=0 && errno!=EEXIST))) {
        error=directoryError;
        return {};
    }
    struct stat info {};
    if (::lstat(encoded.constData(),&info)!=0) {
        if (create || errno!=ENOENT) error=directoryError;
        return {};
    }
    if (!S_ISDIR(info.st_mode) || info.st_uid!=::geteuid() || (info.st_mode&(S_IWGRP|S_IWOTH))) {
        error=directoryError;
        return {};
    }
    return path;
}

// Atomic replacements permit readers to hold an old but complete snapshot.
// Never follow a file symlink or block on a FIFO in the configuration path.
QByteArray readConfig(const QString &path,QString &error,bool replacing=false) {
    const int fd=::open(QFile::encodeName(path).constData(),O_RDONLY|O_CLOEXEC|O_NONBLOCK|O_NOFOLLOW);
    if (fd<0) {
        if (errno!=ENOENT) error=fileError;
        return {};
    }
    const auto closeFd=qScopeGuard([fd]{::close(fd);});
    struct stat info {};
    QFile file;
    if (::fstat(fd,&info)!=0 || !S_ISREG(info.st_mode) || info.st_uid!=::geteuid() ||
        (info.st_mode&permissionMask)!=privateMode || info.st_nlink>1 ||
        !file.open(fd,QIODevice::ReadOnly)) {
        error=fileError;
        return {};
    }
    const auto bytes=file.read(maxConfigBytes+1);
    if (file.error()!=QFileDevice::NoError) error=fileError;
    else if (!replacing && (bytes.isEmpty() || bytes.size()>maxConfigBytes)) error=configError;
    return bytes;
}
}

Curve gaming() {
    constexpr Points preset{60,70,82,94,100};
    return {preset,preset};
}
Curve early() {
    constexpr Points preset{70,84,94,100,100};
    return {preset,preset};
}
Curve quiet() {
    constexpr Points preset{30,30,35,40,50,65,80,95,100};
    return {preset,preset,Layout::Quiet};
}
std::span<const int> anchors(const Curve &curve) {
    switch (curve.layout) {
    case Layout::Standard: return temperatures;
    case Layout::Quiet: return quietTemperatures;
    }
    return {};
}
int minimumAt(const Curve &curve,std::size_t index) {
    const auto count=anchors(curve).size();
    if (index>=count || index+1==count) return maxDuty;
    return curve.layout==Layout::Quiet ? quietFloorAt(quietTemperatures[index]) : minDuty;
}
bool valid(const Curve &curve) {
    return validPoints(curve,curve.fan1) && validPoints(curve,curve.fan2);
}
std::optional<Duty> preview(const Curve &curve,double cpuC,double gpuC) {
    if (!valid(curve) || !validTemperature(cpuC) || !validTemperature(gpuC)) return {};
    return at(curve,std::max(cpuC,gpuC));
}
QJsonObject toJson(const Curve &curve) {
    if (!valid(curve)) return {};
    // Do not serialize padding. Version 1 is also hashed for login consent.
    const auto knots=anchors(curve);
    const auto schema=curve.layout==Layout::Quiet ? quietSchema : standardSchema;
    QJsonObject out{{"version",curve.predictive ? power_limits::schema : schema},
                    {"temperatures",encode(knots)},
                    {"fan1",encode(std::span(curve.fan1).first(knots.size()))},
                    {"fan2",encode(std::span(curve.fan2).first(knots.size()))}};
    if (curve.predictive) out["predictive"]=true;
    return out;
}
std::optional<Curve> fromJson(const QJsonObject &object) {
    Curve curve;
    const auto schema=object.value("version").toInt(invalid);
    if (schema==power_limits::schema) {
        if (object["predictive"]!=true) return {};
        curve.predictive=true;
        // The two grids are distinct. Validate the entire grid below.
        if (object["temperatures"].toArray().size()==qsizetype(quietTemperatures.size()))
            curve.layout=Layout::Quiet;
    } else if (schema==quietSchema) curve.layout=Layout::Quiet;
    else if (schema!=standardSchema) return {};
    const auto knots=anchors(curve);
    if (object.size()!=fields+int(curve.predictive) || object.value("temperatures").toArray()!=encode(knots) ||
        !decode(object.value("fan1"),std::span(curve.fan1).first(knots.size())) ||
        !decode(object.value("fan2"),std::span(curve.fan2).first(knots.size())) ||
        !valid(curve)) return {};
    return curve;
}
static std::optional<Curve> readCurve(QString &error) {
    const auto dir=directory(false,error);
    if (!error.isEmpty()) return {};
    if (dir.isEmpty()) return {};
    const auto bytes=readConfig(dir+configFile,error);
    if (!error.isEmpty()) return {};
    if (bytes.isNull()) return {};
    const auto result=fromJson(QJsonDocument::fromJson(bytes).object());
    if (!result) error=configError;
    return result;
}
std::optional<Curve> load(QString &error) {
    auto saved=readCurve(error);
    if (!saved && error.isEmpty()) return gaming();
    return saved;
}
std::optional<Curve> loadSaved(QString &error) {
    auto saved=readCurve(error);
    if (!saved && error.isEmpty()) error="Zuerst die Lüfterkurve speichern.";
    return saved;
}
bool save(const Curve &curve,QString &error) {
    if (!valid(curve)) {
        error=QString("Beide Lüfterkurven müssen die Mindestwerte einhalten, auf %1 % enden und dürfen nicht fallen.").arg(maxDuty);
        return false;
    }
    const auto dir=directory(true,error);
    if (dir.isEmpty()) return false;
    const int fd=::open(QFile::encodeName(dir).constData(),O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
    if (fd<0) {
        error=directoryError;
        return false;
    }
    const auto closeFd=qScopeGuard([fd]{::close(fd);});
    // Serialize writers without creating a lockfile. Identical saves never write.
    if (::flock(fd,LOCK_EX|LOCK_NB)!=0) {
        error="Die Lüfterkurven werden bereits gespeichert oder die Sperre ist nicht verfügbar.";
        return false;
    }
    const auto path=dir+configFile;
    const auto bytes=QJsonDocument(toJson(curve)).toJson(QJsonDocument::Compact);
    const auto previous=readConfig(path,error,true);
    if (!error.isEmpty()) return false;
    if (bytes==previous) return true;
    QTemporaryFile temp(dir+"/.curves-XXXXXX");
    // rename(2) publishes a single complete file on the same filesystem.
    if (!temp.open() || !temp.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner) ||
        temp.write(bytes)!=bytes.size() || !temp.flush() ||
        ::rename(QFile::encodeName(temp.fileName()).constData(),QFile::encodeName(path).constData())!=0) {
        error="Lüfterkurven konnten nicht atomar gespeichert werden.";
        return false;
    }
    temp.setAutoRemove(false);
    return true;
}

void Controller::reset() {
    assist={};
    state.reset();
    startupAckMs.reset();
    failure.clear();
}

bool Controller::acknowledge(std::optional<Duty> confirmed,qint64 nowMs,std::optional<int> quietEcC) {
    if (!failure.isEmpty()) return false;
    if (!state || nowMs<state->decayFromMs || nowMs-state->sampleMs>maxAgeMs) {
        failure="Die Bestätigung der Lüftervorgaben kam zu spät.";
        return false;
    }
    constexpr Duty full{maxDuty,maxDuty};
    const Duty requested{int(std::ceil(state->fan1)),int(std::ceil(state->fan2))};
    Duty expected=requested;
    if (quietEcC) {
        if (state->layout!=Layout::Quiet || !startupAckMs || *quietEcC<KTC_EC_MIN_C || *quietEcC>KTC_EC_MAX_C) {
            failure="Unerwartete Temperaturbestätigung des Lüftertreibers.";
            return false;
        }
        const int floor=quietFloorAt(*quietEcC);
        expected={std::max(requested.fan1,floor),std::max(requested.fan2,floor)};
    }
    if (!confirmed || (*confirmed!=full && (!startupAckMs || *confirmed!=expected))) {
        failure="Der Treiber hat die Lüftervorgaben nicht bestätigt.";
        return false;
    }
    // Seed from the actual start or a thermal override. Replacing a matching
    // rounded reply on each cycle would lose fractional steps and stall decay.
    if (!startupAckMs || *confirmed!=requested) {
        if (!startupAckMs) startupAckMs=nowMs;
        if (*confirmed==full || confirmed->fan1!=requested.fan1) state->fan1=confirmed->fan1;
        if (*confirmed==full || confirmed->fan2!=requested.fan2) state->fan2=confirmed->fan2;
        state->decayFromMs=nowMs;
    }
    return true;
}

std::optional<Duty> Controller::update(const Curve &curve,const QJsonObject &sample,qint64 nowMs,
                                       std::optional<PowerSample> power,qint64 nowUs) {
    if (!failure.isEmpty()) return {};
    const auto sampleMs=sample.value("elapsed_ms").toInteger(invalid);
    const double cpu=sample.value("cpu_c").toDouble(invalid);
    const double gpu=sample.value("gpu_c").toDouble(invalid);
    const auto rpm=sample.value("fans").toObject();
    if (sampleMs<0 || nowMs<sampleMs || nowMs-sampleMs>maxAgeMs ||
        (state && (sampleMs<=state->sampleMs || nowMs<=state->nowMs || nowMs<state->decayFromMs ||
                   sampleMs-state->sampleMs>maxAgeMs || nowMs-state->nowMs>maxAgeMs)))
        failure="Die Sensordaten sind zu alt oder in falscher Reihenfolge.";
    else if (!valid(curve)) failure="Die Lüfterkurve ist ungültig.";
    else if (!validTemperature(cpu)) failure="Die CPU-Temperatur fehlt oder ist ungültig.";
    else if (!validTemperature(gpu)) failure="Die GPU-Temperatur fehlt oder ist ungültig.";
    else if (!feedbackOnTime(sample)) failure="Die Lüfterrückmeldung ist zu alt.";
    else if (!validFeedback(rpm,KTC_DRIVER " fan1")) failure="Die Drehzahl von Lüfter 1 fehlt oder ist ungültig.";
    else if (!validFeedback(rpm,KTC_DRIVER " fan2")) failure="Die Drehzahl von Lüfter 2 fehlt oder ist ungültig.";
    if (!failure.isEmpty()) return {};

    const double hottest=std::max(cpu,gpu);
    const double raw=sample.value("gpu_thermal").toBool() ? temperatures.back() : hottest;
    double smoothed=raw;
    const bool smooth=curve.layout==Layout::Quiet && raw<quietImmediateC && state.has_value();
    if (smooth) {
        // Exact exponential weight for the actual sample interval. Bypass the
        // filter at higher temperatures, including a thermal GPU override.
        const auto dt=sampleMs-state->sampleMs;
        const double weight=-std::expm1(-double(dt)/quietSmoothingMs);
        smoothed=std::lerp(state->smoothedC,raw,weight);
    }
    const double held=state ? std::clamp(state->heldC,smoothed,smoothed+hysteresisC) : smoothed;
    auto requested=at(curve,held);
    if (smooth) {
        const auto floor=quietFloorAt(raw);
        requested.fan1=std::max(requested.fan1,floor);
        requested.fan2=std::max(requested.fan2,floor);
    }
    // Apply only to the current thermal target, never to the previous
    // actuator output. Preserve the independent release ramp and EC floors.
    if (curve.predictive) {
        const int extra=assist.update(power,nowUs);
        requested.fan1=std::min(maxDuty,requested.fan1+extra);
        requested.fan2=std::min(maxDuty,requested.fan2+extra);
    } else assist={};
    State next{sampleMs,nowMs,nowMs,smoothed,held,double(requested.fan1),double(requested.fan2),curve.layout};
    if (state) {
        qint64 decayMs=nowMs-state->decayFromMs;
        if (startupAckMs) {
            const auto sinceStart=nowMs-*startupAckMs;
            decayMs=std::clamp(sinceStart-startupHoldMs,qint64{0},decayMs);
        }
        const double step=decreasePerSecond*double(decayMs)/millisecondsPerSecond;
        next.fan1=std::max(next.fan1,state->fan1-step);
        next.fan2=std::max(next.fan2,state->fan2-step);
    }
    state=next;
    return Duty{static_cast<int>(std::ceil(next.fan1)),static_cast<int>(std::ceil(next.fan2))};
}
}
