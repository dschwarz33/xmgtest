#pragma once
#include <QHostAddress>
#include <QString>
#include <arpa/inet.h>
#include <limits>

namespace ktc::netdiag {
// INET6_ADDRSTRLEN includes the trailing NUL, leaving room for '%' and a decimal scope.
inline constexpr int maxAddressChars=INET6_ADDRSTRLEN+std::numeric_limits<unsigned>::digits10+1;

// Bound the allowed first octet to exclude IANA 0/8 special-use addresses.
inline constexpr quint32 firstIPv4Target=0x01000000u;
// IANA 240/4 and higher IPv4 addresses are not ordinary unicast destinations.
inline constexpr quint32 reservedIPv4Start=0xf0000000u;

// A reference must be a single numeric unicast address. Names, abbreviated
// IPv4, IPv4-mapped IPv6 and ambiguous link-local destinations are refused.
// Callers separately handle the optional, empty input and route admission.
[[nodiscard]] inline bool validReference(const QString &value) {
    if (value.isEmpty() || value.size()>maxAddressChars || value.contains(QChar::Null)) return false;
    QHostAddress address;
    if (!address.setAddress(value) || address.isMulticast() || address.isBroadcast() ||
        address.isEqual(QHostAddress(QHostAddress::Any))) return false;
    if (address.protocol()==QAbstractSocket::IPv4Protocol) {
        return address.toString()==value && address.toIPv4Address()>=firstIPv4Target &&
               address.toIPv4Address()<reservedIPv4Start;
    }
    if (address.protocol()!=QAbstractSocket::IPv6Protocol) return false;
    bool mapped=false;
    (void)address.toIPv4Address(&mapped);
    if (mapped) return false;
    const auto split=value.indexOf('%');
    if (address.isLinkLocal()) {
        const auto zone=address.scopeId();
        bool valid=false;
        const auto index=zone.toUInt(&valid);
        if (split<0 || !valid || !index || zone!=QString::number(index) || value.mid(split+1)!=zone) return false;
    } else if (split>=0) return false;
    in6_addr parsed{};
    return ::inet_pton(AF_INET6,value.left(split).toLatin1().constData(),&parsed)==1;
}
}
