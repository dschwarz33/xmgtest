#pragma once
#include <QJsonObject>
#include <QString>
#include <memory>

namespace ktc::netdiag {

struct Observation {
    QJsonObject data;
    // Private live metadata. Never serialize or display opaque route keys.
    QString gateway;
    QString identity;
    QString referenceRoute;
    // Private NetworkManager owner + ActiveConnection path, for verified Wi-Fi only.
    QString wifiConnection;
    qint64 lastScanMs=-1;
};

class Passive final {
public:
    Passive();
    ~Passive();

    // One owner on the measurement worker. No probes, DNS or radio scans.
    // nowUs is CLOCK_MONOTONIC at poll entry. Reset on wake or session change.
    [[nodiscard]] Observation poll(qint64 nowUs, bool reset, const QString &reference);
private:
    struct State;
    std::unique_ptr<State> d;
};
}
