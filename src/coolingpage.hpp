#pragma once

#include "thermalcurve.hpp"
#include <QFutureWatcher>
#include <QJsonArray>
#include <QPointer>
#include <QWidget>
#include <array>
#include <optional>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QPushButton;

namespace ktc {
class RunView;
namespace cooling_page {
// Each slot holds a single result or a checked, independent reference group.
enum Slot : size_t { Degraded, Clean, Current, Count };
// The plotted channels match the temperature inputs to thermal::assess.
inline constexpr std::array channels{"cpu_c","gpu_c"};
// Steps in kelvin for rounding the upper and lower bounds of the chart.
inline constexpr double gridStepK=5;
using Series=std::array<double,thermal::binCount>;
struct Group {
    QJsonArray runs;
    QString name;
    std::array<Series,channels.size()> changeK{};
};
// Purely descriptive shape distances. Never stored as a statistical verdict.
struct ShapeMatch {
    double cleanK;
    double degradedK;
};
struct Snapshot {
    std::array<Group,Count> groups;
    QJsonObject comparison;
    std::optional<ShapeMatch> shape;
    QString error;
};
} // namespace cooling_page

class CoolingPage final : public QWidget {
public:
    // The benchmark tab owns the sole workload reservation, including prompts.
    explicit CoolingPage(RunView *benchmark,QWidget *parent=nullptr);
    // A single startup transaction. A failed import leaves both slots unchanged.
    void loadHistory(const QString &degradedPath,const QString &cleanPath);
private:
    enum class Phase { Idle, Choosing, Reading };
    using Slot=cooling_page::Slot;
    class Plot;
    struct Card {
        QLabel *name;
        QPushButton *choose,*clear;
    };
    void refresh();
    void choose(std::optional<Slot> slot=std::nullopt);
    void updateGroup(Slot slot,QString path={},QJsonObject run={});
    void present();
    QPointer<RunView> benchmark_;
    Phase phase_=Phase::Idle;
    QFutureWatcher<cooling_page::Snapshot> worker_;
    cooling_page::Snapshot snapshot_;
    std::array<Card,cooling_page::Count> cards_{};
    QComboBox *signal_;
    Plot *plot_;
    QLabel *outcome_,*details_,*protocolName_,*status_;
    QWidget *options_;
    QCheckBox *intakeKnown_,*append_;
    QDoubleSpinBox *intake_;
    QPushButton *start_,*stop_;
    QString protocol_;
    bool appendToRun_=false;
};
} // namespace ktc
