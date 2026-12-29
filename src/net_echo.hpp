#pragma once

#include <QJsonObject>
#include <QString>
#include <memory>

namespace ktc::netdiag {
class EchoTransport;

// One owner (the network worker) serializes every call, including shutdown.
// No socket exists before start(). Only tick() may send an echo request.
// Supply current CLOCK_MONOTONIC times in microseconds, never sample indices.
class Echo final {
public:
    Echo();
    explicit Echo(std::unique_ptr<EchoTransport> transport);
    ~Echo();

    // Use only the confirmed numeric endpoints for this connection segment.
    // An empty endpoint disables that role. A second start while active is ignored.
    void start(const QString &gateway, const QString &reference, quint64 segment);
    void stop(qint64 nowUs);
    void tick(qint64 nowUs);
    [[nodiscard]] bool active() const;
    // Returns anonymous summaries, never addresses, socket IDs or wire data.
    [[nodiscard]] QJsonObject snapshot(qint64 nowUs) const;

private:
    struct State;
    std::unique_ptr<State> d;
};
}
