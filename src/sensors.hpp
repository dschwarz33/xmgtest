#pragma once

#include <QJsonObject>
#include <QString>
#include <memory>
#include <chrono>
#include <atomic>

namespace ktc {

// One-shot fan query. Does not initialize NVML or read CPU / SSD sensors.
[[nodiscard]] QJsonObject fanSnapshot(const QString &sysfsRoot);

// One owner and one sampling thread per instance. The first read seeds CPPC.
class Sensors final {
public:
    enum class Mode { Direct, Observe };
    Sensors();
    explicit Sensors(std::chrono::milliseconds interval, Mode mode=Mode::Direct);
    // Explicit sysfs root for offline fixtures. Never opens the live GPU.
    explicit Sensors(const QString &sysfsRoot);
    ~Sensors();

    Sensors(const Sensors &) = delete;
    Sensors &operator=(const Sensors &) = delete;

    void refreshHwmon();
    // Force a complete CPU policy read on the next sample boundary.
    void refreshPolicies();
    // Sparse samplers poll this while waiting for the next deadline.
    void prefetch(std::chrono::milliseconds untilNext);
    [[nodiscard]] QJsonObject read(bool controlling=false);
    // Observe mode only. Like read(), this belongs to the sampling thread.
    [[nodiscard]] QJsonObject readerHealth() const;
    // Only the benchmark sampler may spend part of its tick retrying a busy
    // hwmon read. The stop flag is borrowed for this synchronous call only.
    [[nodiscard]] QJsonObject readForBenchmark(const std::atomic_bool &stop);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace ktc
