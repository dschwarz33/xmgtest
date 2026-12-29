#pragma once
#include <QDialog>
#include <QJsonObject>
class QTableWidget;
class QLabel;
namespace ktc {
class HealthView final : public QDialog {
public:
    explicit HealthView(QWidget *parent);
    void refresh(const QJsonObject &host,const QJsonObject &sample);
    void showMonitor(const QJsonObject &report);
private:
    QLabel *system_,*status_,*monitor_;
    QTableWidget *table_;
};
}
