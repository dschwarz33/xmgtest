#pragma once
#include <QJsonObject>
#include <QString>

namespace ktc {
// Single-use admission check on the GUI thread. A positive result is permission
// to request the ordinary handoff, never confirmation of fan ownership.
class LoginCheck final {
public:
    void arm(qint64 bootMs);
    [[nodiscard]] bool push(const QJsonObject &sample,qint64 bootMs,qint64 monoUs);
    void cancel();
    [[nodiscard]] bool pending() const { return state_==State::Waiting; }
    [[nodiscard]] QString message() const { return message_; }
private:
    enum class State { Disabled, Waiting, Finished };
    State state_=State::Disabled;
    QString message_,bootId_,sessionId_;
    qint64 armedMs_=0,lastBootMs_=0,lastMonoUs_=0,lastSampleUs_=0,received_=0,confirmed_=0;
    bool refuse(const QString &reason);
};
}
