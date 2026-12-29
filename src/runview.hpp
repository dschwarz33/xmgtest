#pragma once
#include <QDialog>
#include <QFutureWatcher>
#include <QJsonObject>
#include <QPointer>
#include <array>
#include <functional>
#include <memory>
#include <optional>
#include "runcontrol.h"
#include "profilecompare.hpp"

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QProgressBar;
class QPushButton;
namespace ktc {
class Timeline;
class CoolingPage;
class RunView final : public QDialog {
    Q_OBJECT
public:
    enum class Mode { Dialog, Embedded };
    explicit RunView(QWidget *parent=nullptr,Mode mode=Mode::Dialog);
    ~RunView() override;
    // GUI thread only. A pending prompt or final result still owns the slot.
    bool running() const { return bool(run_); }
    // A close confirmation can re-enter the event loop. Bind its answer to
    // the reservation that was active when the question was asked.
    [[nodiscard]] quint64 reservation() const { return run_?reservation_:0; }
    // GUI thread. Recheck profile ownership after any user interaction.
    std::function<bool()> ruleActive;
    void previewSample(const QJsonObject &sample);
    void start(const QString &output);
    void cancel();
    void requestClose();
    void shutdown();
    // Only on forced application exit, after all workers have been notified.
    void drainOnExit();
signals:
    void activityChanged(bool running);
    void cancellableChanged(bool enabled);
    void progressChanged(const QString &summary);
    // Emitted only for a live measurement owned by the current reservation.
    void energySample(const QJsonObject &sample);
    // Only for the cooling page's own completed or failed worker, before release.
    void coolingFinished(const QJsonObject &report);
protected:
    void done(int result) override;
private:
    struct Job;
    friend class CoolingPage;
    struct CoolingRun {
        QString protocol;
        std::optional<double> intakeC;
    };
    void reserve(QString path,bool chooseOutput,std::optional<CoolingRun> cooling=std::nullopt,
                 std::optional<comparison::Plan> comparison=std::nullopt);
    void prepareComparison();
    void showStage(const QString &stage);
    [[nodiscard]] bool mayProceed();
    void confirm(QString path);
    void launch();
    void release();
    void requestStop(runner::RunControl::Request request);
    void syncCancel();
    void display(const QJsonObject &update);
    void refresh();
    void finish();
    QFutureWatcher<QJsonObject> job_;
    std::shared_ptr<Job> run_;
    quint64 reservation_=0;
    QPointer<QDialog> prompt_,comparisonSetup_;
    bool shuttingDown_=false;
    bool cancellable_=false;
    const bool embedded_;
    bool started_=false;
    QString protocol_,bundle_;
    QWidget *settings_;
    QComboBox *workload_;
    QCheckBox *intakeKnown_;
    QDoubleSpinBox *intake_;
    QPushButton *start_,*abort_,*inspect_;
    QProgressBar *progress_;
    QLabel *hint_,*phase_,*result_;
    Timeline *graph_;
    // One visual step per timed runner phase, excluding preparation and finalization.
    std::array<QLabel*,4> stages_{};
    QString activeStage_;
};
}
