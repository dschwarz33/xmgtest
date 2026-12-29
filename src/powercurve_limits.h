#pragma once
#include <chrono>

namespace ktc::curve::power_limits {
// Combined package and GPU draw in watts. Keep typical desktop load below the
// onset and reach the full increment near the observed 220 W gaming load.
inline constexpr double onsetW=100.0;
// Watts per additional percentage point, rounded up above the onset.
inline constexpr double wattsPerPoint=10.0;
// Maximum additional PWM percentage points before the ordinary 100 % clamp.
inline constexpr int maxPoints=12;
// Sanity bounds in watts, deliberately above individual XNE16A25 readings.
// Neither value sets a power limit on the device.
inline constexpr double plausibleCpuW=300.0,plausibleGpuW=400.0;
// At most two normal 500 ms control periods old, including any blocked STEP.
inline constexpr std::chrono::microseconds maxAge=std::chrono::seconds{1};
// Do not join power values more than one control period apart.
inline constexpr std::chrono::microseconds maxSkew=std::chrono::milliseconds{500};
// Reject tiny integration windows caused by an immediate resample.
inline constexpr std::chrono::microseconds minInterval=std::chrono::milliseconds{100};
// Version 3 encodes opt-in power assistance for either temperature grid.
inline constexpr int schema=3;
}
