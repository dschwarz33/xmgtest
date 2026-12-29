#pragma once
#include "capture.hpp"
#include "sessiondeadline.hpp"
#include <QObject>
#include <atomic>
#include <functional>
namespace ktc {
// Only for diagnostic age. Fan admission and acknowledgements retain the acquisition start.
[[nodiscard]] qint64 completedBootMs(const QJsonObject &sample,qint64 startedBootMs);
// Both the GUI and the service reject samples that expired while asleep.
[[nodiscard]] qint64 sessionAgeMs(const QJsonObject &sample,qint64 recordedBootUs);
[[nodiscard]] inline bool sessionFresh(qint64 age) {return age>=0 && age<=maxIntervalMs;}
[[nodiscard]] QJsonObject sessionStatus(const QJsonObject &sample,qint64 age);
// Only local session methods. The client cannot supply a path or any hardware command.
class Marker final : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface","de.ktc.Diagnostics1")
public:
    std::function<bool(int,int)> request;
    // Checked on the receiver immediately before a console marker is committed.
    std::function<bool()> traceActive;
    std::function<QJsonObject()> current;
    std::function<QJsonObject()> capabilities;
    std::function<qint64()> snapshotAge;
    // The provider may refuse access during shutdown. No reference survives a method call.
    std::function<const IncidentRing *()> history;
    using AppHandler=std::function<QJsonObject(const QString &,const QString &)>;
    AppHandler application;
    // Only legacy methods may request the current incident with an empty ID.
    std::function<bool(const QString &)> retry;
    bool advertise();
    ~Marker() override;
public slots:
    Q_SCRIPTABLE bool MarkIncident(int before,int after);
    Q_SCRIPTABLE QString GetSnapshot() const;
    Q_SCRIPTABLE QString GetCapabilities() const;
    Q_SCRIPTABLE QString HistoryFor(const QString &session,const QString &version,const QString &requestId,
                                   int seconds,qlonglong endUs,qlonglong cursorUs,qlonglong issuedBootMs) const;
    Q_SCRIPTABLE QString AppActionFor(const QString &session,const QString &version,const QString &requestId,
                                     const QString &action,const QString &value,qlonglong issuedBootMs);
    Q_SCRIPTABLE bool RetryExport();
    Q_SCRIPTABLE bool MarkIncidentFor(const QString &session,int before,int after);
    Q_SCRIPTABLE bool RetryExportFor(const QString &session);
    Q_SCRIPTABLE bool RetryIncidentFor(const QString &session,const QString &incident);
private:
    [[nodiscard]] bool matches(const QString &session) const;
    bool registered_=false,handling_=false;
};
// The unique bus name pins the process. The session ID also protects against
// a recorder restart on the same D-Bus connection.
struct SessionTarget {
    QString owner,id;
    QString incident{};
    [[nodiscard]] bool valid() const {return owner.startsWith(':') && !id.isEmpty();}
};
struct SessionView {
    QJsonObject response;
    SessionTarget target;
    qint64 capabilitiesIssuedMs=-1;
};
[[nodiscard]] SessionView inspectSession();
[[nodiscard]] SessionView inspectSessionWithin(SessionDeadline deadline);
enum class HealthDetail { Self, System };
[[nodiscard]] SessionView inspectHealth(HealthDetail detail=HealthDetail::Self);
[[nodiscard]] QJsonObject fetchHistoryPage(const SessionTarget &target,int seconds,qint64 endUs,qint64 cursorUs,
                                           SessionDeadline deadline={});
[[nodiscard]] QJsonObject snapshotFor(const SessionTarget &target);
[[nodiscard]] QJsonObject appActionFor(const SessionTarget &target,const QString &action,const QString &value);
[[nodiscard]] QJsonObject consoleMarkFor(const SessionTarget &target,int before,int after);
[[nodiscard]] QJsonObject consoleRetryFor(const SessionTarget &target);
[[nodiscard]] QJsonObject markFor(const SessionTarget &target,int before,int after);
[[nodiscard]] QJsonObject retryFor(const SessionTarget &target);
QJsonObject sessionCommand(const QStringList &args);
QJsonObject markCommand(const QStringList &args);
QJsonObject watchCommand(QStringList args,const std::atomic_bool &stop);
QJsonObject analyze(const QString &name,const QStringList &args);
}
