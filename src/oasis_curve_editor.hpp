#pragma once
#include "oasis_curve.hpp"
#include <QWidget>
#include <memory>

namespace ktc::oasis_curve {
// The editor never activates control. The caller must lock it while reserving
// a start, comparing the snapshot and running the confirmed configuration.
class Editor final : public QWidget {
    Q_OBJECT
public:
    explicit Editor(QWidget *parent=nullptr);
    ~Editor() override;
    [[nodiscard]] Curve curve() const;
    [[nodiscard]] QString summary() const;
    // Temporary, read-only view. The user's own draft and undo stack stay intact.
    void setOverlay(std::optional<Curve> curve);
    void loadProfile(const Curve &curve);
    void setLocked(bool locked);
    void setTemperature(std::optional<double> celsius);
signals:
    void draftChanged();
private:
    class State;
    std::unique_ptr<State> d;
};
}
