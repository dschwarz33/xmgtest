#pragma once
#include "curve.hpp"
#include "livefreshness.hpp"

#include <QTimer>
#include <QWidget>
#include <deque>
#include <functional>
#include <memory>

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;

namespace ktc {
class CurvePlot;
namespace curve_draft { template<class Curve> class Autosave; }

class CurvePage final : public QWidget {
    Q_OBJECT
public:
    explicit CurvePage(QWidget *parent=nullptr,bool forLogin=false);
    ~CurvePage() override;
    [[nodiscard]] curve::Curve config() const { return draft; }
    void sample(const QJsonObject &reading);
    void syncLogin();
    void openEditor();
    QWidget *loginOptions() const {return loginGroup;}
    [[nodiscard]] bool startApplication(const curve::Curve &config,quint64 token);
    void stopApplication(quint64 token);
    void curveConfirmed(quint64 owner,quint64 rule,quint64 restored);
    [[nodiscard]] bool applicationConfirmed() const {return application && application->confirmed && !application->releasing;}
    [[nodiscard]] quint64 currentOwner() const {return active && !pending ? nextToken : 0;}
    [[nodiscard]] bool transitioning() const {return pending || confirming || awaitingRelease || (mayControl && !active) ||
                                                    (application && application->releasing);}
    curve::Curve effectiveConfig() const {return application ? application->settings : draft;}
    std::function<bool(quint64,quint64,const std::optional<curve::Curve> &)> overlay;
    void rejectRequest(quint64 token);
    [[nodiscard]] bool requestLogin(const curve::Curve &authorized);
    // Only the backend acknowledges a change of owner, never a button click.
    void setBackend(bool available,bool active,const QString &message,bool boardConfirmed=true,
                    bool quietSupported=false,quint64 reply=0,
                    qint64 observedBootMs=detail::MonitorGate::bootMs());

signals:
    void requested(bool active,quint64 token,qint64 requestedBootMs);
    void cancelLogin();
    void loginRequested(quint64 token,qint64 requestedBootMs);
    void loginResult(bool active,QString message);
    void ownerChanged(QString message);
    void applicationEnded(quint64 token);
    void manualHandback();

private:
    void showEvent(QShowEvent *) override;
    void refresh();
    void edit(const curve::Curve &next,const QString &message,bool record=true);
    void applyPreset(curve::Curve next,const QString &message);
    void load(bool forLogin,QLabel *notice);
    void saveCurve();
    void updateLogin();
    void changeLogin(bool enable);
    bool canAuthorize() const;
    bool supported() const;
    void updateAnchors();
    void selectFan(int row);
    void request(bool program);

    curve::Curve draft=curve::gaming();
    std::deque<curve::Curve> history;
    int selected=0;
    QJsonObject latest;
    QWidget *loginGroup;
    QCheckBox *login,*predictive;
    struct Application {
        quint64 token;
        curve::Curve settings;
        bool borrowed;
        bool releasing=false;
        bool confirmed=false;
    };
    std::optional<Application> application;
    void clearApplication();
    QLabel *loginNote,*powerReadings;
    QJsonObject startup,permission;
    std::optional<curve::Curve> saved,retainedDraft;
    std::unique_ptr<curve_draft::Autosave<curve::Curve>> autosave;
    QPushButton *restoreDraft;
    bool loginSent=false,quietAvailable=false;
    detail::LiveFreshness freshness;
    QTimer expiry;
    // Zero denotes an unsolicited status. Only withdrawal may supersede START.
    quint64 nextToken=0,pending=0;
    [[nodiscard]] quint64 beginRequest(bool start,bool automatic=false);
    void expireBackend();
    void finishRequest();
    void publishOwner(QString message);
    bool locked() const { return confirming || mayControl || pending; }
    QTimer ownerExpiry;
    qint64 observedMs=-1;
    int ownerLifetimeMs=0;
    bool confirming=false,pendingStart=false,pendingLogin=false;
    // An unanswered STOP remains reserved until a fresh ownership report.
    bool awaitingRelease=false;
    // Losing feedback does not prove that this process released the fans.
    bool mayControl=false;
    bool available=false,active=false,firmware=false;
    quint64 generation=0;
    QString backendMessage="Lüftersteuerung unbestätigt. Die Vorschau bleibt nutzbar.";
    QPushButton *mainboard,*program,*copy,*undo;
    std::array<QPushButton *,2> channels{};
    QLabel *status,*limits,*live,*first,*second,*editMessage;
    QWidget *editor;
    CurvePlot *plot;
    QWidget *chart;
    QComboBox *profiles;
    QPushButton *preview;
    bool expanded=false;
};
}
