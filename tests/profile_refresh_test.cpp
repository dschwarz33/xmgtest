#include "profiles.hpp"
#include "telemetry.hpp"
#include <QCoreApplication>
#include <cassert>
#include <thread>

int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    ktc::ProfilePoll profile;
    const auto refresh=[&](const QString &expected) {
        const auto before=profile.sampledUs();
        const auto current=profile.value();
        profile.refresh();
        profile.poll(ktc::monotonicUs());
        assert(profile.sampledUs()==before && profile.value()==current);
        const auto deadline=ktc::monotonicUs()+2*ktc::usPerSecond;
        while (profile.sampledUs()==before && ktc::monotonicUs()<deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            profile.poll(ktc::monotonicUs());
        }
        assert(profile.sampledUs()>before && profile.value()==expected);
    };
    refresh("performance");
    refresh("performance");
    // A failed query is an ordered negative observation, even after success.
    refresh({});
    refresh("performance");
    profile.invalidate();
    assert(profile.value().isEmpty() && profile.sampledUs()==0);
}
