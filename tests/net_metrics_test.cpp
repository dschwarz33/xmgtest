#include "net_metrics.hpp"

#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

namespace {
using namespace ktc::netdiag;
constexpr Microseconds sec = 1'000'000;
constexpr Series local{10, Target::gateway};
constexpr Series remote{10, Target::reference};
constexpr Window current{local, 60 * sec, 60 * sec, 1500'000};
using Rows = std::vector<Attempt>;
unsigned count{};
void check(bool ok, const char* name) {
    if (!ok) throw std::runtime_error(name);
    std::cout << "PASS " << name << '\n';
    ++count;
}

Attempt echo(unsigned id, int rttMs, Series s = local) {
    Attempt a{s, id, id * sec, sec, Outcome::echo, {}};
    if (rttMs >= 0) a.firstReply = a.at + static_cast<Microseconds>(rttMs) * 1000;
    return a;
}
Metrics eval(const Rows& rows, Window w = current) {
    auto v = summarize(rows, w);
    if (!v) throw std::runtime_error("unexpected invalid input");
    return *v;
}

void passive() {
    Link a{1, 8, sec, {500, 120, 3, 0}, {5000, 72, 9, 3}};
    Link b{1, 8, sec + sec / 2, {1500, 124, 4, 0}, {5100, 77, 9, 5}};
    auto d = linkDelta(a, b, sec).value();
    check(d.rx.bytesPerSecond == 2000 && d.tx.bytesPerSecond == 200, "byte rates use actual time");
    check(d.rx.dropped == 1 && d.tx.errors == 2 && d.rx.errors == 0, "distinct drops, errors and zero");
    b.rx.bytes.reset();
    d = linkDelta(a, b, sec).value();
    check(!d.rx.bytesPerSecond && d.rx.packets == 4 && !d.rx.reset, "missing counters are unknown");
    b.tx.errors = 0;
    d = linkDelta(a, b, sec).value();
    check(d.tx.reset && !d.rx.packets && !d.tx.bytesPerSecond, "regression resets both directions");
    b.segment = 2;
    check(!linkDelta(a, b, sec), "no delta across reconnect or suspend");
    b.segment = a.segment;
    b.ifIndex = 9;
    check(!linkDelta(a, b, sec), "no delta across interfaces");
    b.ifIndex = a.ifIndex;
    check(!linkDelta(a, b, sec / 4) && !linkDelta(a, a, sec) && !linkDelta(b, a, sec),
          "stale, zero and reversed intervals rejected");
    a.rx.bytes = std::numeric_limits<std::uint64_t>::max() - 1;
    b.rx.bytes = std::numeric_limits<std::uint64_t>::max();
    b.tx.errors = 3;
    check(linkDelta(a, b, sec)->rx.bytesPerSecond == 2, "large counters subtracted before conversion");
}

void statistics() {
    auto m = eval({});
    check(!m.timeoutPercent && !m.medianMs && !m.meanAbsStepMs, "empty data is not a good connection");
    m = eval({echo(1, 0)});
    check(m.medianMs == 0 && m.timeoutPercent == 0 && !m.meanAbsStepMs, "zero RTT and one sample");
    m = eval({echo(1, 10), echo(2, 30), echo(3, 20), echo(4, 40)});
    check(m.medianMs == 25 && m.p95Ms == 40 && m.maxMs == 40, "even median, p95 and maximum");
    check(m.adjacentPairs == 3 && std::abs(m.meanAbsStepMs.value() - 50.0 / 3) < 1e-9,
          "RTT step is evaluated in time order");
    Rows many;
    for (int i = 1; i <= 20; ++i) many.push_back(echo(static_cast<unsigned>(i), 21 - i));
    m = eval(many);
    check(m.p95Ms == 19 && m.maxMs == 20 && m.medianMs == 10.5, "nearest-rank p95");
    m = eval({echo(1, -1), echo(2, -1)});
    check(!m.timeoutPercent && m.timedOut == 2 && !m.p95Ms, "silent target has no packet loss diagnosis");
    check(!m.echoLossPercent && m.unanswered()==2, "silence has a count but no loss percentage");
    m = eval({echo(1, 10), echo(2, -1), echo(3, 50), echo(4, 1500), echo(60, -1)});
    check(m.onTime == 2 && m.timedOut == 2 && m.late == 1 && m.pending == 1 &&
          m.decided() == 4 && m.timeoutPercent == 50, "deadline, late and pending denominator");
    check(m.unanswered()==1 && m.echoLossPercent==25, "late delivery and pending attempts do not count as loss");
    check(!m.meanAbsStepMs && m.medianMs == 30, "no jitter across missed echo");
    m = eval({echo(1, 1000), echo(2, 1001)});
    check(m.onTime == 1 && m.late == 1 && m.timedOut == 1, "exact deadline counts as on time");
    check(m.echoLossPercent==0 && m.unanswered()==0, "only late, still delivered");
    m = eval({echo(1, 5), echo(3, 20)});
    check(!m.meanAbsStepMs, "sequence gap breaks adjacency");
    auto sparse = echo(2, 70);
    sparse.sequence = 2;
    sparse.at += 4 * sec;
    *sparse.firstReply += 4 * sec;
    m = eval({echo(1, 5), sparse});
    check(!m.adjacentPairs, "time gap breaks adjacency");
    Rows faults{echo(1, 4), echo(2, -1), echo(3, -1), echo(4, -1), echo(5, -1), echo(6, 8)};
    faults[1].outcome = Outcome::timingUncertain;
    faults[2].outcome = Outcome::localError;
    faults[3].outcome = Outcome::cancelled;
    faults[4].outcome = Outcome::unreachable;
    m = eval(faults);
    check(m.uncertain == 1 && m.localErrors == 1 && m.cancelled == 1 && m.unreachable == 1 &&
          m.decided() == 2 && m.timeoutPercent == 0 && !m.adjacentPairs,
          "local stalls, errors, cancellations and explicit failures kept apart");
}

void replay() {
    Rows data{echo(0, 10), echo(1, 5), echo(1, 70, remote), echo(2, 500, {11, Target::gateway}),
              echo(2, 9), echo(61, 40)};
    auto m = eval(data);
    check(m.onTime == 2 && m.medianMs == 7 && m.meanAbsStepMs == 4, "series and window isolation");
    Window w = current;
    w.series = remote;
    check(eval(data, w).medianMs == 70, "separate reference target");
    w = current;
    w.now = 2 * sec + 1000;
    w.width = 2 * sec;
    m = eval(data, w);
    check(m.pending == 1 && m.onTime == 1 && m.medianMs == 5, "replay hides future response");
    const Rows late{echo(1, 1200)};
    w.now = 2 * sec;
    m = eval(late, w);
    check(m.timedOut == 1 && !m.late && !m.timeoutPercent, "missing at the deadline");
    w.now += 200000;
    m = eval(late, w);
    check(m.timedOut == 1 && m.late == 1 && m.timeoutPercent == 100 && !m.medianMs,
          "late evidence never adds a second attempt");
    check(!summarize(Rows{echo(1, 10), echo(1, 10)}, current), "duplicate record rejected");
    check(!summarize(Rows{echo(2, 8), echo(1, 4)}, current), "reversed record order rejected");
    Attempt bad = echo(2, 5);
    bad.firstReply = bad.at - 1;
    check(!summarize(Rows{bad}, current), "impossible reply time rejected");
    bad.firstReply.reset();
    bad.wait = 0;
    check(!summarize(Rows{bad}, current), "invalid timeout rejected");
    w.width = 0;
    check(!summarize(data, w), "empty time window rejected");
    const auto hi = std::numeric_limits<Microseconds>::max();
    w = Window{local, hi, sec, sec};
    auto last = echo(1, -1);
    last.at = hi - 1;
    check(eval({last}, w).pending == 1, "deadline arithmetic near clock limit");
}
} // namespace

int main() try {
    passive();
    statistics();
    replay();
    std::cout << count << " checks passed\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << "FAIL " << e.what() << '\n';
    return 1;
}
