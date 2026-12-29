#pragma once
#include <chrono>
#include <QtGlobal>
namespace ktc::energy {
// Single shared timeout for provider, owner, and TuneD queries in worker snapshots.
inline constexpr auto busBudget=std::chrono::milliseconds(140);
// Retry lagging TuneD/cpufreq after a PowerProfiles change for this long.
inline constexpr auto settleTime=std::chrono::seconds(5);
// Extra queries are bounded by settleTime and coalesced across notifications.
inline constexpr auto settleStep=std::chrono::milliseconds(500);
// Age of a complete provider snapshot before it must be replaced.
inline constexpr auto maxProviderAge=std::chrono::seconds(12);
// Maximum retained control transitions per process, including pre-change data.
inline constexpr qsizetype requestCapacity=16;
// Upper bound for signals queued between two samples, with explicit overflow.
inline constexpr qsizetype signalCapacity=32;
// Reject oversized replies instead of misreporting an incomplete list of holds.
inline constexpr qsizetype maxItems=64;
// Character bound for strings exposed by other applications through PowerProfiles.
inline constexpr qsizetype maxText=256;
// Allow short bursts of PropertiesChanged signals to collapse into one read.
inline constexpr auto debounce=std::chrono::milliseconds(40);
// Cap the replay shortcut list; original samples remain in the recording.
inline constexpr qsizetype replayEntries=48;
// Compressed source bytes retained for the auxiliary energy replay view.
inline constexpr qsizetype replayBytes=3*1024*1024;
// Maximum visible policies on this notebook view, including CPU hotplug.
inline constexpr qsizetype visiblePolicies=256;
// Minimum usable column width, in pixels, before horizontal scrolling.
inline constexpr int columnWidth=112;
// Fixed precision for kHz displayed in MHz, including the fractional part.
inline constexpr int mhzPrecision=3;
// Convert CPUFreq's kHz to MHz.
inline constexpr double kHzPerMHz=1000.0;
// Bound details presented inline; all channels remain in the recording.
inline constexpr qsizetype inlineDetails=4;
}
