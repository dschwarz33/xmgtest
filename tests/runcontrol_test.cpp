// Qt-free so this exact scenario can also run under ThreadSanitizer.
#include "runcontrol.h"
#include "runview_limits.h"
#include <barrier>
#include <cassert>
#include <memory>
#include <thread>

int main() {
    using Run=ktc::runner::RunControl;
    using Request=Run::Request;
    using Phase=Run::Phase;
    using namespace ktc::runview_test;
    struct Trial {
        Run finish,shutdown;
        bool stoppedAtSeal=false,started=false,duplicate=false;
    };
    auto trials=std::make_unique<Trial[]>(iterations);
    std::barrier turn(contenders);
    std::jthread worker([&] {
        for (std::size_t i=0;i<iterations;++i) {
            auto &t=trials[i];
            assert(t.finish.begin());
            turn.arrive_and_wait();
            assert(t.finish.seal());
            t.stoppedAtSeal=t.finish.stop();
            t.started=t.shutdown.begin();
            turn.arrive_and_wait();
        }
    });
    std::jthread racer([&] {
        for (std::size_t i=0;i<iterations;++i) {
            turn.arrive_and_wait();
            trials[i].duplicate=trials[i].finish.request(Request::Cancel);
            turn.arrive_and_wait();
        }
    });
    for (std::size_t i=0;i<iterations;++i) {
        auto &t=trials[i];
        turn.arrive_and_wait();
        const bool accepted=t.finish.request(Request::Cancel);
        assert(t.shutdown.request(Request::Close));
        turn.arrive_and_wait();
        // No assumption about which thread the scheduler runs first.
        assert(!(accepted && t.duplicate));
        assert(t.stoppedAtSeal==(accepted || t.duplicate));
        assert(t.finish.phase()==Phase::Finishing && !t.finish.request(Request::Cancel) && !t.finish.begin());
        if (t.started) assert(t.shutdown.phase()==Phase::Cancelling && t.shutdown.stop());
        else assert(t.shutdown.phase()==Phase::Withdrawn && !t.shutdown.stop());
    }
}
