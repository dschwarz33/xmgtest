#pragma once
#include <QCheckBox>
#include <QComboBox>
#include <QSettings>
#include <QSpinBox>
#include <QTimer>
#include <chrono>
#include <optional>

namespace ui {
// Only static display choices and input defaults belong here. No actions,
// consent, user text, measured values, device identifiers or live profiles.
// The last integer is copied on edit so shutdown never reads a dying widget.
class ViewChoice final : public QObject {
    static constexpr auto pause=std::chrono::milliseconds{500};
    const QString key_;
    QTimer timer_;
    std::optional<int> last_,pending_;
    static QSettings store() {
        return QSettings(QSettings::IniFormat,QSettings::UserScope,"KeyTempControl","desktop");
    }
    void queue(int value) {
        pending_=value;
        timer_.start(pause);
    }
    void flush() {
        if (!pending_ || pending_==last_) return;
        auto settings=store();
        settings.setFallbacksEnabled(false);
        if (settings.status()!=QSettings::NoError) return;
        settings.setValue(key_,*pending_);
        settings.sync();
        if (settings.status()==QSettings::NoError) last_=pending_;
        else qWarning("XMG Thermik: display preference could not be saved.");
    }
    ViewChoice(QWidget *field,const QString &key,int low,int high):QObject(field),key_("views-v1/"+key) {
        auto settings=store();
        settings.setFallbacksEnabled(false);
        bool valid=false;
        const auto text=settings.value(key_).toString();
        const int n=text.toInt(&valid);
        if (valid && n>=low && n<=high && QString::number(n)==text && settings.status()==QSettings::NoError)
            last_=n;
        timer_.setSingleShot(true);
        connect(&timer_,&QTimer::timeout,this,&ViewChoice::flush);
    }
public:
    ~ViewChoice() override {flush();}
    static void remember(QSpinBox *field,const QString &key) {
        auto *choice=new ViewChoice(field,key,field->minimum(),field->maximum());
        if (choice->last_) field->setValue(*choice->last_);
        connect(field,&QSpinBox::valueChanged,choice,&ViewChoice::queue);
    }
    // Version the key if the order changes. Programmatic changes (e.g.
    // opening a frame-time import) must not replace the user's selection.
    static void remember(QComboBox *field,const QString &key) {
        auto *choice=new ViewChoice(field,key,0,field->count()-1);
        if (choice->last_) field->setCurrentIndex(*choice->last_);
        connect(field,&QComboBox::activated,choice,&ViewChoice::queue);
    }
    static void remember(QCheckBox *field,const QString &key) {
        auto *choice=new ViewChoice(field,key,0,1);
        if (choice->last_) field->setChecked(*choice->last_!=0);
        connect(field,&QCheckBox::clicked,choice,&ViewChoice::queue);
    }
};
}
