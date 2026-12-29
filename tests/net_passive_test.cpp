#include "net_passive_detail.hpp"
#include <QJsonDocument>
#include <QJsonArray>
#include <cassert>
#include <linux/rtnetlink.h>
#include <linux/if.h>
#include <arpa/inet.h>

using namespace ktc::netdiag;
using namespace ktc::netdiag::passive;

namespace {
Frame wireless(qint64 stamp, std::uint64_t value) {
    Frame f;
    f.available = true;
    f.startedUs = stamp;
    Device dev;
    dev.type = Type::wifi;
    dev.name = "private-iface";
    dev.carrierChanges = 1;
    dev.counters = {0,3,stamp,{value,1,2,3},{value*2,2,3,4}};
    f.devices[3] = dev;
    f.ipv4 = Route{3,RT_TABLE_MAIN,10,"192.0.2.1","192.0.2.42"};
    f.radio = {"private-connection","private-ap",53,5600,130000};
    f.selected = primary(f);
    f.gateway = Route{3,RT_TABLE_MAIN,10,{},"192.0.2.42"};
    assert(f.selected == 3);
    return f;
}

bool has(const Observation &o, const QString &event) {
    return o.data["events"].toArray().contains(event);
}

template<class T>
QByteArray encode(const T &item) {
    return {reinterpret_cast<const char *>(&item),sizeof(T)};
}

void attribute(QByteArray &wire, unsigned type, const QByteArray &value) {
    rtattr a{static_cast<unsigned short>(RTA_LENGTH(value.size())),static_cast<unsigned short>(type)};
    wire += encode(a);
    wire += value;
    wire += QByteArray(RTA_ALIGN(a.rta_len) - a.rta_len,'\0');
}

void kernelPayloads() {
    // No contact with the real kernel or D-Bus service in these tests.
    assert(matchingSender(":1.111",{}));
    assert(matchingSender(":1.111",":1.111"));
    assert(!matchingSender(":1.111",":1.112"));

    Frame frame;
    ifinfomsg iface{};
    iface.ifi_index = 3;
    iface.ifi_flags = IFF_UP | IFF_RUNNING;
    auto wire = encode(iface);
    attribute(wire,IFLA_IFNAME,QByteArray("private-vpn\0",12));
    QByteArray linkInfo;
    attribute(linkInfo,IFLA_INFO_KIND,QByteArray("wireguard\0",10));
    attribute(wire,IFLA_LINKINFO,linkInfo);
    rtnl_link_stats64 counters{};
    counters.rx_bytes = 0x10'00000001ULL;
    counters.tx_errors = 23;
    attribute(wire,IFLA_STATS64,encode(counters));
    assert(!readLink(Bytes(wire).first(sizeof(iface)-1),frame,100));
    assert(!readLink(Bytes(wire).first(wire.size()-1),frame,100));
    assert(frame.devices.empty());
    assert(readLink(Bytes(wire),frame,100));
    assert(!readLink(Bytes(wire),frame,100));
    const auto &dev = frame.devices.at(3);
    assert(dev.type == Type::vpn && dev.counters.rx.bytes == counters.rx_bytes);
    assert(dev.counters.tx.errors == 23 && dev.counters.at == 100);

    rtmsg route{};
    route.rtm_family = AF_INET6;
    route.rtm_type = RTN_UNICAST;
    route.rtm_table = RT_TABLE_MAIN;
    auto data = encode(route);
    attribute(data,RTA_OIF,encode(3U));
    in6_addr local{};
    assert(::inet_pton(AF_INET6,"fe80::1",&local) == 1);
    attribute(data,RTA_GATEWAY,encode(local));
    assert(readRoute(Bytes(data),frame,nullptr));
    assert(frame.ipv6 && frame.ipv6->gateway == "fe80::1%3");
    frame.selected = primary(frame);
    assert(gatewayAddress(frame).isEmpty());
    Route lookup;
    assert(readRoute(Bytes(data),frame,&lookup) && lookup == frame.ipv6);
    assert(!readRoute(Bytes(data).first(data.size()-1),frame,nullptr));

    auto broken = encode(route);
    rtattr invalid{};
    broken += encode(invalid);
    assert(!readRoute(Bytes(broken),frame,nullptr));
    broken = encode(route);
    attribute(broken,RTA_OIF,encode(3U));
    attribute(broken,RTA_GATEWAY,QByteArray("x"));
    assert(!readRoute(Bytes(broken),frame,nullptr));
}

void counters() {
    History h;
    auto first = h.update(wireless(1000000,1000),false);
    assert(first.data["state"] == "valid" && !first.data.contains("rx_Bps"));
    assert(first.data["type"] == "wifi" && first.data["strength_pct"] == 53);
    assert(first.data["bitrate_mbps"] == 130 && first.data["frequency_mhz"] == 5600);
    assert(first.data["gateway_known"] == true && first.gateway == "192.0.2.1");
    const auto json = QJsonDocument(first.data).toJson();
    assert(!json.contains("private") && !json.contains("192.0.2."));
    auto f = wireless(2500000,4000);
    f.devices[3].counters.rx.errors = 8;
    f.devices[3].counters.tx.dropped = 4;
    const auto next = h.update(f,false);
    assert(next.identity == first.identity && next.data["connected_s"] == 1);
    assert(next.data["rx_Bps"] == 2000 && next.data["tx_Bps"] == 4000);
    assert(next.data["rx_errors"] == 5 && next.data["tx_drops"] == 1);
    auto rollback = h.update(wireless(3000000,9000),false);
    assert(has(rollback,"reset") && rollback.identity != first.identity);
    assert(!rollback.data.contains("tx_Bps") && !rollback.data.contains("rx_Bps"));
    auto resumed = h.update(wireless(4000000,9500),true);
    assert(has(resumed,"suspend") && resumed.identity != rollback.identity);
    assert(!resumed.data.contains("rx_Bps"));
    auto gap = h.update(wireless(7500000,10000),false);
    assert(has(gap,"reset") && !gap.data.contains("rx_Bps"));
    auto partial = wireless(8500000,11000);
    partial.radio.signalPct = 101;
    partial.radio.bitrateKbit.reset();
    partial.devices[3].counters.tx.bytes.reset();
    auto missing = h.update(partial,false);
    assert(!missing.data.contains("strength_pct") && !missing.data.contains("bitrate_mbps"));
    assert(!missing.data.contains("tx_Bps") && missing.data["rx_Bps"] == 1000);
}

void transitions() {
    History h;
    const auto initial = h.update(wireless(1000000,1000),false);
    auto moved = wireless(2000000,2000);
    moved.radio.ap = "private-other-ap";
    auto next = h.update(moved,false);
    assert(initial.identity != next.identity && has(next,"roam"));
    assert(!next.data.contains("rx_Bps"));
    Frame down;
    down.startedUs = 3000000;
    down.available = true;
    auto offline = h.update(down,false);
    assert(offline.identity.isEmpty() && offline.gateway.isEmpty());
    assert(offline.data["state"] == "offline" && has(offline,"disconnect"));
    auto repeat = h.update(down,false);
    assert(!has(repeat,"disconnect"));
    auto up = h.update(wireless(4000000,4000),false);
    assert(has(up,"connect") && !up.data.contains("rx_Bps"));
    auto replaced = wireless(5000000,5000);
    replaced.devices[3].carrierChanges = 3;
    auto reconnect = h.update(replaced,false);
    assert(has(reconnect,"link") && !reconnect.data.contains("rx_Bps"));
    auto failed = h.update({},false);
    assert(failed.identity.isEmpty() && !has(failed,"disconnect"));
    assert(failed.data["state"] == "unavailable");
    auto fresh = h.update(wireless(6000000,6000),false);
    assert(fresh.identity != up.identity && !fresh.data.contains("rx_Bps"));
}

void routes() {
    History h;
    auto f = wireless(1000000,1000);
    const auto first = h.update(f,false);
    f = wireless(2000000,2000);
    f.target = "2001:db8::2";
    f.reference = Route{3,RT_TABLE_MAIN,10,"fe80::1%3","2001:db8::1"};
    auto added = h.update(f,false);
    assert(!added.referenceRoute.isEmpty() && first.identity == added.identity);
    assert(added.data["reference_route"] == "gateway");
    f.startedUs += 1000000;
    f.devices[3].counters.at = f.startedUs;
    f.devices[7].type = Type::vpn;
    f.devices[7].counters = {0,7,f.startedUs,{100,1,0,0},{200,1,0,0}};
    f.reference = Route{7,100,1,{},{}};
    auto rerouted = h.update(f,false);
    assert(has(rerouted,"route") && rerouted.referenceRoute != added.referenceRoute);
    assert(rerouted.data["reference_route"] == "tunnel" && rerouted.data["vpn"] == true);
    assert(rerouted.data["type"] == "wifi" && !rerouted.data.contains("rx_Bps"));
    f.startedUs += 1000000;
    f.devices[7].counters.at = f.startedUs;
    f.ipv6 = f.reference;
    f.selected = primary(f);
    assert(f.selected == 7);
    auto tunnel = h.update(f,false);
    assert(tunnel.data["route6"] == "tunnel" && tunnel.data["type"] == "vpn");
    assert(!tunnel.identity.isEmpty() && tunnel.gateway.isEmpty());
    assert(!tunnel.data.contains("strength_pct") && !tunnel.data.contains("rx_Bps"));
    f.startedUs += 1000000;
    f.devices[3].counters.rx.bytes = 100000;
    f.devices[7].counters.at = f.startedUs;
    f.devices[7].counters.rx.bytes = 400;
    assert(h.update(f,false).data["rx_Bps"] == 300);
    f.startedUs += 1000000;
    f.reference.reset();
    auto missing = h.update(f,false);
    assert(missing.referenceRoute.isEmpty() && has(missing,"route"));
}
}

int main() {
    kernelPayloads();
    counters();
    transitions();
    routes();
}
