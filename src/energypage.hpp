#pragma once
#include "energyeditor.hpp"
#include <QWidget>
#include <QJsonObject>

class QLabel;
class QProgressBar;
class QTabWidget;
namespace ktc {
class PowerMizer;
class EnergyView;
class TunedEditor;
class EnergyPage final : public QWidget {
public:
    explicit EnergyPage(QWidget *profile,QWidget *parent=nullptr);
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
    void benchmarkActive(bool active);
    void benchmarkSample(const QJsonObject &row);
    void shutdown();
    bool changing() const;
private:
    QWidget *profile_;
    QTabWidget *tabs_;
    PowerMizer *mizer_;
    TunedEditor *tuned_;
    EnergyEditor *editor_;
    EnergyView *details_;
    QLabel *cpu_, *gpu_, *sum_, *source_, *battery_, *powerd_, *cpuMode_, *amdState_,
           *gpuLimit_, *gpuClock_, *gpuTemp_, *gpuInstant_, *gpuThermal_, *gpuPower_, *gpuBrake_;
    QProgressBar *split_, *batteryGauge_, *gpuGauge_, *powerGauge_;
};
}
