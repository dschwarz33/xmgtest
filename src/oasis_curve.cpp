#include "oasis_curve.hpp"
#include "oasis_protocol.hpp"
#include "quality.hpp"
#include "sensorlimits.h"
#include "telemetry.hpp"

#include <algorithm>
#include <cmath>

namespace ktc::oasis_curve {
namespace {
bool ordered(const Points &points,int floor) {
    return points.front()>=floor && points.back()==lct::maxDuty && std::ranges::is_sorted(points);
}

int interpolate(const Points &points,double celsius) {
    const auto &x=limits::temperatures;
    if (celsius<=x.front()) return points.front();
    for (std::size_t i=1;i<x.size();++i) {
        if (celsius>x[i]) continue;
        const double fraction=(celsius-x[i-1])/(x[i]-x[i-1]);
        return static_cast<int>(std::ceil(std::lerp(points[i-1],points[i],fraction)));
    }
    return points.back();
}

bool plausible(double celsius) {
    return celsius>0 && celsius<=limits::maximumSensorC;
}

struct Reading {
    double temperature;
    qint64 cpuUs,gpuUs;
};

std::optional<Reading> readTemperatures(const QJsonObject &sample,qint64 nowUs) {
    const auto rowUs=sample.value("mono_us").toInteger(-1);
    if (rowUs<=0 || nowUs<rowUs || nowUs-rowUs>curve::maxAgeMs*usPerMs) return {};
    const auto metadata=sample.value("quality").toObject();
    const auto freshStamp=[&](const QString &field)->qint64 {
        // Explicit metadata is mandatory even for legacy or malformed rows.
        const auto info=metadata.value(field).toObject();
        const auto stamp=info.value("mono_us").toInteger(-1);
        if (stamp<=0 || stamp>rowUs || !quality::usable(sample,field,(nowUs-rowUs)/usPerMs)) return -1;
        const auto cacheMs=info.value("cache_ms").toInteger();
        const auto capMs=info.value("max_age_ms").toInteger(curve::maxAgeMs);
        if (nowUs-stamp>(capMs-cacheMs)*usPerMs) return -1;
        return stamp;
    };
    const auto cpuUs=freshStamp(QStringLiteral("cpu_c"));
    const auto gpuUs=freshStamp(QStringLiteral("gpu_c"));
    const auto cpu=sample.value("cpu_c").toDouble();
    const auto gpu=sample.value("gpu_c").toDouble();
    if (cpuUs<=0 || gpuUs<=0 || !plausible(cpu) || !plausible(gpu)) return {};
    return Reading{std::max(cpu,gpu),cpuUs,gpuUs};
}

bool significant(int current,int previous) {
    return std::abs(current-previous)>=limits::deadband ||
           (current==lct::maxDuty && previous!=lct::maxDuty);
}
}

bool valid(const Curve &value) {
    return ordered(value.fan,lct::minFan) && ordered(value.pump,lct::minPump);
}

std::optional<Duty> preview(const Curve &value,double celsius) {
    if (!valid(value) || !plausible(celsius)) return {};
    return Duty{interpolate(value.fan,celsius),interpolate(value.pump,celsius)};
}

std::optional<double> hottest(const QJsonObject &sample,qint64 nowUs) {
    if (const auto reading=readTemperatures(sample,nowUs)) return reading->temperature;
    return {};
}

std::optional<Duty> Controller::update(const Curve &value,const QJsonObject &sample,qint64 nowUs,qint64 bootMs) {
    proposed_.reset();
    if (failure_) return {};
    // Any rejected row invalidates the run. Only a new explicit start can reset it.
    failure_=true;
    const auto reading=readTemperatures(sample,nowUs);
    if (!reading || bootMs<0 || !valid(value)) return {};
    const auto session=sample.value("session_id").toString();
    const auto boot=sample.value("boot_id").toString();
    const auto segment=sample.value("segment").toInteger(-1);
    const auto seq=sample.value("seq").toInteger(-1);
    const auto rowUs=sample.value("mono_us").toInteger();
    if (session.isEmpty() || boot.isEmpty() || segment<0 || seq<=0) return {};
    const auto hot=reading->temperature;
    State next{value,session,boot,segment,seq,rowUs,nowUs,bootMs,reading->cpuUs,reading->gpuUs,
               hot,hot,hot,0,0};
    if (state_) {
        const auto &last=*state_;
        if (last.curve!=value || last.session!=session || last.boot!=boot || last.segment!=segment ||
            seq<=last.seq || rowUs<=last.sampleUs || rowUs-last.sampleUs>curve::maxAgeMs*usPerMs ||
            reading->cpuUs<last.cpuUs || reading->gpuUs<last.gpuUs ||
            nowUs<last.nowUs || nowUs-last.nowUs>curve::maxAgeMs*usPerMs ||
            bootMs<last.bootMs || bootMs-last.bootMs>curve::maxAgeMs) return {};
        const auto gap=(bootMs-last.bootMs)*usPerMs-(nowUs-last.nowUs);
        if (std::abs(gap)>sensor_limits::resumeGap.count()) return {};
        next.previous=last.latest;
        // Median of three suppresses a single excursion. Full cooling bypasses
        // both filtering and the normal deadband, but never the BLE rate limit.
        const auto filtered=hot>=limits::temperatures.back() ? hot :
            std::clamp(hot,std::min(last.previous,last.latest),std::max(last.previous,last.latest));
        next.held=std::clamp(last.held,filtered,filtered+curve::hysteresisC);
    }
    const auto target=preview(value,next.held);
    if (!target) return {};
    next.fan=target->fan;
    next.pump=target->pump;
    if (state_) {
        const double decrease=curve::decreasePerSecond*double(rowUs-state_->sampleUs)/usPerSecond;
        next.fan=std::max(next.fan,state_->fan-decrease);
        next.pump=std::max(next.pump,state_->pump-decrease);
    }
    state_=std::move(next);
    failure_=false;
    const Duty candidate{static_cast<int>(std::ceil(state_->fan)),static_cast<int>(std::ceil(state_->pump))};
    if (last_ && (bootMs-sentMs_<limits::minimumPeriod.count() ||
                  (!significant(candidate.fan,last_->fan) && !significant(candidate.pump,last_->pump))))
        return {};
    proposed_=candidate;
    return proposed_;
}

void Controller::sent(Duty duty,qint64 bootMs) {
    if (!state_ || !proposed_ || *proposed_!=duty || bootMs!=state_->bootMs) {
        failure_=true;
        proposed_.reset();
        return;
    }
    last_=duty;
    sentMs_=bootMs;
    proposed_.reset();
}

void Controller::reset() {
    *this=Controller{};
}
}
