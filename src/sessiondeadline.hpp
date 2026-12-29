#pragma once
#include "sampleclock.hpp"
#include "sessionlimits.h"
#include <algorithm>

namespace ktc {
// A copy carries the original boot clock origin through lookup, handshake and pagination.
// The default applies only the per-method timeout used by single operations.
class SessionDeadline final {
public:
    SessionDeadline()=default;
    explicit SessionDeadline(std::chrono::milliseconds total)
        : startedMs_(sample_clock::bootMs()),totalMs_(std::max<qint64>(0,total.count())) {}

    [[nodiscard]] int timeoutMs(qint64 now=sample_clock::bootMs()) const {
        // The D-Bus API accepts integer milliseconds. Never pass its default timeout sentinel.
        constexpr auto cap=session_limits::methodTimeout.count();
        if (now<=0) return 0;
        if (totalMs_<0) return int(cap);
        if (startedMs_<=0 || now<startedMs_) return 0;
        const auto elapsed=now-startedMs_;
        return elapsed>=totalMs_ ? 0 : int(std::min<qint64>(cap,totalMs_-elapsed));
    }
private:
    qint64 startedMs_=0,totalMs_=-1;
};
}
