#pragma once
#include <chrono>
#include <array>
#include <QString>
#include "oasis_limits.h"
#include "sensorlimits.h"
namespace ktc::oasis_panel {
using namespace std::chrono_literals;
// Separate local choices from device-specific Bluetooth consent.
inline constexpr auto draftKey="oasis/targets-v1";
inline constexpr auto linkKey="oasis/connect-v1";
// The selector contains the existing opaque binding ID, never a BLE address.
inline constexpr QLatin1StringView savedSelector{"saved:"};
// Upper bound for the four fields of a local draft in JSON bytes.
inline constexpr qsizetype maxDraftBytes=512;
// Batch continuous slider movement and text edits into one local save.
inline constexpr auto saveDelay=550ms;
// Retry a confirmed device sparingly. Back off to one attempt per five minutes.
inline constexpr std::array retryPeriods{15s,45s,120s,300s};
// Only an explicit manual startup may address a stationary pump at code 1.
// This code alone never establishes that the pump is physically at rest.
inline constexpr int initialFlowCode=1;
// Absolute maximum lifetime of a confirmed firmware/flow sample, including suspend.
inline constexpr auto validFor=60s;
// Limit unattended startup to the first minute, including suspend time.
inline constexpr auto startupWindow=60s;
// Query flow when no new curve targets have been needed during this interval.
inline constexpr auto monitorPeriod=20s;
// Three missed 500 ms monitor deliveries must prevent further curve writes.
inline constexpr auto sensorDeadline=oasis_limits::curveMaxAge;
// Two consecutive boot and monotonic clock readings tolerate ordinary scheduling jitter.
inline constexpr auto resumeGap=std::chrono::duration_cast<std::chrono::milliseconds>(sensor_limits::resumeGap);
// A GATT set consists of enable, pump and fan. Lighting only changes its own characteristic.
inline constexpr int coolingFrames=3,lightingFrames=1;
// The pump follows Enable and precedes the fan in lct::controls.
inline constexpr int pumpAcknowledged=2;
// Search window requested by the device picker, in seconds.
inline constexpr int scanSeconds=5;
// Maximum unsigned meter status returned by the LCT protocol, in one byte.
inline constexpr int maxCode=255;
// Position of the action and selected device within the guarded command payload.
inline constexpr int actionIndex=1,targetIndex=2;
// The two duty arguments and dispatch stamp follow the device selector.
inline constexpr int fanIndex=3,pumpIndex=4,stampIndex=5;
// LED settings are a mode identifier followed by three 8-bit components.
inline constexpr int modeIndex=3,redIndex=4,greenIndex=5,blueIndex=6;
// Ring geometry in logical pixels and degrees, excluding the label at the bottom.
inline constexpr int dialWidth=172,dialHeight=150,dialStart=220,dialSpan=260,dialTicks=41;
// Color picker presets in sRGB, matching the rest of the application palette.
inline constexpr std::array colors{"#5be5c2","#56bafa","#786af6","#d479f9","#fa7298","#ff9358","#ffce68","#f0f8ff"};
// Logical dimensions for the LED preview, drawn as a vector at the actual device scale.
inline constexpr int previewWidth=310,previewHeight=250;
// Leave space for the colour controls in the compact sidebar layout.
inline constexpr int minimumPreviewWidth=210;
}
