#pragma once
#include <QString>
#include <atomic>

namespace ktc::runner {
// Owned by the sampling thread. Both workers see the same external stop flag
// and absolute deadline. Only the CPU worker reads the launch barrier.
template<class Cpu, class Gpu>
class CombinedWork final {
    Cpu &cpu_;
    Gpu &gpu_;
    std::atomic_bool releaseCpu_{false};
    enum class State { New, Prepared, Running, Finished };
    State state_=State::New;
public:
    CombinedWork(Cpu &cpu,Gpu &gpu) : cpu_(cpu),gpu_(gpu) {}
    ~CombinedWork() { end(); }
    CombinedWork(const CombinedWork &)=delete;
    CombinedWork &operator=(const CombinedWork &)=delete;

    bool prepare() {
        if (state_!=State::New) return false;
        if (!cpu_.prepare() || !gpu_.prepare()) { end(); return false; }
        state_=State::Prepared;
        return true;
    }
    bool start(const std::atomic_bool &stop,qint64 cutoff) {
        if (state_!=State::Prepared) return false;
        if (stop || failed() || !cpu_.start(stop,cutoff,&releaseCpu_) ||
            stop || failed() || !gpu_.start(stop,cutoff) || stop || failed()) {
            end();
            return false;
        }
        state_=State::Running;
        releaseCpu_=true;
        return true;
    }
    void end() {
        if (state_==State::Finished) return;
        state_=State::Finished;
        // An internal abort does not set the caller's cancellation flag.
        // Disarm both workloads before either join can block the sampler.
        cpu_.requestStop();
        gpu_.requestStop();
        cpu_.end();
        gpu_.end();
    }
    void beat(qint64 stamp) {
        if (!active()) return;
        if (!failed()) gpu_.beat(stamp);
        if (!failed()) cpu_.beat(stamp);
        if (failed()) end();
    }
    bool active() const { return state_==State::Running; }
    bool failed() const { return gpu_.failed() || cpu_.failed(); }
    QString error() const { return gpu_.failed() ? gpu_.error() : cpu_.error(); }
    quint64 count() const { return gpu_.count(); }
    quint64 cpuCount() const { return cpu_.count(); }
};
} // namespace ktc::runner
