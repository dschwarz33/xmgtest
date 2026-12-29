#pragma once
#include "powercurve.hpp"
#include <QJsonObject>
#include <QString>
#include <array>
#include <optional>
#include <span>

namespace ktc::curve {
inline constexpr std::array temperatures{45,60,70,78,85};
inline constexpr std::array quietTemperatures{40,50,55,60,65,70,75,80,85};
inline constexpr int minDuty=60, quietMinDuty=30, maxDuty=100;
inline constexpr int quietSmoothingMs=2000, quietImmediateC=60;
inline constexpr int maxAgeMs=1500, minFeedbackRpm=500;
inline constexpr qint64 startupHoldMs=1500;
inline constexpr double hysteresisC=3.0;
inline constexpr int decreasePerSecond=2;

enum class Layout { Standard, Quiet };
// Standard curves retain five active anchors and a canonical zero-filled tail.
using Points=std::array<int,quietTemperatures.size()>;
struct Curve {
    Points fan1{}, fan2{};
    Layout layout=Layout::Standard;
    bool predictive=false;
    bool operator==(const Curve &) const = default;
};
struct Duty {
    int fan1{}, fan2{};
    bool operator==(const Duty &) const = default;
};

[[nodiscard]] Curve gaming();
[[nodiscard]] Curve early();
[[nodiscard]] Curve quiet();
[[nodiscard]] std::span<const int> anchors(const Curve &curve);
[[nodiscard]] int minimumAt(const Curve &curve,std::size_t index);
[[nodiscard]] bool valid(const Curve &curve);
[[nodiscard]] std::optional<Duty> preview(const Curve &curve,double cpuC,double gpuC);
[[nodiscard]] QJsonObject toJson(const Curve &curve);
[[nodiscard]] std::optional<Curve> fromJson(const QJsonObject &object);
// load() returns the gaming preset when the file is absent. Invalid files
// return no configuration and a diagnostic. Neither operation enables control.
[[nodiscard]] std::optional<Curve> load(QString &error);
// Login authorization must never silently fall back to a preset.
[[nodiscard]] std::optional<Curve> loadSaved(QString &error);
[[nodiscard]] bool save(const Curve &curve,QString &error);

// Single owner, one update per new sample. nowMs and elapsed_ms must share
// a monotonic epoch. Failure requires release to firmware, followed by
// an explicit reset() only when the user starts a new control session.
// Optional power is from the previous completed tick. Its independent nowUs
// and field timestamps are CLOCK_MONOTONIC microseconds, not session time.
class Controller {
public:
    [[nodiscard]] std::optional<Duty> update(const Curve &curve,const QJsonObject &sample,qint64 nowMs,
                                              std::optional<PowerSample> power={},qint64 nowUs=-1);
    // Nominal increase before the 100 % cap and the existing slow release.
    [[nodiscard]] std::optional<int> powerExtra() const {return assist.extra();}
    // Use the verified owner reply, including the initial full-speed handoff.
    [[nodiscard]] bool acknowledge(std::optional<Duty> confirmed,qint64 nowMs,std::optional<int> quietEcC={});
    [[nodiscard]] QString error() const {return failure;}
    void reset();
private:
    struct State {
        qint64 sampleMs;
        qint64 nowMs;
        qint64 decayFromMs;
        double smoothedC;
        double heldC;
        double fan1;
        double fan2;
        Layout layout;
    };
    PowerAssist assist;
    std::optional<State> state;
    std::optional<qint64> startupAckMs;
    QString failure;
};
}
