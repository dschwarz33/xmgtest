#pragma once
#include "powercurve.hpp"
#include "quality.hpp"
#include "telemetry.hpp"

namespace ktc::curve {
struct GpuPower {
    double watts;
    qint64 stampUs;
};

// Validate NVML provenance before Telemetry consumes the raw metadata. In
// particular, a generic row completion time cannot date a GPU observation.
[[nodiscard]] inline std::optional<GpuPower> rawGpuPower(const QJsonObject &row) {
    const auto value=row["gpu_w"];
    const auto stamp=row["_times"].toObject()["gpu_w"].toInteger();
    if (!value.isDouble() || stamp<=0 || row["_states"].toObject()["gpu_w"]!="valid") return {};
    return GpuPower{value.toDouble(),stamp};
}

// Called only after Telemetry::complete, which closes the package-energy
// interval AFTER the fan command. Keep only this pair for the following tick.
[[nodiscard]] inline std::optional<PowerSample> completedPower(const QJsonObject &row) {
    if (row["schema"].toInteger(-1)!=telemetrySchema || row.contains("skipped_intervals") ||
        !quality::usable(row,"cpu_w") || !quality::usable(row,"gpu_w")) return {};
    const auto metadata=row["quality"].toObject();
    const auto cpu=metadata["cpu_w"].toObject();
    const auto gpu=metadata["gpu_w"].toObject();
    if (cpu["source"]!="powercap" || gpu["source"]!="NVML") return {};
    return PowerSample{row["cpu_w"].toDouble(),row["gpu_w"].toDouble(),
                       cpu["mono_us"].toInteger(),gpu["mono_us"].toInteger(),
                       cpu["interval_us"].toInteger()};
}
}
