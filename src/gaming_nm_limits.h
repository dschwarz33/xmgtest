#pragma once

#include <chrono>
#include <QtGlobal>

namespace ktc::gaming::nm_limits {
// Bound one worker read including profile resolution, in milliseconds.
inline constexpr auto snapshotBudget=std::chrono::milliseconds(250);
// Limit a method acknowledgement. Association/DHCP run asynchronously in NM.
inline constexpr auto activationBudget=std::chrono::milliseconds(900);
// Reject stale commands after one missed one-second observation.
inline constexpr auto maxSnapshotAge=std::chrono::milliseconds(1500);
// Bound discovery on systems with many stored connections. Never select a partial match.
inline constexpr qsizetype maxProfiles=128;
// IEEE 802.11 address and SSID bounds, in bytes.
inline constexpr qsizetype addressBytes=6, maxSsidBytes=32;
// NM_ACTIVE_CONNECTION_STATE_ACTIVATED and NM_DEVICE_STATE_ACTIVATED.
inline constexpr quint32 activeState=2, deviceState=100;
// Settings and active object contracts on NetworkManager's system bus.
inline constexpr char settingsPath[]="/org/freedesktop/NetworkManager/Settings";
inline constexpr char settings[]="org.freedesktop.NetworkManager.Settings";
inline constexpr char profile[]="org.freedesktop.NetworkManager.Settings.Connection";
inline constexpr char active[]="org.freedesktop.NetworkManager.Connection.Active";
// Bound local display text to 128 UTF-16 code units, like application names.
inline constexpr qsizetype maxLabel=128;
// Backward-compatible default when the user has not selected an explicit UUID.
inline constexpr char gamingName[]="Gaming-WLAN";
inline constexpr char wifi[]="802-11-wireless";
}
