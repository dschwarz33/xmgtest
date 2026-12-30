#pragma once
#include "gaming_nm.hpp"
#include "gaming_log.hpp"
#include "net_feed.hpp"
#include <chrono>
#include <optional>

namespace ktc::gaming {
// All deadlines use CLOCK_BOOTTIME in milliseconds, including time asleep.
namespace limits {
// Monitor the associated radio once per second while a game is detected.
inline constexpr auto heartbeat=std::chrono::milliseconds{1000};
// A NetworkManager request may need time for association and DHCP.
inline constexpr auto transition=std::chrono::milliseconds{20000};
// A bounded hand-back on application exit or after the user disables the mode.
inline constexpr auto drain=std::chrono::milliseconds{6000};
// Verify a pending transition without a busy loop.
inline constexpr auto recheck=std::chrono::milliseconds{250};
// Let the passive network feed observe a newly activated connection.
inline constexpr auto gatewayGrace=std::chrono::milliseconds{4000};
// Local gateway RTT threshold in ms, consistent with the two reference runs.
inline constexpr double spikeMs=20.0;
// An NM scan end and a router reply may be reported in either order.
inline constexpr auto nearby=heartbeat;
// Discard late measurements or a delayed process scan across suspend.
inline constexpr auto fresh=heartbeat*3;
}
enum class Phase { Waiting, Starting, Active, Returning, Blocked };
enum class Action { None, Switch, Restore };
struct Step {
    std::optional<Event> event;
    Action action=Action::None;
};

// One worker, one switch at most per game. After a conflict the user owns
// the link until the game exits or a new explicit consent starts a new session.
class Session final {
public:
    [[nodiscard]] Phase phase() const { return state_; }
    [[nodiscard]] bool pending() const { return state_==Phase::Starting || state_==Phase::Returning; }
    [[nodiscard]] bool owns() const { return owned_; }
    [[nodiscard]] const QString &original() const { return before_.profile; }
    [[nodiscard]] Step update(const Wifi &now,bool playing,qint64 bootMs);
    // Consume a request receipt, never treat it as a connected readback.
    [[nodiscard]] bool dispatched(QString path,qint64 bootMs);
    [[nodiscard]] Step block(Event reason);
private:
    Phase state_=Phase::Waiting;
    Wifi before_;
    QString expected_,previous_;
    bool owned_=false,retiring_=false;
    qint64 requestedMs_=-1;
};

struct Metrics {
    qint64 scans=0,spikes=0,nearby=0;
    qint64 lastScanMs=-1,lastReplyMs=-1;
    double latencyMs=-1;
    bool scanKnown=false;
};

// Capture boottime, not GUI delivery time. LastScan is an end timestamp,
// so temporal proximity must not be interpreted as a known scan duration.
class Timeline final {
public:
    [[nodiscard]] const Metrics &metrics() const { return metrics_; }
    void reset(qint64 bootMs,qint64 scanMs);
    [[nodiscard]] QList<Entry> observe(qint64 nowMs,qint64 utcMs,qint64 scanMs,
                                       const QList<netdiag::GatewayReply> &replies);
private:
    Metrics metrics_;
    struct Peak {qint64 at; int ms;};
    qint64 began_=-1;
    // Keep only fresh, unpaired peaks and recent scan ends for late observations.
    QList<Peak> pending_;
    QList<qint64> scans_;
};
}
