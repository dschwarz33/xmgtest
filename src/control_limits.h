#pragma once
#include <chrono>
#include <QtGlobal>

namespace ktc::control_limits {
// Local helper calls include authorization and profile readback.
inline constexpr auto localTimeout = std::chrono::seconds(15);
// BLE discovery, connection, GATT writes and verification have separate budgets.
inline constexpr auto radioTimeout = std::chrono::seconds(90);
// Number of CLI arguments in "set TARGET --apply" after removing "profile".
inline constexpr qsizetype profileSetSize = 3;
// The optional "--from PROFILE" adds two arguments before "--apply".
inline constexpr qsizetype guardedSetSize = profileSetSize + 2;
// Zero-based indices in a guarded "set TARGET --from CURRENT --apply".
inline constexpr qsizetype targetIndex = 1, fromOptionIndex = 2, fromValueIndex = 3;
// Limit a single D-Bus profile request, including any authorization.
inline constexpr auto profileRequestTimeout = std::chrono::milliseconds(2500);
// A profile read must leave most of the 500 ms fan update interval available.
inline constexpr auto fanProfileTimeout = std::chrono::milliseconds(150);
// Bound the verification loop after PowerProfiles accepted a change.
inline constexpr auto profileVerifyTimeout = std::chrono::seconds(3);
// Delay between verification reads while the service applies the change.
inline constexpr auto profilePollDelay = std::chrono::milliseconds(100);
}
