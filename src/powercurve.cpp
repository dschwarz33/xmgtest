#include "powercurve.hpp"
#include "powercurve_limits.h"
#include <algorithm>
#include <cmath>

namespace ktc::curve {
int PowerAssist::update(std::optional<PowerSample> sample,qint64 nowUs) {
    using namespace power_limits;
    points.reset();
    // A failed poll breaks the streak. Keep the last accepted timestamps
    // so a replay after a gap cannot become a new observation.
    const auto reject=[this] {previous.reset();return 0;};
    if (!sample) return reject();
    const auto &p=*sample;
    const auto fresh=[nowUs](qint64 stamp,qint64 last) {
        return stamp>last && stamp<=nowUs && nowUs-stamp<=maxAge.count();
    };
    if (!fresh(p.cpuUs,lastCpuUs) || !fresh(p.gpuUs,lastGpuUs) ||
        std::abs(p.cpuUs-p.gpuUs)>maxSkew.count() ||
        p.intervalUs<minInterval.count() || p.intervalUs>maxAge.count() || p.intervalUs>p.cpuUs ||
        !(p.cpuW>0 && p.cpuW<=plausibleCpuW && p.gpuW>0 && p.gpuW<=plausibleGpuW))
        return reject();

    const bool contiguous=previous && p.cpuUs-lastCpuUs<=maxAge.count() && p.gpuUs-lastGpuUs<=maxAge.count();
    const auto total=p.cpuW+p.gpuW;
    const auto sustained=contiguous ? std::min(*previous,total) : 0.0;
    previous=total;
    lastCpuUs=p.cpuUs;
    lastGpuUs=p.gpuUs;
    points=std::clamp(static_cast<int>(std::ceil((sustained-onsetW)/wattsPerPoint)),0,maxPoints);
    return *points;
}
}
