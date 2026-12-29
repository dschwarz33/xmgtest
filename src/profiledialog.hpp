#pragma once
#include "profilecompare.hpp"
#include <QDialog>
class QLabel;
class QComboBox;
class QPushButton;
class QLineEdit;
class QCheckBox;
class QPlainTextEdit;

namespace ktc {
class ProfileDialog final:public QDialog {
public:
    explicit ProfileDialog(QWidget *parent);
    [[nodiscard]] comparison::Plan plan() const;
private:
    void refresh();
    void readFolder();
    void enable();
    void busy(bool);
    comparison::Preview preview_;
    QComboBox *question_,*workload_;
    QLineEdit *setup_;
    QCheckBox *short_;
    QPlainTextEdit *description_;
    QLabel *notice_;
    QPushButton *refresh_,*start_,*import_;
    bool reading_=false;
};
void showProfileReport(QWidget *parent,const QJsonObject &report);
}
