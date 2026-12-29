#pragma once
#include <QJsonObject>
#include <QJsonArray>
#include <QWidget>
#include <QList>
class QLabel;
class QTimer;
class QTreeWidget;

namespace ktc {
// Read-only presentation. Replay and live rows use exactly the same renderer.
class EnergyView final:public QWidget {
public:
    explicit EnergyView(QWidget *parent=nullptr);
    void push(const QJsonObject &row);
    void benchmarkSample(const QJsonObject &row);
private:
    QLabel *request_,*system_,*policy_,*result_;
    QLabel *throughput_;
    QTimer *expiry_;
    QTreeWidget *tree_;
    QJsonArray last_;
    void policies(const QJsonObject &snapshot);
};
struct EnergyReplay {
    QList<QByteArray> frames;
    qsizetype bytes=0;
    bool shortened=false;
    void remember(const QJsonObject &row,bool force=false);
    void show(QWidget *parent) const;
private:
    void store(const QJsonObject &row);
};
}
