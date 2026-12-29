#pragma once

#include "fanlimits.h"
#include <atomic>
#include <cerrno>
#include <chrono>
#include <thread>

namespace ktc::detail::fan_read {
// Maximum time in microseconds to admit another CHECK. The first of two
// concurrent readers completed at 239 ms on the NEO. Allow 300 ms of
// scheduled pauses plus jitter, subject to the original receiver deadline.
inline constexpr std::chrono::microseconds checkBudget=std::chrono::milliseconds{315};
// Both tachometers share a shorter budget in microseconds. Keep over half
// the RPM freshness window available for I/O and the direct safety guard.
inline constexpr std::chrono::microseconds rpmBudget=std::chrono::milliseconds{225};
// Space retries in microseconds, below the runner's 25 ms cancellation tick.
inline constexpr std::chrono::microseconds pause=std::chrono::milliseconds{20};
static_assert(pause.count()>0 && pause<rpmBudget && rpmBudget*2<fan_limits::rpmWindow);
static_assert(pause<checkBudget && checkBudget<fan_limits::rpmWindow);

enum class Source { Check, Tachometers };

struct BootClock {
    qint64 now() const { return sample_clock::readUs(CLOCK_BOOTTIME); }
    void wait() const { std::this_thread::sleep_for(pause); }
};

// Local to one read-only CHECK or one pair of tachometers. Only a rejected
// system call may be retried. Never pass a controller's status.error here.
// The first attempt is unconditional. Its timestamps remain authoritative.
class ReadWindow {
public:
    ReadWindow(Source source,qint64 startUs,const std::atomic_bool *stop=nullptr)
        : startUs_(startUs),stop_(stop),budget_(source==Source::Check?checkBudget:rpmBudget) {}

    template<class Read,class Clock=BootClock>
    [[nodiscard]] auto run(Read read,Clock clock={}) {
        auto result=read();
        while (result==-EAGAIN && remaining_>0 && admitted(clock.now(),pause)) {
            --remaining_;
            clock.wait();
            if (!admitted(clock.now(),std::chrono::microseconds::zero())) break;
            result=read();
        }
        return result;
    }
private:
    bool admitted(qint64 nowUs,std::chrono::microseconds delay) const {
        return startUs_>0 && nowUs>=startUs_ && nowUs-startUs_<(budget_-delay).count() &&
               (!stop_ || !stop_->load(std::memory_order_relaxed));
    }
    const qint64 startUs_;
    const std::atomic_bool *const stop_;
    const std::chrono::microseconds budget_;
    // Also bound the number of attempts if the boot clock stops advancing.
    qint64 remaining_=budget_/pause;
};
}
