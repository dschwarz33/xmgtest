#pragma once
#include "gaming_session.hpp"
#include <memory>

namespace ktc::gaming {
// A manual run lasts only for this process. Persist only automatic consent.
enum class Mode { Standard, Automatic, Manual };
// Approval is specific to a mode, optional executable, target and both actions.
struct Options {
    QString executable;
    bool probe=false,guard=false;
    Mode mode=Mode::Automatic;
    QUuid profile{};
    // Monitoring and scan control alone must never re-associate the radio.
    bool allowSwitch=false;
    bool operator==(const Options &) const=default;
};
struct Status {
    Phase phase=Phase::Waiting;
    bool game=false,owned=false,guardReady=false,probing=false;
    bool logError=false,finished=false,uncertain=false;
    qint64 updatedMs=-1;
    Metrics metrics;
    netdiag::GatewayWindow window;
    QList<Entry> events;
};

// Created only after opt-in by the local recorder. stop() only withdraws
// consent and wakes the worker. The GUI waits asynchronously for finished.
class Worker final {
public:
    Worker(Options options,std::shared_ptr<netdiag::Feed> feed);
    ~Worker();
    void stop();
    [[nodiscard]] Status status() const;
private:
    struct State;
    std::unique_ptr<State> d;
};
}
