#pragma once

#include <QString>
#include <atomic>
#include <memory>
#include <span>

namespace ktc {
// Single session. Keep stop alive until end(). prepare() initializes and parks
// the worker. Only start() permits a kernel launch. end() always joins it.
class GpuWork final {
public:
    enum class Mode { Fixed, Steps };
    explicit GpuWork(Mode mode=Mode::Fixed);
    ~GpuWork();
    GpuWork(const GpuWork &)=delete;
    GpuWork &operator=(const GpuWork &)=delete;
    [[nodiscard]] static bool built();
    [[nodiscard]] bool prepare();
    [[nodiscard]] bool start(const std::atomic_bool &stop,qint64 cutoffBootUs);
    void beat(qint64 bootUs);
    [[nodiscard]] bool active() const;
    // Called by the sampler after preparation. Notify a parked or running
    // worker without waiting for an already submitted batch to finish.
    void requestStop();
    void end();
    [[nodiscard]] bool failed() const;
    [[nodiscard]] QString error() const;
    [[nodiscard]] quint64 count() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Pure, independently testable parts of the launch policy and result check.
namespace gpu_detail {
constexpr qint64 maxDurationUs=30'000'000;
constexpr qint64 maxHeartbeatUs=1'500'000;
constexpr unsigned blocks=1024, threads=128, iterations=4096, fmasPerLoop=8;
constexpr quint64 operationsPerBatch=2ULL*blocks*threads*iterations*fmasPerLoop;
enum class Decision { Run, Stop, Fault };
[[nodiscard]] Decision check(qint64 now,qint64 heartbeat,qint64 cutoff,
                             GpuWork::Mode mode=GpuWork::Mode::Fixed);
[[nodiscard]] bool verified(std::span<const quint32> reports,quint32 tag);
}
} // namespace ktc
