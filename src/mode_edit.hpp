#pragma once
#include "modes.hpp"
#include <functional>
class QWidget;
namespace ktc {class OasisPanel;}
namespace ktc::modes {
void editMode(QWidget *parent,const Config &before,int index,std::function<void()> changed,OasisPanel *oasis=nullptr);
void editPower(QWidget *parent,std::function<void()> changed);
[[nodiscard]] QString gpuLabel(int value);
[[nodiscard]] QString networkLabel(const Mode &mode);
}
