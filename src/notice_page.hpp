#pragma once
#include "thermal_notice.hpp"
#include <QWidget>
#include <functional>

class QCheckBox;
class QLabel;
class QPushButton;
namespace ktc {
class NoticePage final : public QWidget {
public:
    explicit NoticePage(QWidget *parent=nullptr);
    void setAvailable(bool available);
    void observe(const QJsonObject &sample);
    std::function<bool(const QString &,const QString &)> notify;
private:
    void save();
    void deliver(const QString &title,const QString &message);
    thermal_notice::Options saved_;
    thermal_notice::Filter filter_;
    QCheckBox *processor_,*graphics_;
    QLabel *state_,*feedback_;
    QPushButton *test_;
    bool available_=false;
};
}
