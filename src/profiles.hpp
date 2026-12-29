#pragma once
#include "profile_limits.h"
#include <QJsonObject>
#include <QStringList>
#include <QDBusPendingCall>
#include <optional>
class QDBusConnection;
namespace ktc {
namespace ppd {
[[nodiscard]] QString owner(const QDBusConnection &bus);
[[nodiscard]] bool available(const QJsonObject &provider,const QString &name);
[[nodiscard]] QJsonObject request(const QString &source,const QString &owner,const QString &previous,
                                  const QString &target,const QString &id={});
[[nodiscard]] QJsonObject outcome(QJsonObject ticket,bool ok,const QString &profile,const QString &message);
}
// One sampler owns the poller. Never use cached values to authorize writes.
class ProfilePoll final {
public:
    void invalidate();
    void refresh();
    void poll(qint64 nowUs);
    const QString &value() const {return value_;}
    qint64 sampledUs() const {return sampledUs_;}
private:
    std::optional<QDBusPendingCall> pending_;
    QString value_;
    qint64 startedUs_=0,sampledUs_=0,dueUs_=0;
    bool discard_=false;
};

enum class ProfileRead { Standard, DuringFanControl };
QString currentProfile(ProfileRead mode=ProfileRead::Standard);
QJsonObject profiles(const QStringList &args);
}
