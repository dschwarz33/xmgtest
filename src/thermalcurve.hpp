#pragma once

#include <QJsonObject>
#include <array>
#include <cstddef>

namespace ktc::thermal {
// Four equal time slices per phase retain the early and late response without
// making the number of readings or the sampling rate a statistical weight.
inline constexpr int binsPerPhase = 4;
// Load, Measure and Cooldown each contribute equally to the curve distance.
inline constexpr int binCount = 3 * binsPerPhase;
// First six benchmark channels, in the same order as the acquisition table.
enum class Signal { CpuC, GpuC, CpuW, GpuW, Fan1, Fan2, Count };
// Number of recorded time series, including the matching controls.
inline constexpr auto signalCount = static_cast<size_t>(Signal::Count);

// Absolute rounding allowance for regrouping time integrals in native units.
inline constexpr double roundoff = 1e-7;
// Phase number one in the stored three-phase curve is the measurement window.
inline constexpr int measureBegin = binsPerPhase;
inline constexpr int measureEnd = measureBegin + binsPerPhase;

class Curve final {
public:
    // All offsets are relative to the first row in microseconds.
    Curve(qint64 loadStart, qint64 measureStart, qint64 cooldownStart, qint64 end);
    // A change in power policy or missing controls disables the check,
    // without discarding temperatures useful for descriptive plots.
    void observe(const QJsonObject &row);
    void add(Signal signal, double value, qint64 from, qint64 to);
    // Omit incomplete channels. No interpolation across missing observations.
    [[nodiscard]] QJsonObject result() const;

private:
    QString epp;
    QJsonValue boost;
    bool verified = true;
    struct Bin {
        double integral = 0;
        qint64 duration = 0;
    };
    std::array<qint64,binCount+1> edges{};
    std::array<std::array<Bin,binCount>,signalCount> data{};
};

// Only called after the ordinary statistical comparison has succeeded.
[[nodiscard]] QJsonObject assess(const QJsonObject &request, const QJsonObject &comparison,
                                 const QJsonObject &degradedComparison);
} // namespace ktc::thermal
