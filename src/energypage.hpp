#pragma once
#include "energyeditor.hpp"
#include <QWidget>
#include <QJsonObject>

class QBoxLayout;
class QLabel;
class QProgressBar;
class QDialog;
namespace ktc {
class PowerMizer;
class PowerPresets;
class PowerStrip;
class EnergyView;
class TunedEditor;
class EnergyPage final : public QWidget {
public:
    explicit EnergyPage(QWidget *profile,QWidget *parent=nullptr);
    void appendPower(const QJsonObject &sample);
    void push(const QJsonObject &sample);
    std::function<std::shared_ptr<const QLockFile>()> pinCooling;
    void bindRules(Control *control,EnergyEditor::Start start,EnergyEditor::Stop stop) {
        editor_->pinCooling=[this]{return pinCooling ? pinCooling() : nullptr;};
        editor_->bindRules(control,std::move(start),std::move(stop));
    }
    void observe(const QJsonObject &sample,bool blocked) {editor_->observe(sample,blocked);}
    void manualHandback() {editor_->manualHandback();}
    void coolingEnded(quint64 token) {editor_->coolingEnded(token);}
    [[nodiscard]] bool ruleActive() const {return editor_->active();}
    [[nodiscard]] QString activeName() const {return editor_->activeName();}
    [[nodiscard]] bool automationReady() const {return editor_->automationReady();}
    void showProfiles();
    void showActivePower(const QString &mode,const QString &preset);
    void showTuned();
    void showDetails();
    std::function<void()> openDiagnostics;
    QWidget *diagnostics() const {return diagnostics_;}
    EnergyEditor *rules() const {return editor_;}
    bool reserveModes(bool reserve);
    void benchmarkActive(bool active);
    void benchmarkSample(const QJsonObject &row);
    void shutdown();
    bool changing() const;
private:
    void resizeEvent(QResizeEvent *event) override;
    QBoxLayout *columns_;
    QWidget *profile_;
    PowerPresets *presets_;
    PowerStrip *power_;
    QWidget *diagnostics_;
    QDialog *tunedDialog_,*detailsDialog_,*oldDialog_;
    bool managed_=false,benchmark_=false;
    PowerMizer *mizer_;
    TunedEditor *tuned_;
    EnergyEditor *editor_;
    EnergyView *details_;
    QLabel *cpuClock_, *message_, *diagnostic_, *snapshot_,  *source_, *battery_, *powerd_, *cpuMode_, *amdState_,
           *gpuLimit_, *gpuClock_, *gpuTemp_, *gpuInstant_, *gpuThermal_, *gpuPower_, *gpuBrake_;
    QProgressBar *cpuGauge_, *batteryGauge_, *gpuGauge_, *powerGauge_;
};
}
