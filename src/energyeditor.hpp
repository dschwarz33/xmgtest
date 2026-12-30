#pragma once
#include "appprofiles.hpp"
#include "editor_memo.hpp"
#include "livefreshness.hpp"
#include <QPointer>
#include <QTimer>
#include <QWidget>
#include <functional>

class QCheckBox;
class QComboBox;
class QGridLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;

namespace ktc {
class Control;

class EnergyEditor final : public QWidget {
public:
    using Start=std::function<bool(const curve::Curve &,quint64)>;
    using Stop=std::function<void(quint64)>;
    std::function<std::shared_ptr<const QLockFile>()> pinCooling;
    explicit EnergyEditor(QWidget *parent=nullptr);
    ~EnergyEditor() override;
    void bindRules(Control *control,Start start,Stop stop);
    void observe(const QJsonObject &sample,bool blocked);
    void coolingEnded(quint64 token);
    void manualHandback();
    [[nodiscard]] bool active() const;
    [[nodiscard]] QString activeName() const {return state_==State::Active?selected_.title:QString{};}
    [[nodiscard]] bool hasAutomaticRule() const;
    [[nodiscard]] bool automationReady() const;
    bool manageModes(bool reserve);
    [[nodiscard]] bool readyForMode() const;
    [[nodiscard]] bool legacyRules() const {return !rules_.isEmpty();}
    [[nodiscard]] QString feedback() const;
    bool startMode(const QString &name,const QString &power,const std::optional<curve::Curve> &cooling);
    void stopMode();
    void shutdown();
private:
    // Only the GUI thread owns transitions. Withdrawing an already committed
    // request reserves its slot until its private lease is released.
    enum class State { Idle,Starting,Active,Withdrawing,Releasing,Closed };
    State state_=State::Idle;
    QPointer<Control> control_;
    Start start_;
    Stop stop_;
    QTimer timer_;
    detail::LiveFreshness fresh_;
    apps::Rules rules_;
    apps::Rule selected_;
    apps::Permit permit_;
    std::shared_ptr<apps::Lease> lease_;
    QSet<QString> suppressed_;
    QString effective_,target_,withdrawal_,requestedOwner_;
    QJsonObject observed_;
    qint64 confirmedUs_=-1;
    quint64 epoch_=0,token_=0;
    int misses_=0;
    std::optional<bool> plugged_;
    bool managed_=false,automatic_=false,cooling_=false,scanning_=false,blocked_=true;
    QWidget *form_,*points_;
    QComboBox *names_,*ac_,*battery_,*layout_;
    QLineEdit *title_,*executable_;
    QLabel *note_,*summary_;
    QPushButton *save_,*remove_,*run_,*release_;
    QCheckBox *automaticBox_,*fans_,*predictive_;
    QGridLayout *grid_;
    using Row=std::array<QSpinBox *,curve::quietTemperatures.size()>;
    std::array<Row,2> values_{};
    std::array<QLabel *,curve::quietTemperatures.size()> degrees_{};
    detail::EditorMemo memo_{"editor/application-v1"};
    bool loadingForm_=false;
    [[nodiscard]] QJsonObject formData() const;
    void restoreForm();
    void load(int row);
    void populate(int row);
    void fill(const curve::Curve &c);
    apps::Rule draft() const;
    void edit(bool remove);
    void updateUi();
    void poll();
    void choose(const apps::Scan &result);
    void begin(apps::Rule rule,bool automatic,qint64 startedMs);
    void activate();
    void end(const QString &message,bool suppress=true);
};
}
