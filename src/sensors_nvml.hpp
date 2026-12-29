#pragma once

#include <QJsonObject>
#include <QStringList>
#include <chrono>
#include <memory>

namespace ktc::detail {

// The versioned NVML ABI is optional, both at build time and at run time.
// Owned by a single sampler. Retry state and device handles are never shared.
class Nvidia final {
public:
    using Clock=std::chrono::steady_clock;
    using WallClock=std::chrono::system_clock;
    struct Runtime {
        QString sysfsRoot;
        QString library;
        Clock::time_point (*now)()=Clock::now;
        WallClock::time_point (*wallNow)()=WallClock::now;
    };
    explicit Nvidia(bool enabled);
    Nvidia(bool enabled,Runtime runtime);
    ~Nvidia();

    Nvidia(const Nvidia &) = delete;
    Nvidia &operator=(const Nvidia &) = delete;

    // _nvml_times maps each queried field to its own monotonic microseconds.
    void appendTo(QJsonObject &out);

private:
    struct Library;
    void reconnectLater();

    bool enabled_;
    Runtime runtime_;
    QStringList powerPaths_;
    std::unique_ptr<Library> lib_;
    Clock::time_point retryAt_{};
    std::chrono::seconds delay_{};
};

} // namespace ktc::detail
