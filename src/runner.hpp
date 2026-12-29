#pragma once

#include "records.hpp"
#include <QJsonObject>
#include <QStringList>
#include <atomic>
#include <QLockFile>
#include <memory>
#include <functional>

namespace ktc {
// Synchronous worker entry point. The progress callback runs on its caller's
// thread. Keep stop alive until return. No hardware writes. Only PoE observation uses a private frame helper.
[[nodiscard]] QJsonObject runBenchmark(const QStringList &args, const std::atomic_bool &stop,
                                      const std::function<void(const QJsonObject &)> &progress={});
namespace runner {
// The comparison keeps the same exclusive lock across both legs and the
// final readback. An ordinary run acquires its own lock as before.
struct Trial {
    std::shared_ptr<const QLockFile> gate;
    std::function<QString(const QJsonObject &)> validate;
    QString setup,series;
};
[[nodiscard]] bool mainsOnline();
// The synchronous worker calls seal exactly once before committing to an
// outcome. The non-throwing callback serializes this with setting stop. When requested,
// transfer published rows for display without a second pass over the disk.
[[nodiscard]] QJsonObject runControlled(const QStringList &args, const std::atomic_bool &stop,
                                      const std::function<void(const QJsonObject &)> &progress,
                                      const std::function<void()> &seal,Samples *published=nullptr,
                                      const Trial *trial=nullptr);
// Upper limit in degrees Celsius for a manually entered air intake reading.
inline constexpr int maxIntakeC=50;
// Default GPU warm-up duration in seconds.
inline constexpr int gpuLoadSeconds=2;
// Default GPU measurement duration in seconds.
inline constexpr int gpuMeasureSeconds=6;
// Default combined CPU/GPU warm-up duration in seconds.
inline constexpr int combinedLoadSeconds=2;
// Default combined CPU/GPU measurement duration in seconds.
inline constexpr int combinedMeasureSeconds=6;
// Upper bound in seconds on the combined load, including warm-up.
inline constexpr int maxCombinedSeconds=12;
// GET can retain an error from a session that has already ended. The only
// way to clear that ambiguity here is a fresh, successful controller probe.
template<class Read>
QJsonObject boardForCheck(bool starting,Read read) {
    auto state=read(starting);
    if (!starting && state["probed"]==false && state["available"]==true &&
        state["mode"]=="mainboard" && state["owner"]==false && state["error"].toInt()<0) {
        auto fresh=read(true);
        if (fresh["probed"]!=true) return state;
        fresh["previous_error"]=state.value("error");
        return fresh;
    }
    return state;
}
// Recheck both raw RPM timestamps after board and AC I/O. nowUs is in
// the sample's monotonic epoch. Cached rows do not extend either deadline.
[[nodiscard]] bool feedbackReady(const QJsonObject &sample,qint64 nowUs);
// Fail-closed screening shared by live acquisition and offline tests.
[[nodiscard]] QString checkCpu(const QJsonObject &sample, const QJsonObject &board,
                               bool onMains, bool starting);
[[nodiscard]] QString checkGpu(const QJsonObject &sample, const QJsonObject &board,
                               bool onMains, bool starting);
[[nodiscard]] QString checkSteps(const QJsonObject &sample, const QJsonObject &board,
                                 bool onMains, bool starting);
[[nodiscard]] QString checkCombined(const QJsonObject &sample, const QJsonObject &board,
                                    bool onMains, bool starting);
}
} // namespace ktc
