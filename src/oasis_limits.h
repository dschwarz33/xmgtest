#pragma once
#include <QtGlobal>
#include <chrono>
#include <limits>

namespace ktc::oasis_limits {
// CLI argument counts and zero-based positions after removing "ktc oasis".
inline constexpr int connectArgs=3, withLinkOptionArgs=4, argLinkOption=2;
inline constexpr int curveArgs=6, argSampleBootMs=4;
inline constexpr int ledArgs=7, argEffect=2, argRed=3, argGreen=4, argBlue=5;
// Longest decimal representation of an unsigned magnitude fitting a positive int.
inline constexpr int maxIntegerChars=std::numeric_limits<int>::digits10+1;
// LCT21001.ts writeRGB / writeRGBOff address the head LED only.
inline constexpr int headLedOpcode=0x1e;
// Uniwill RGB animation selector in byte 6, see the LCT BLE notes in docs/OASIS.md.
enum class LedMode { Static=0, Breathe=1, Colorful=2, BreatheColor=3 };
// Each primary colour occupies one unsigned byte on the wire.
inline constexpr int maxChannel=std::numeric_limits<quint8>::max();
// Limit each BlueZ request, including notification barriers and cleanup.
inline constexpr auto callTimeout=std::chrono::milliseconds(3500);
// Bluetooth connection establishment has a separate, longer budget.
inline constexpr auto connectTimeout=std::chrono::seconds(12);
// Maximum wait for service resolution after connecting to a device.
inline constexpr auto resolveTimeout=std::chrono::seconds(6);
// Space object-manager queries while waiting for the GATT channels.
inline constexpr auto retryInterval=std::chrono::milliseconds(150);
// Firmware GATT request and notification deadline, including suspend time.
inline constexpr auto firmwareTimeout=std::chrono::seconds(3);
// Flow GATT request and notification deadline, including suspend time.
inline constexpr auto meterTimeout=std::chrono::milliseconds(1800);
// Let the pump settle after applying new settings before querying flow.
inline constexpr auto flowSettle=std::chrono::milliseconds(1300);
// Delay between consecutive setting writes in the LCT sequence.
inline constexpr auto betweenFrames=std::chrono::milliseconds(100);
// Maximum age of an automatic command at handoff, including suspend time.
inline constexpr auto curveMaxAge=std::chrono::milliseconds(1500);
[[nodiscard]] inline constexpr bool freshCurve(qint64 sampleMs, qint64 nowMs) {
    return sampleMs > 0 && nowMs >= sampleMs && nowMs - sampleMs <= curveMaxAge.count();
}
// LCT UART firmware command sent as two ASCII bytes without a terminator.
inline constexpr char firmwareRequest[]="sw";
// Total bytes in the compact FE 32 05 SS EF reply observed on LCT22002 firmware 2.0.0.4.
inline constexpr int compactMeterBytes=5;
// Zero-based byte offset of the compact frame marker (05), distinct from legacy padding.
inline constexpr int compactMarkerIndex=2;
// Exact marker seen in both the Mk2 unsolicited update and its query reply.
inline constexpr unsigned char compactMarker=0x05;
}
