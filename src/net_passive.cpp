#include "net_passive_detail.hpp"
#include "net_passive_limits.h"
#include <QJsonArray>
#include <limits>

namespace ktc::netdiag::passive {
namespace {
QString typeName(Type type) {
    switch (type) {
    case Type::ethernet: return "ethernet";
    case Type::wifi: return "wifi";
    case Type::vpn: return "vpn";
    case Type::other: return "other";
    }
    return "unknown";
}

QString path(const Frame &f, const std::optional<Route> &hop) {
    if (!hop) return "none";
    const auto it = f.devices.find(hop->index);
    if (it == f.devices.end()) return "unknown";
    if (it->second.type == Type::vpn) return "tunnel";
    return hop->gateway.isEmpty() ? "direct" : "gateway";
}

void direction(QJsonObject &out, const QString &key, const DirectionDelta &delta) {
    if (delta.bytesPerSecond) out[key + "_Bps"] = *delta.bytesPerSecond;
    // Keep integral deltas exact in Qt's signed JSON representation.
    if (delta.errors && *delta.errors <= std::numeric_limits<qint64>::max())
        out[key + "_errors"] = qint64(*delta.errors);
    if (delta.dropped && *delta.dropped <= std::numeric_limits<qint64>::max())
        out[key + "_drops"] = qint64(*delta.dropped);
}
}

unsigned primary(const Frame &f) {
    // Count only one logical egress. A tunnel default takes precedence over
    // its carrier. Never add the encrypted stream to the underlying traffic.
    if (path(f, f.ipv4) == "tunnel") return f.ipv4->index;
    if (path(f, f.ipv6) == "tunnel") return f.ipv6->index;
    if (f.ipv4 && f.devices.contains(f.ipv4->index)) return f.ipv4->index;
    if (f.ipv6 && f.devices.contains(f.ipv6->index)) return f.ipv6->index;
    if (f.reference && f.devices.contains(f.reference->index)) return f.reference->index;
    // No default route. A lone physical carrier can still be a local LAN.
    unsigned found = noLink;
    for (const auto &[index,dev] : f.devices) {
        if (dev.type != Type::wifi && dev.type != Type::ethernet) continue;
        if (found != noLink) return noLink;
        found = index;
    }
    return found;
}

QString gatewayAddress(const Frame &f) {
    if (!f.devices.contains(f.selected) || f.devices.at(f.selected).type == Type::vpn) return {};
    for (const auto *hop : {&f.ipv4, &f.ipv6})
        if (*hop && (*hop)->index == f.selected && !(*hop)->gateway.isEmpty())
            return (*hop)->gateway;
    return {};
}

Observation History::update(Frame current, bool reset) {
    using namespace std::chrono;
    Observation out;
    auto &data = out.data;
    QJsonArray events;
    data = {{"mono_us",current.startedUs}, {"source","rtnetlink"}, {"type","unknown"},
            {"gateway_known",false}, {"route4","unknown"}, {"route6","unknown"},
            {"reference_route","unknown"}};
    const bool hadLink = previous.available && previous.selected != noLink;
    if (reset) events.append("suspend");
    if (!current.available || current.startedUs < 0) {
        data["state"] = "unavailable";
        data["events"] = events;
        previous = {};
        return out;
    }
    data["route4"] = path(current,current.ipv4);
    data["route6"] = path(current,current.ipv6);
    data["reference_route"] = path(current,current.reference);
    if (current.selected == noLink || !current.devices.contains(current.selected)) {
        // Ambiguous multiple interfaces with no observable default are
        // distinct from an established absence of any usable link.
        const bool offline = current.devices.empty() && !current.ipv4 && !current.ipv6;
        if (hadLink && !reset && !current.devices.contains(previous.selected)) events.append("disconnect");
        data["state"] = offline ? "offline" : "unavailable";
        data["events"] = events;
        previous = offline ? std::move(current) : Frame{};
        return out;
    }

    auto &dev = current.devices.at(current.selected);
    const auto &radio = current.radio;
    data["state"] = "valid";
    data["type"] = typeName(dev.type);
    data["vpn"] = dev.type == Type::vpn || data["reference_route"] == "tunnel";
    if (current.gateway && current.gateway->index == current.selected && current.gateway->gateway.isEmpty())
        out.gateway = gatewayAddress(current);
    data["gateway_known"] = !out.gateway.isEmpty();
    if (!radio.connection.isEmpty()) data["source"] = "rtnetlink+NetworkManager";
    if (dev.type == Type::wifi && !radio.ap.isEmpty()) {
        out.wifiConnection = radio.connection;
        out.lastScanMs = radio.lastScanMs;
        if (radio.signalPct && *radio.signalPct <= maxQualityPct)
            data["strength_pct"] = qint64(*radio.signalPct);
        if (radio.frequencyMHz && *radio.frequencyMHz)
            data["frequency_mhz"] = qint64(*radio.frequencyMHz);
        if (radio.bitrateKbit && *radio.bitrateKbit)
            data["bitrate_mbps"] = *radio.bitrateKbit / kbitPerMbit;
    }

    const auto gap = duration_cast<microseconds>(maxGap).count();
    const bool expired = current.startedUs <= previous.startedUs ||
                         current.startedUs - previous.startedUs > gap;
    const bool sameTarget = previous.target == current.target;
    const bool changedReference = !sameTarget || previous.reference != current.reference;
    bool baseline = !hadLink || reset || expired;
    if (baseline) {
        sinceUs = current.startedUs;
        if (previous.available && !reset) events.append(hadLink ? "reset" : "connect");
    } else {
        const auto &old = previous.devices.at(previous.selected);
        if (previous.selected != current.selected || old.name != dev.name || old.type != dev.type ||
            old.carrierChanges != dev.carrierChanges) {
            events.append("link");
            sinceUs = current.startedUs;
            baseline = true;
        } else if (previous.radio.connection != radio.connection) {
            // A missing D-Bus provider is not evidence of a link failure.
            const bool confirmed = !previous.radio.connection.isEmpty() && !radio.connection.isEmpty();
            events.append(confirmed ? "link" : "reset");
            sinceUs = current.startedUs;
            baseline = true;
        } else if (previous.radio.ap != radio.ap) {
            const bool confirmed = !previous.radio.ap.isEmpty() && !radio.ap.isEmpty();
            events.append(confirmed ? "roam" : "reset");
            baseline = true;
        }
        if (previous.ipv4 != current.ipv4 || previous.ipv6 != current.ipv6 ||
            previous.gateway != current.gateway || (sameTarget && changedReference)) {
            events.append("route");
            baseline = true;
        }
        if (!baseline) {
            const auto delta = linkDelta(old.counters,dev.counters,gap);
            if (!delta || delta->rx.reset || delta->tx.reset) {
                events.append("reset");
                baseline = true;
            } else {
                data["interval_us"] = qint64(delta->elapsed);
                direction(data,"rx",delta->rx);
                direction(data,"tx",delta->tx);
            }
        }
    }
    if (baseline) ++generation;
    if (baseline || changedReference) ++referenceGeneration;
    out.identity = QString::number(generation);
    if (current.reference && current.devices.contains(current.reference->index))
        out.referenceRoute = QString::number(referenceGeneration);
    data["connected_s"] = qint64(duration_cast<seconds>(microseconds(current.startedUs - sinceUs)).count());
    data["events"] = events;
    // Retain no unused interface names or counters between polls.
    std::erase_if(current.devices,[&](const auto &entry) {return entry.first != current.selected;});
    previous = std::move(current);
    return out;
}
}

namespace ktc::netdiag {
struct Passive::State {
    passive::History history;
};
Passive::Passive() : d(std::make_unique<State>()) {}
Passive::~Passive() = default;

Observation Passive::poll(qint64 nowUs, bool reset, const QString &reference) {
    return d->history.update(passive::collect(nowUs, reference), reset);
}
}
