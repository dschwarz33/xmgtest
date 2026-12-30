#pragma once

#include <QList>
#include <QString>
#include <QUuid>
#include <memory>
#include <stop_token>

namespace ktc::gaming {
// Private worker snapshot. These are opaque D-Bus names/paths, not labels
// or addresses. Do not copy them to logs, display data or settings.
struct Wifi {
    bool available=false, connected=false, eligible=false, gaming=false;
    QString owner, device, active, profile, target;
    qint64 lastScanMs=-1; // CLOCK_BOOTTIME, negative if unavailable.
    quint64 ticket=0; // Single-use observation within this Network worker.
};

// Names stay in the local picker. An empty UUID refers exclusively to the
// legacy, unique Gaming-WLAN profile. Never use a display name as an ID.
struct ProfileChoice {
    QUuid id;
    QString name;
    bool active=false;
    // Even the legacy picker alias has an exact UUID for new mode approvals.
    QUuid savedId{};
};

// Single-owner, worker-only API. Keep the same instance until hand-back.
// A successful command returns an ActiveConnection *request* path. Verify
// the active path, owner, profile and connected state using a later read().
class Network final {
public:
    explicit Network(QUuid selected={});
    // One bounded, read-only snapshot of saved profiles for the active AP.
    // No requests for wireless discovery. Never use this list to authorize.
    [[nodiscard]] static QList<ProfileChoice> choices();
    ~Network();
    Network(const Network &)=delete;
    Network &operator=(const Network &)=delete;
    [[nodiscard]] Wifi read();
    [[nodiscard]] QString activate(const Wifi &expected, bool restore,
                                   const QString &originalProfile, std::stop_token stop={});
private:
    struct State;
    std::unique_ptr<State> d;
};
}
