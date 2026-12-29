#pragma once
#include "records.hpp"
#include "curve.hpp"
#include "fanlimits.h"
#include "autostart.hpp"
#include <condition_variable>
#include <mutex>
#include <optional>
#include <memory>
class QLockFile;
#include <QThread>
#include <QWidget>
#include <atomic>
#include <deque>
namespace ktc {
class Monitor final : public QThread {
    Q_OBJECT
public:
    using QThread::QThread;
    std::atomic_bool deliveryPending{false};
    std::atomic_bool refresh{false};
    std::atomic_bool checkingLogin{false};
    // Selects only the existing NVML response budget. No driver ownership or payload is shared.
    std::atomic_bool externalCooling{false};
    enum class Origin { Manual, Login };
    // GUI liveness is distinct from the original acquisition time of each
    // sensor. An already expired delivery cannot acknowledge a live GUI.
    void acknowledgeSample(qint64 sampledBootMs);
    // Only accepted tokens receive a reply. A request for firmware while
    // START is pending withdraws that START, even before a lease exists.
    [[nodiscard]] bool selectControl(bool enable,const curve::Curve &settings,quint64 token,qint64 requestedBootMs,
                                     Origin origin=Origin::Manual,LoginPermit permit={});
    void withdrawLogin();
    [[nodiscard]] std::shared_ptr<const QLockFile> pinCooling(quint64 owner);
    // Update a running session at the next sampling boundary. Changing the
    // driver layout requires a separate, explicitly authorized handoff.
    [[nodiscard]] bool overlay(quint64 owner,quint64 rule,const std::optional<curve::Curve> &settings);
    // Read only after the monitor has joined.
    [[nodiscard]] QString shutdownError() const {
        std::scoped_lock guard(controlLock);
        return finalError;
    }
signals:
    void sample(QJsonObject data,qint64 sampledBootMs);
    void cooling(QJsonObject capabilities);
    void curveConfirmed(quint64 owner,quint64 rule,quint64 restored);
    void backend(bool available,bool active,QString message,bool boardConfirmed,bool quietSupported,quint64 reply,
                 qint64 observedBootMs);
private:
    enum class Phase { Ready, Starting, Sent, Running, Stopping, Verifying, Closed };
    struct Request {
        bool enable;
        curve::Curve settings;
        quint64 token;
        qint64 requestedAtMs;
        Origin origin;
        LoginPermit permit;
        bool withdrawn=false;
        quint64 withdrawal=0;
    };
    // The worker copies the current command but keeps its reservation until
    // the confirmed result. No driver calls or notifications under this lock.
    std::atomic<qint64> guiAckMs{-1};
    std::condition_variable commandReady;
    mutable std::mutex controlLock;
    Phase phase=Phase::Ready;
    std::optional<Request> requested;
    quint64 lastToken=0;
    // Protected by controlLock. No overlay survives the owning START token.
    struct Overlay {
        quint64 rule;
        curve::Curve settings;
    };
    curve::Curve baseline{};
    std::optional<Overlay> temporary;
    quint64 restoreRule=0;
    std::weak_ptr<const QLockFile> runningGate;
    bool loginBlocked=false;
    QString finalError="Kein Abschluss der Überwachung bestätigt.";
    void requestGuiAck(quint64 token);
    [[nodiscard]] bool stopPending();
    [[nodiscard]] bool advanceStart(const Request &request,Phase expected,Phase next,
                                    const QJsonObject &status,qint64 sampledBootMs,fan_limits::RpmTimes rpm);
    void run() override;
};
class Graph final : public QWidget {
public:
    explicit Graph(QWidget *parent);
    void push(const QJsonObject &sample);
private:
    struct Point {
        qint64 stamp;
        std::optional<double> cpuC,gpuC,mhz;
    };
    std::deque<Point> history;
    void paintEvent(QPaintEvent *) override;
};
}
