#pragma once

#include "records.hpp"

namespace ktc {
// Schema 1 used the end of the entire sample to weight powercap readings.
inline constexpr int legacyBenchmarkSchema = 1;
inline constexpr int benchmarkSchema = 2;
[[nodiscard]] constexpr bool supportedBenchmarkSchema(int version) {
    return version==legacyBenchmarkSchema || version==benchmarkSchema;
}

// One pass over a recorded run. Neither function talks to hardware or starts a workload.
[[nodiscard]] QJsonObject benchmark(const QJsonObject &protocol, const Samples &samples);
[[nodiscard]] QJsonObject compareRuns(const QJsonObject &request);
} // namespace ktc
