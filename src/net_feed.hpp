#pragma once
#include <QJsonObject>
#include <QString>
#include <memory>
#include <QList>

namespace ktc::netdiag {
// The recorder owns one feed. Only the controller sees the private target preview.
// The bus, export, replay and readers receive the same anonymous sample.
struct Preview {
    QString gateway;
    quint64 epoch=0;
};
// Single-consumer, anonymous copy of the gateway results of an owned probe.
struct GatewayReply {
    qint64 bootMs = -1;
    double latencyMs = -1;
};
// Anonymous diagnostics for this ticket only. Counts exclude attempts that
// are pending, cancelled, locally rejected or impossible to classify.
struct GatewayWindow {
    qint64 sampledMs=-1; // CLOCK_BOOTTIME, negative before the first publication.
    int onTime=-1,decided=-1;
    double medianMs=-1,stepMs=-1;
};
struct GatewayBatch {
    bool owned = false;
    bool running = false;
    bool dropped = false;
    QList<GatewayReply> replies;
    GatewayWindow window{};
};
// Fresh, private metadata for the visible network page. No probe or scan is
// started by the getter. A changed route invalidates the previous ticket.
struct LocalLink {
    QString connection;
    quint64 epoch=0;
    bool wifi=false,gateway=false;
    qint64 lastScanMs=-1;
    // Already anonymized counters and radio information from this same poll.
    QJsonObject passive{};
};
class Feed final {
public:
    Feed();
    ~Feed();
    // Returns the accepted command ID, or zero on refusal. Never sends synchronously.
    [[nodiscard]] quint64 start(quint64 epoch,const QString &gateway,const QString &reference);
    [[nodiscard]] quint64 stop();
    // A gaming client can reserve an idle local probe, never take over an
    // existing test. A manual stop supersedes its ticket permanently.
    [[nodiscard]] LocalLink localLink() const;
    // A one-shot preview pins the exact observed route. An approved profile
    // follows the route on its confirmed connection at activation time.
    [[nodiscard]] quint64 startGateway(const QString &connection,quint64 expectedEpoch=0);
    [[nodiscard]] GatewayBatch takeGateway(quint64 ticket);
    void stopGateway(quint64 ticket);
    void shutdown();
    // Called in order by the sole recorder. Never waits for the observation worker.
    Preview append(QJsonObject &sample);
private:
    struct State;
    std::unique_ptr<State> d;
};
}
