#pragma once

#include <atomic>
#include <chrono>
#include <mutex>

namespace ktc::runner {
// UI update interval in milliseconds for coalescing measurement samples.
inline constexpr auto progressPeriod=std::chrono::milliseconds(250);

// A single reservation, never reused. Only the GUI creates or releases a
// reservation. Worker entry, cancellation and finalization can race.
class RunControl final {
public:
    enum class Phase { Starting, Running, Cancelling, Withdrawn, Finishing };

    [[nodiscard]] Phase phase() const {
        std::lock_guard guard(lock_);
        return phase_;
    }
    [[nodiscard]] bool begin() {
        std::lock_guard guard(lock_);
        if (phase_!=Phase::Starting) return false;
        phase_=Phase::Running;
        return true;
    }
    // Closing may also withdraw work before the pool starts it. Ordinary
    // cancel commands are valid only after the worker has claimed the job.
    enum class Request { Cancel, Close };
    [[nodiscard]] bool request(Request action) {
        std::lock_guard guard(lock_);
        if (phase_==Phase::Starting && action==Request::Close) {
            phase_=Phase::Withdrawn;
            return true;
        }
        if (phase_!=Phase::Running) return false;
        stop_=true;
        phase_=Phase::Cancelling;
        return true;
    }
    // Seal before the last stop check. Either cancellation won and the
    // worker sees stop, or cancellation is rejected from here on.
    bool seal() {
        std::lock_guard guard(lock_);
        if (phase_==Phase::Finishing) return false;
        phase_=Phase::Finishing;
        return true;
    }
    [[nodiscard]] const std::atomic_bool &stop() const { return stop_; }

private:
    mutable std::mutex lock_;
    Phase phase_=Phase::Starting;
    std::atomic_bool stop_{false};
};
} // namespace ktc::runner
