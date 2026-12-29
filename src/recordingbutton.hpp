#pragma once
#include "gesturebutton.hpp"
#include "console_protocol.hpp"
#include "language.hpp"

namespace ktc {
// Console requests and local presses refer to the same recording revision.
// Publish every effective transition here, including an automatic stop.
class RecordingButton final : public ActionButton {
public:
    RecordingButton():ActionButton(QString{}) {
        setCheckable(true);
        setObjectName("record");
        commit(false);
    }
    const QString &revision() const {return revision_;}
    void commit(bool active) {
        revision_=console::token();
        sync(active);
        setText(active?ui::tr("Aufnahme stoppen","Stop recording"):ui::tr("Aufnahme starten","Start recording"));
    }
private:
    QString revision_;
};
}
