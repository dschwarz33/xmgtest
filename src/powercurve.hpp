#pragma once
#include <QtGlobal>
#include <optional>

namespace ktc::curve {
// Both timestamps and the CPU energy integration interval are in microseconds.
// Producers supply only verified readings from a single completed sampling cycle.
struct PowerSample {
    double cpuW,gpuW;
    qint64 cpuUs,gpuUs,intervalUs;
};

// Owned by a single Controller. No I/O, locks or allocations on a control tick.
class PowerAssist final {
public:
    [[nodiscard]] int update(std::optional<PowerSample> sample,qint64 nowUs);
    [[nodiscard]] std::optional<int> extra() const {return points;}
private:
    qint64 lastCpuUs=0,lastGpuUs=0;
    std::optional<double> previous;
    std::optional<int> points;
};
}
