#pragma once

// CPUFreq reader adapted from the supplied XMG_Energie C++20 module.

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

namespace ktc::energy {

using CPUs = std::vector<unsigned>;
using Clock = std::chrono::steady_clock;
using KHz = std::uint64_t;

// A missing value never means 0 or false. error records the failed read or parse.
template<class T>
struct Reading {
    std::optional<T> value;
    std::error_code error;
};

struct Policy {
    unsigned id{};
    Reading<CPUs> onlineMembers;
    Reading<std::string> driver;
    Reading<std::string> governor;
    Reading<std::string> epp;
    Reading<bool> boost;
    Reading<KHz> minKHz;
    Reading<KHz> maxKHz;
    Reading<KHz> cpuInfoMaxKHz;
    Reading<std::string> availableGovernors;
    Clock::time_point capBegin;

};

enum class Coverage { unavailable, changed, partial, complete };

struct Snapshot {
    Clock::time_point begin;
    Clock::time_point end;
    // Oldest retained capability timestamp. Dynamic readings use begin.
    Clock::time_point fullBegin;
    Reading<CPUs> online;
    Reading<std::string> amdMode;
    Reading<bool> globalBoost;
    std::vector<Policy> policies;
    // Coverage applies only to the online CPU mapping, never to individual settings.
    Coverage coverage{Coverage::unavailable};
    std::error_code enumerationError;
};

// Synchronous and read-only. Call on a worker. The root is injectable for tests.
// Pass the last same-session snapshot only to reuse static capabilities. Stop,
// suspend and gaps invalidate the cache. Dynamic limits always come from sysfs.
[[nodiscard]] Snapshot sample(
    const std::filesystem::path& cpuRoot = "/sys/devices/system/cpu",
    const Snapshot* cached = nullptr);

struct CapChange {
    unsigned policyId;
    KHz previous;
    KHz current;
};

struct Comparison {
    bool sameTopology{};
    std::vector<unsigned> unknown;
    std::vector<CapChange> changes;

    [[nodiscard]] bool complete() const noexcept {
        return sameTopology && unknown.empty();
    }
};

// Feed consecutive observations from one boot/session. Reset on resume or a gap.
// A changed cap does not establish who wrote it or how fast the CPU ran.
[[nodiscard]] Comparison compareCaps(const Snapshot& before, const Snapshot& after);

} // namespace ktc::energy
