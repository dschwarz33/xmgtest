#pragma once
#include "modes.hpp"
#include <QWidget>

class QComboBox;
class QListWidget;
namespace ktc::modes {
// Both the rule sheet and full profile editor work on an uncommitted draft.
class RulePicker final:public QWidget {
public:
    RulePicker(const Config &before,int index);
    [[nodiscard]] bool apply(Config &next) const;
private:
    int index_;
    QComboBox *after_,*condition_;
    QListWidget *programs_;
};
}
