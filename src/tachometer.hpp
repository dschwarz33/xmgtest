#pragma once
#include <QWidget>
#include <QTimer>
#include <QJsonObject>
#include <deque>
namespace ktc {
class Tachometer final : public QWidget {
public:
    explicit Tachometer(int channel,QWidget *parent);
    void push(const QJsonObject &sample);
private:
    struct Reading {qint64 time; int rpm;};
    std::deque<Reading> readings;
    const QString key;
    const QString title;
    const QColor accent;
    QTimer expiry;
    qint64 untilMs=0;
    [[nodiscard]] int currentRpm() const;
    void refresh();
    void showEvent(QShowEvent *) override;
    void paintEvent(QPaintEvent *) override;
};
}
