#pragma once
#include "net_limits.h"
#include "net_address.h"
#include "net_feed.hpp"
#include <optional>

namespace ktc::netdiag::detail {
// The mailbox mutex serializes the gate, all preview updates and reservations.
// A granted tick is already in flight. No subsequent tick may pass a stop.
class Gate final {
public:
    enum class Phase { Idle, Starting, Running, Stopping, Closed };
    struct Order {
        quint64 id=0,epoch=0;
        QString gateway,reference;
        qint64 requested=-1;
    };
    [[nodiscard]] Phase phase() const {return phase_;}
    [[nodiscard]] quint64 command() const {return id_;}
    void observe(Preview value,qint64 bootUs,QString connection={}) {
        connection_=std::move(connection);
        visible_=std::move(value);
        observed_=bootUs;
    }
    [[nodiscard]] quint64 start(quint64 epoch,const QString &gateway,const QString &reference,qint64 bootUs) {
        if (phase_!=Phase::Idle || !epoch || epoch!=visible_.epoch || gateway!=visible_.gateway ||
            (gateway.isEmpty() && reference.isEmpty()) || observed_<0 || bootUs<observed_ ||
            bootUs-observed_>limits::us(limits::lifetime) ||
            (!reference.isEmpty() && (!validReference(reference) ||
             (!gateway.isEmpty() && QHostAddress(gateway).isEqual(QHostAddress(reference))))))
            return 0;
        phase_=Phase::Starting;
        order_={++id_,epoch,gateway,reference,bootUs};
        return id_;
    }
    [[nodiscard]] quint64 reserveGateway(const QString &connection,qint64 bootUs) {
        if (connection.isEmpty() || connection!=connection_) return 0;
        const auto ticket=start(visible_.epoch,visible_.gateway,{},bootUs);
        if (ticket) { gatewayTicket_=ticket; expected_=connection; }
        return ticket;
    }
    [[nodiscard]] bool ownsGateway(quint64 ticket) const {
        return ticket && ticket==gatewayTicket_ && ticket==id_ &&
               (phase_==Phase::Starting || phase_==Phase::Running);
    }
    [[nodiscard]] bool connectionMatches() const {
        return !ownsGateway(id_) || expected_==connection_;
    }
    [[nodiscard]] quint64 stop() {
        if (phase_!=Phase::Starting && phase_!=Phase::Running) return 0;
        phase_=Phase::Stopping;
        order_={};
        return ++id_;
    }
    [[nodiscard]] std::optional<Order> pending() const {
        if (phase_!=Phase::Starting) return {};
        return order_;
    }
    // A fresh route read must confirm the exact preview after the user's consent.
    bool authorize(const Order &order,bool supported,qint64 bootUs) {
        if (phase_!=Phase::Starting || order.id!=id_) return false;
        order_={};
        const bool valid=supported && connectionMatches() && visible_.epoch==order.epoch && visible_.gateway==order.gateway &&
                         bootUs>=order.requested && bootUs-order.requested<=limits::us(limits::lifetime);
        phase_=valid?Phase::Running:Phase::Idle;
        return valid;
    }
    void finish(quint64 id) {
        if (id_==id && (phase_==Phase::Running || phase_==Phase::Stopping)) phase_=Phase::Idle;
    }
    void close() {
        phase_=Phase::Closed;
        order_={};
        visible_={};
    }
    [[nodiscard]] QString name() const {
        switch (phase_) {
        case Phase::Starting:return "starting";
        case Phase::Running:return "running";
        case Phase::Stopping:return "stopping";
        default:return "idle";
        }
    }
private:
    QString connection_,expected_;
    quint64 gatewayTicket_=0;
    Phase phase_=Phase::Idle;
    quint64 id_=0;
    Preview visible_;
    qint64 observed_=-1;
    Order order_;
};
}
