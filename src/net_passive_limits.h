#pragma once
#include <chrono>
#include <cstddef>
#include <cstdint>

namespace ktc::netdiag::passive {
// End-to-end worker budget for one read, including all NetworkManager requests.
inline constexpr auto pollBudget = std::chrono::milliseconds(90);
// Permit one missed 1 Hz sample, then establish a new counter baseline.
inline constexpr auto maxGap = std::chrono::milliseconds(2500);
// Number of bytes per netlink datagram. Larger or truncated dumps are rejected.
inline constexpr std::size_t datagramBytes = 64 * 1024;
// Bound work on hosts with large routing tables, in datagrams per request.
inline constexpr unsigned datagramLimit = 32;
// Bound the active links retained per dump. Only one default per family is kept.
inline constexpr std::size_t entryLimit = 256;
// NetworkManager device types, as defined in NMDeviceType.
inline constexpr unsigned ethernetDevice = 1, wifiDevice = 2;
// D-Bus NetworkManager.Wireless.Bitrate uses kbit/s. Display decimal Mbit/s.
inline constexpr double kbitPerMbit = 1000.0;
// Maximum NetworkManager.AccessPoint.Strength in percent, not dBm.
inline constexpr unsigned maxQualityPct = 100;
// Name of the existing read-only D-Bus provider. Never auto-start it.
inline constexpr char manager[] = "org.freedesktop.NetworkManager";
// Object path for device and provider lookups.
inline constexpr char managerPath[] = "/org/freedesktop/NetworkManager";
// Device metadata interface, used to check the active connection's identity.
inline constexpr char device[] = "org.freedesktop.NetworkManager.Device";
// Active radio parameters, distinct from the AP's advertised maximum capacity.
inline constexpr char wireless[] = "org.freedesktop.NetworkManager.Device.Wireless";
// Signals and frequency come from the associated AP, without requesting a scan.
inline constexpr char accessPoint[] = "org.freedesktop.NetworkManager.AccessPoint";
// Linux allocates 32-bit interface indices, represented as unsigned UAPI attributes.
inline constexpr std::uint32_t noLink = 0;
}
