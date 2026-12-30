#pragma once
#include "modes.hpp"
#include <QFrame>
#include <QPointer>

class QComboBox;
class QDialog;
class QLabel;
class QPushButton;
namespace ktc {
// The selector only inspects local presets. Activation belongs to ModePanel.
class PowerPresets final:public QFrame {
public:
    explicit PowerPresets(QWidget *parent=nullptr);
    void setLocked(bool locked);
    void showActive(const QString &mode,const QString &preset);
private:
    void showEvent(QShowEvent *event) override;
    void reload(const QString &select={});
    void render();
    void edit(const QString &key,bool copy);
    void remove();
    std::optional<modes::Config> config_;
    QString active_,activeMode_;
    bool locked_=false,confirming_=false;
    QPointer<QDialog> editor_;
    QComboBox *choice_;
    QLabel *fedora_,*amd_,*nvidia_,*usage_,*status_;
    QPushButton *create_,*edit_,*copy_,*remove_;
};
}
