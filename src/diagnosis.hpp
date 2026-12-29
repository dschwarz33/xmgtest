#pragma once
#include "session.hpp"
#include "gesturebutton.hpp"
#include "self_monitor.hpp"
#include "console_protocol.hpp"
#include "net_history.hpp"
#include "energyview.hpp"
#include "sampleclock.hpp"
#include <QPointer>
#include <QTimer>
#include <QWidget>
#include <functional>
class QLabel;
class QPushButton;
class QSpinBox;
class QSlider;
namespace ktc {
namespace netdiag {class NetworkView;}
class Timeline;
class HealthView;
class LogView;
namespace trace_limits {
// Step size in MHz, allowing quick selection of 600 or 1000 without preventing exact entry.
inline constexpr int stepMHz=100;
}
class Diagnosis final : public QWidget {
public:
    explicit Diagnosis(bool offline=false,const std::function<void()> &openRun={});
    void setHealthView(HealthView *view);
    void push(const QJsonObject &sample,qint64 sampledBootMs=sample_clock::bootMs(),const QJsonObject &readers={});
    [[nodiscard]] QJsonObject traceState() const;
    [[nodiscard]] bool applyTrace(const QString &action,const QString &value);
    bool ownsSession() const {return ownsSession_;}
    [[nodiscard]] QJsonObject host() const {return host_;}
    void markNetwork();
    void follow();
    void load(const QString &path);
    void setClosing(bool closing);
    void stopMonitoring() {self_.shutdown();}
    // Installed by the live dashboard only. Remote viewers and replay never own an endpoint.
    std::function<QJsonObject()> applicationState;
    void bindApplication(Marker::AppHandler handler) {endpoint_.application=std::move(handler);}
    bool busy() const {return writing_ || deciding_;}
    bool unsaved() const {return !ring_.rows().empty();}
protected:
    void closeEvent(QCloseEvent *event) override;
    void showEvent(QShowEvent *event) override;
    bool eventFilter(QObject *watched,QEvent *event) override;
private:
    Timeline *plot_;
    bool ownsSession_=false,following_=false;
    netdiag::NetworkView *network_=nullptr;
    netdiag::History networkHistory_;
    QSlider *networkCursor_=nullptr;
    QPointer<HealthView> health_;
    QString path_;
    EnergyReplay energyReplay_;
    quint64 loadGeneration_=0;
    QLabel *notes_,*source_,*fans_,*state_;
    LogView *events_;
    TraceCheckBox *autoClock_=nullptr;
    QSpinBox *before_=nullptr,*after_=nullptr,*threshold_=nullptr;
    // Only the GUI thread mutates the trace. A marker (local or remote) consumes it.
    struct Trace {
        enum class Phase { Idle, Armed, Observing };
        Phase phase=Phase::Idle;
        int belowMHz=lowClockMHz,beforeS=defaultBeforeS,afterS=defaultAfterS;
        bool active() const { return phase!=Phase::Idle; }
    } trace_;
    QString traceRevision_=console::token();
    SelfMonitor self_;
    void refreshHealth();
    QPushButton *mark_=nullptr,*export_=nullptr,*drop_=nullptr;
    bool writing_=false,deciding_=false,closing_=false;
    qint64 sampledBootUs_=-1;
    sample_clock::Stamp remoteReceived_;
    qint64 remoteAgeMs_=-1;
    QTimer expiry_;
    [[nodiscard]] qint64 ageMs() const;
    [[nodiscard]] bool canMark() const;
    void finishTail();
    void expire();
    Marker endpoint_;
    IncidentRing ring_;
    QJsonObject recent_,host_;
    void showCurrent(const QJsonObject &sample);
    void renderCurrent();
    enum class TraceOrigin { Local, Console };
    [[nodiscard]] bool traceAvailable(TraceOrigin origin) const;
    void reviseTrace();
    void armTrace(bool enabled);
    void observeTrace(bool freshPair);
    bool mark(int before,int after,MarkSource source=MarkSource::Manual,int belowMHz=lowClockMHz);
    void buttons();
    void save();
};
}
