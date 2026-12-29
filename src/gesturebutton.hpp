#pragma once
#include <QCheckBox>
#include <QMouseEvent>
#include <QPushButton>
#include <QSignalBlocker>
#include <utility>

namespace ktc {
// A target or revision change revokes a press even while the pointer is
// outside the button. Qt may emit pressed() again on drag re-entry.
template<class Button> class GestureButton : public Button {
public:
    explicit GestureButton(const QString &text):Button(text) {
        this->connect(this,&Button::pressed,this,[this]{pending_=true;});
    }
    void invalidatePress() {
        pending_=false;
        this->setDown(false);
    }
    void sync(bool checked) {
        const QSignalBlocker block(this);
        invalidatePress();
        this->setChecked(checked);
    }
    template<class Handler> void onClick(Handler handler) {
        // A cancelled animateClick can still deliver clicked(). Consume the
        // gesture before handing control to code that can run a nested loop.
        this->connect(this,&Button::clicked,this,[this,handler=std::move(handler)](bool checked) {
            if (std::exchange(pending_,false)) handler(checked);
        });
    }
private:
    bool pending_=false;
    void changeEvent(QEvent *event) override {
        if (event->type()==QEvent::EnabledChange && !this->isEnabled()) invalidatePress();
        Button::changeEvent(event);
    }
    void nextCheckState() override {
        if (pending_) Button::nextCheckState();
    }
    void mouseMoveEvent(QMouseEvent *event) override {
        if (!pending_ && event->buttons().testFlag(Qt::LeftButton)) return;
        Button::mouseMoveEvent(event);
    }
    void mouseDoubleClickEvent(QMouseEvent *event) override {
        // A double click is one user decision.
        event->accept();
    }
};
using ActionButton=GestureButton<QPushButton>;
using TraceCheckBox=GestureButton<QCheckBox>;
}
