#pragma once
#include "records.hpp"
#include <QWidget>
#include <memory>

namespace ktc {
// Passive display only. The caller supplies completed samples on the UI thread.
class DiagnosticPanel final : public QWidget {
public:
    explicit DiagnosticPanel(QWidget *parent=nullptr);
    ~DiagnosticPanel() override;
    void push(const QJsonObject &sample);
    void setData(const Samples &rows);
protected:
    void showEvent(QShowEvent *) override;
    void paintEvent(QPaintEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void leaveEvent(QEvent *) override;
    void keyPressEvent(QKeyEvent *) override;
private:
    struct State;
    std::unique_ptr<State> state_;
    void refresh();
};
}
