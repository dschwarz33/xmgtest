#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace ktc::netdiag {

// All timestamps use the same nonnegative monotonic clock, in microseconds.
using Microseconds = std::int64_t;
using Counter = std::optional<std::uint64_t>;

struct Direction {
    Counter bytes, packets, dropped, errors;
};

struct Link {
    std::uint64_t segment{}; // Unique for the current boot, interface and connection.
    unsigned ifIndex{};
    Microseconds at{};
    Direction rx, tx;
};

struct DirectionDelta {
    std::optional<double> bytesPerSecond;
    Counter packets, dropped, errors;
    bool reset{}; // A counter regressed in this direction.
};

struct LinkDelta {
    Microseconds elapsed{};
    DirectionDelta rx, tx;
};

[[nodiscard]] std::optional<LinkDelta> linkDelta(const Link& first, const Link& last,
                                                Microseconds maxGap);

enum class Target { gateway, reference };

struct Series {
    // Change segment on route, address, target, deadline, AP or session change.
    std::uint64_t segment{};
    Target target{};
    bool operator==(const Series&) const = default;
};

enum class Outcome {
    echo,            // Successfully sent. firstReply determines the on-time outcome.
    localError,      // E.g. no permission or send failed.
    timingUncertain, // Worker stall or unreliable receive timestamp.
    cancelled,       // Stop, suspend, route change or observation gap.
    unreachable      // Explicit error response, distinct from silence.
};

// Exactly one record per attempt, in send order within the series. Update the
// record with the first matched reply. Never append a second row for a duplicate.
struct Attempt {
    Series series{};
    std::uint64_t sequence{}; // Local 64-bit sequence, not the wire ID.
    Microseconds at{};        // Actual send time or time of the local event.
    Microseconds wait{};      // Deadline relative to at, only for echo.
    Outcome outcome{Outcome::echo};
    std::optional<Microseconds> firstReply;
};

struct Window {
    Series series;
    Microseconds now;
    Microseconds width;
    Microseconds maxAdjacentGap;
};

struct Metrics {
    std::size_t onTime{}, timedOut{}, pending{}, late{};
    std::size_t localErrors{}, uncertain{}, cancelled{}, unreachable{};
    std::size_t adjacentPairs{};
    std::optional<double> medianMs, p95Ms, maxMs, meanAbsStepMs;
    // Only echo attempts with a final outcome enter this denominator.
    // late is a subset of timedOut. No reply in the window leaves the rate unknown.
    std::optional<double> timeoutPercent;
    // A late reply is evidence of delivery. Only probes still unanswered
    // count towards observed echo loss, never towards application loss.
    std::optional<double> echoLossPercent;
    [[nodiscard]] std::size_t unanswered() const { return timedOut - late; }
    void updateRates();
    [[nodiscard]] std::size_t decided() const { return onTime + timedOut; }
};

// nullopt signals invalid input. A valid window with no data returns empty metrics.
// For replay, pass the outcomes known at the cursor, not future local decisions.
[[nodiscard]] std::optional<Metrics> summarize(std::span<const Attempt> attempts,
                                               const Window& window);

} // namespace ktc::netdiag
