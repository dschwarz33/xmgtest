#pragma once
#include "gesturebutton.hpp"
#include "oasis_panel.hpp"
#include "sampleclock.hpp"
#include <optional>
#include <QWidget>
#include <QJsonObject>
#include <QProcess>
#include <QTimer>
class QComboBox;
class QLabel;
class QPushButton;
namespace ktc {
QLabel *text(const QString &s, const char *role="sub");
class Tachometer;
class Control final : public QWidget {
    Q_OBJECT
public:
    explicit Control(QWidget *parent=nullptr, const QString &cliPath={});
    bool busy() const;
    [[nodiscard]] bool profileBusy() const {return applicationProfile || pending.value(0)=="profile";}
    void shutdown();
    void updateCooling(const QJsonObject &data);
    void updateFanOwner(const QString &message);
    void updateFans(const QJsonObject &sample,bool allowOasis=true);
    // Return the effective profile for the dashboard, including newer CLI acknowledgements.
    QString updateProfile(const QJsonObject &sample);
    // A temporary hold has its own verified timestamp. An empty name means
    // release was requested and no post-release reading is available yet.
    [[nodiscard]] bool temporaryProfile(const QString &name,qint64 verifiedUs);
    void reserveApplicationProfile(bool reserved);
    QString profileOwner() const {return fedora.fresh()?provider:QString{};}
    [[nodiscard]] OasisPanel *oasisPage() const {return external;}
    [[nodiscard]] QJsonObject oasisState() const;
    std::function<void()> editFedora,inspectFedora;
    QWidget *profilePage() const {return profileWidget;}
signals:
    void refreshRequested();
    void oasisMonitoring(bool active);
private:
    void submit(const QStringList &args);
    bool reserve(const QStringList &args);
    void dispatch();
    void release();
    void showProfile(const QString &name);
    void showCooling(const QJsonObject &capabilities);
    void finish(const QJsonObject &reply);
    void enable();
    void refreshFanInfo();
    OasisPanel *external;
    QWidget *profileWidget;
    QComboBox *profiles;
    Tachometer *primary, *secondary;
    QLabel *current, *driverInfo, *fanInfo, *localNote, *profileNote;
    QLabel *feedback() const;
    QPushButton *setProfile;
    ActionButton *setFan;
    QString active;
    QString fanOwner="Lüftersteuerung unbestätigt.";
    bool profileKnown=false;
    QTimer deadline,toggleGuard;
    struct Observation {
        // Include completions and timeouts in the ordering even when status is unknown.
        qint64 cutoffUs=0;
        sample_clock::Stamp source;
        QTimer expiry;
        bool fresh() const;
        void record(qint64 startedUs,bool valid,std::optional<qint64> bootUs={});
    };
    Observation fedora, firmware;
    sample_clock::Stamp helperStarted;
    bool compatible=false,timedOut=false,closing=false;
    void reject(const QString &message);
    const QString cli;
    QJsonObject state,manualRequest;
    QString provider;
    bool applicationProfile=false,providerChanged=false,holdsClear=false;
    QStringList pending;
    QProcess worker;
};
}
