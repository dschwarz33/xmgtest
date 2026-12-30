#pragma once
#include "net_passive.hpp"
#include "net_metrics.hpp"
#include <QByteArray>
#include <map>
#include <span>

namespace ktc::netdiag::passive {

// Only the network worker sees these transient, potentially identifying fields.
enum class Type { other, ethernet, wifi, vpn };
struct Device {
    Type type = Type::other;
    QByteArray name;
    std::optional<unsigned> carrierChanges;
    Link counters;
};
struct Route {
    unsigned index{}, table{}, metric{};
    QString gateway, source;
    bool operator==(const Route &) const = default;
};
struct Radio {
    QString connection, ap;
    std::optional<unsigned> signalPct, frequencyMHz, bitrateKbit;
    qint64 lastScanMs=-1;
};
struct Frame {
    std::map<unsigned, Device> devices;
    std::optional<Route> ipv4, ipv6, reference, gateway;
    QString target;
    Radio radio;
    unsigned selected{};
    qint64 startedUs{};
    bool available{};
};

// Reducer accepts complete snapshots or an explicit unavailable sample.
// A failed read cannot turn into a synthetic disconnect or a zero-rate interval.
class History {
public:
    [[nodiscard]] Observation update(Frame current, bool reset);
private:
    Frame previous;
    qint64 sinceUs{};
    std::uint64_t generation{}, referenceGeneration{};
};

// The D-Bus method call is sent to a unique owner. Some Qt versions leave
// sender empty on synchronous replies. A nonempty sender must still match.
[[nodiscard]] inline bool matchingSender(const QString &destination, const QString &sender) {
    return !destination.startsWith(':') || sender.isEmpty() || sender == destination;
}

using Bytes = std::span<const char>;
// Decode one UAPI payload, never a raw packet. A malformed payload invalidates
// the complete snapshot. All views are consumed synchronously.
[[nodiscard]] bool readLink(Bytes bytes, Frame &f, qint64 linkUs);
[[nodiscard]] bool readRoute(Bytes bytes, Frame &f, Route *lookup);
[[nodiscard]] Frame collect(qint64 startedUs, const QString &reference);
[[nodiscard]] unsigned primary(const Frame &frame);
[[nodiscard]] QString gatewayAddress(const Frame &frame);

}
