#pragma once
#include <QtGlobal>
#include <chrono>

namespace ktc::comparison {
// The first complete design consists of four alternating AB/BA pairs.
inline constexpr int standardPairs=4;
// A single pair only checks the measurement and return path.
inline constexpr int smokePairs=1;
// Number of distinct profile selections in each matched pair.
inline constexpr int sides=2;
// Bound offline work to one four-pair series per supported workload.
inline constexpr int importRuns=standardPairs*sides*4;
// Maximum length of the setup note in UTF-16 code units.
inline constexpr int setupChars=160;
// A suspend or a large jump between clocks invalidates the comparison.
inline constexpr auto sleepTolerance=std::chrono::milliseconds(250);
// Permit one ordinary PPD refresh plus one second of acquisition jitter.
inline constexpr auto maxProfileAge=std::chrono::seconds(3);
// Percentage scale used for signed advantages relative to B.
inline constexpr double percent=100.0;
// At least one hundred individual frames are required for game P99.
inline constexpr qint64 minFrames=100;
// Upper bound per MangoHud import, matching frames.cpp.
inline constexpr qint64 maxFrames=2'000'000;
// One second is the upper bound on a gap between game telemetry samples.
inline constexpr qint64 maxGameGapMs=1000;
// Bound replay memory per imported benchmark, processed one run at a time.
inline constexpr qint64 importBytes=48LL*1024*1024;
}
