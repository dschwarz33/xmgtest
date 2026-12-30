#pragma once
#include "modes.hpp"
#include "powermizer.hpp"
#include <QTimer>
#include <QWidget>

class QLabel;
class QComboBox;
class QPushButton;
namespace ktc {
class EnergyPage;
class OasisPanel;
class CurvePage;
namespace gaming {class Page;}
class ModePanel final:public QWidget {
public:
    ModePanel(EnergyPage *energy,CurvePage *cooling,gaming::Page *network,bool local,OasisPanel *oasis=nullptr);
    void start();
    [[nodiscard]] bool reserved() const {return reserved_;}
    [[nodiscard]] bool automatic() const {return reserved_ && config_.automatic && !failed_;}
    [[nodiscard]] QString activeName() const;
    void shutdown();
    bool finish(bool wait=false);
    [[nodiscard]] QString shutdownError() const {return restoreError_;}
private:
    // The GUI thread owns all transitions. A stop supersedes a pending start,
    // but still drains the worker and any confirmed GPU assignment.
    enum class State { Idle, Releasing, Preparing, Starting, Running };
    class RuleButton;
    struct Tile {
        QLabel *energy,*fans,*external,*wifi,*after=nullptr,*state;
        QWidget *rule;
        QPushButton *use,*edit;
        RuleButton *apps;
    };
    void showEvent(QShowEvent *) override;
    void reload();
    void render();
    bool confirm(int index);
    void toggleAutomatic();
    void select(int index);
    bool reserve();
    void scan();
    void previewRules();
    void clearPreview();
    void showMatch(const modes::Match &match,bool preview);
    void change(int index);
    void fail(const QString &reason);
    void advance();
    void prepare();
    bool drainGpu(bool wait);
    void cancelGpu();
    EnergyPage *energy_;
    CurvePage *cooling_;
    gaming::Page *network_;
    OasisPanel *oasis_;
    const bool local_;
    bool valid_=false,reserved_=false,closing_=false,failed_=false,scanning_=false,confirming_=false;
    State state_=State::Idle;
    modes::Config config_;
    std::array<Tile,modes::Count> tiles_{};
    QLabel *status_,*trigger_,*priority_;
    QPushButton *automatic_,*legacy_,*preview_,*extra_;
    bool previewing_=false;
    QComboBox *fallback_;
    QTimer tick_;
    modes::RuleState rules_;
    int desired_=-1;
    quint64 generation_=0;
    qint64 nextScan_=0,lastScan_=-1,deadline_=0;
    QFuture<powermizer::Applied> preparing_;
    std::shared_ptr<std::atomic<powermizer::Phase>> phase_;
    std::optional<QFuture<QString>> restoring_;
    powermizer::Applied gpu_;
    QString restoreError_;
};
}
