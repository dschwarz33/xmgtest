#pragma once
#include "oasis_profiles.hpp"
#include <QWidget>

class QComboBox;
class QLabel;
class QPushButton;
namespace ktc::oasis_curve {
class Editor;
class ProfileBar final:public QWidget {
public:
    explicit ProfileBar(Editor *editor);
    void setLocked(bool lock);
private:
    void render(const QString &selection);
    void save(bool remove);
    Editor *editor_;
    QComboBox *names_;
    QPushButton *save_,*delete_;
    QLabel *notice_;
    std::optional<Profiles> entries_;
    QString lastSelection_;
    bool locked_=false,editing_=false;
};
}
