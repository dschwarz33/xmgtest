#pragma once

namespace ktc::console::limits {
// Inclusive CPPC band in MHz, matching the stepped load analysis. A hit is
// an observation, never evidence of a particular throttling mechanism.
inline constexpr int nearLowMHz=550;
inline constexpr int nearHighMHz=650;
}
