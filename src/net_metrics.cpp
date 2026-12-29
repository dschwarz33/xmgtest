#include "net_metrics.hpp"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <vector>

namespace ktc::netdiag {
namespace {
// Express a dimensionless fraction as percent.
constexpr double percentScale = 100.0;
// In nearest-rank P95, omit the highest complete twentieth.
constexpr std::size_t upperTailDivisor = 20;
Counter diff(Counter a, Counter b, bool& reset) {
    if (!a || !b) return std::nullopt;
    if (*b < *a) {
        reset = true;
        return std::nullopt;
    }
    return *b - *a;
}

DirectionDelta changes(const Direction& a, const Direction& b, Microseconds dt) {
    DirectionDelta d;
    auto bytes = diff(a.bytes, b.bytes, d.reset);
    d.packets = diff(a.packets, b.packets, d.reset);
    d.dropped = diff(a.dropped, b.dropped, d.reset);
    d.errors = diff(a.errors, b.errors, d.reset);
    // Do not combine counters from both sides of a possible device reset.
    if (d.reset) return {std::nullopt, {}, {}, {}, true};
    if (bytes) d.bytesPerSecond = static_cast<double>(*bytes) /
        std::chrono::duration<double>(std::chrono::microseconds(dt)).count();
    return d;
}

double ms(Microseconds value) {
    return std::chrono::duration<double,std::milli>(std::chrono::microseconds(value)).count();
}
} // namespace

std::optional<LinkDelta> linkDelta(const Link& a, const Link& b, Microseconds maxGap) {
    if (!a.ifIndex || a.ifIndex != b.ifIndex || a.segment != b.segment ||
        a.at < 0 || b.at <= a.at || b.at - a.at > maxGap) return std::nullopt;
    const auto dt = b.at - a.at;
    auto rx = changes(a.rx, b.rx, dt);
    auto tx = changes(a.tx, b.tx, dt);
    if (rx.reset || tx.reset) {
        // A device-wide reset may be visible in only one direction.
        return LinkDelta{dt, {{}, {}, {}, {}, rx.reset}, {{}, {}, {}, {}, tx.reset}};
    }
    return LinkDelta{dt, rx, tx};
}

void Metrics::updateRates() {
    timeoutPercent.reset();
    echoLossPercent.reset();
    if (!decided() || (!onTime && !late) || late > timedOut) return;
    timeoutPercent = percentScale * static_cast<double>(timedOut) / static_cast<double>(decided());
    echoLossPercent = percentScale * static_cast<double>(unanswered()) / static_cast<double>(decided());
}

std::optional<Metrics> summarize(std::span<const Attempt> attempts, const Window& w) {
    if (w.now < 0 || w.width <= 0 || w.maxAdjacentGap <= 0) return std::nullopt;
    Metrics m;
    std::vector<double> rtts;
    double stepSum = 0;
    const Attempt* previous = nullptr;
    bool previousOk = false;
    for (const auto& a : attempts) {
        if (a.series != w.series || a.at > w.now) continue;
        if (a.at < 0) return std::nullopt;
        const auto age = w.now - a.at;
        if (age >= w.width) continue;
        if (previous && (a.at <= previous->at || a.sequence <= previous->sequence))
            return std::nullopt;
        const bool adjacent = previousOk && previous &&
            a.sequence - previous->sequence == 1 && a.at - previous->at <= w.maxAdjacentGap;
        previous = &a;
        previousOk = false;
        switch (a.outcome) {
        case Outcome::localError: ++m.localErrors; continue;
        case Outcome::timingUncertain: ++m.uncertain; continue;
        case Outcome::cancelled: ++m.cancelled; continue;
        case Outcome::unreachable: ++m.unreachable; continue;
        case Outcome::echo: break;
        default: return std::nullopt;
        }
        if (a.wait <= 0 || (a.firstReply && *a.firstReply < a.at)) return std::nullopt;
        if (!a.firstReply || *a.firstReply > w.now) {
            if (age >= a.wait) ++m.timedOut;
            else ++m.pending;
            continue;
        }
        const auto elapsed = *a.firstReply - a.at;
        if (elapsed > a.wait) {
            ++m.timedOut;
            ++m.late;
            continue;
        }
        const double rtt = ms(elapsed);
        if (adjacent) {
            ++m.adjacentPairs;
            stepSum += std::abs(rtt - rtts.back());
        }
        rtts.push_back(rtt);
        ++m.onTime;
        previousOk = true;
    }
    m.updateRates();
    if (rtts.empty()) return m;
    std::sort(rtts.begin(), rtts.end());
    const auto n = rtts.size();
    m.medianMs = (rtts[(n - 1) / 2] + rtts[n / 2]) / 2.0;
    // Nearest rank, ceil(0.95 * n) == n - floor(n / 20).
    m.p95Ms = rtts[n - n / upperTailDivisor - 1];
    m.maxMs = rtts.back();
    if (m.adjacentPairs) m.meanAbsStepMs = stepSum / static_cast<double>(m.adjacentPairs);
    return m;
}
} // namespace ktc::netdiag
