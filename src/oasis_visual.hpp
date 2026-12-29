#pragma once
#include <QColor>
#include <functional>
#include <QWidget>

class QSpinBox;
class QSlider;
class QLabel;
class QComboBox;
class QPushButton;
class QLineEdit;
namespace ktc::oasis_panel {
// A draft is never presented as a sensor reading or confirmed RPM.
class Dial final : public QWidget {
public:
    explicit Dial(bool isPump);
    QSpinBox *value;
    QLabel *last;
    void editable(bool enabled);
private:
    class Ring;
    Ring *ring;
    QSlider *sliderInternal;
};
class Lighting final : public QWidget {
public:
    Lighting();
    QStringList arguments() const;
    [[nodiscard]] QString effectName() const;
    [[nodiscard]] QString colorCode() const;
    void restore(const QString &effect,const QString &color);
    void onEdit(const std::function<void()> &changed);
    QString selection() const;
    bool valid() const;
    void editable(bool enabled,bool authorized);
    QPushButton *apply;
    QLabel *last;
private:
    class Preview;
    Preview *preview;
    QWidget *options;
    QComboBox *mode;
    QLineEdit *hex;
    bool unlocked=false,maySend=false;
    void refresh();
};
}
