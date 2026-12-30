#pragma once
#include "modes.hpp"
#include <functional>
class QDialog;
class QWidget;
namespace ktc {class OasisPanel;}
namespace ktc::modes {
void editRule(QWidget *parent,const Config &before,int index,std::function<void()> changed);
void editMode(QWidget *parent,const Config &before,int index,std::function<void()> changed,OasisPanel *oasis=nullptr);
[[nodiscard]] QDialog *editPower(QWidget *parent,const Config &before,const QString &preset,bool duplicate,
               std::function<void(const QString &)> changed);
[[nodiscard]] QString gpuLabel(int value);
[[nodiscard]] QString networkLabel(const Mode &mode);
}
