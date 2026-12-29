#pragma once
#include "records.hpp"
#include <QScopedValueRollback>
#include <utility>

namespace ktc {
// GUI thread only. Confirmation dialogs can run nested event loops.
class Recording final {
    PackedSamples samples_;
    bool active_=false, dirty_=false, confirming_=false;
public:
    explicit Recording(qint64 budget=maxReplayBytes):samples_(budget) {}
    const PackedSamples &rows() const {return samples_;}
    bool confirming() const {return confirming_;}
    bool active() const {return active_;}
    bool unsaved() const {return dirty_;}
    void exported() {if (!active_) dirty_=false;}
    template<class Confirm>
    bool start(Confirm confirm) {
        if (active_ || confirming_) return false;
        QScopedValueRollback reservation(confirming_,true);
        if (dirty_ && !confirm()) return false;
        samples_.clear();
        dirty_=false;
        active_=true;
        return true;
    }
    void stop() {active_=false;}
    [[nodiscard]] bool append(const QJsonObject &sample) {
        if (!active_) return false;
        if (!samples_.append(sample)) {
            stop();
            return false;
        }
        dirty_=true;
        if (samples_.full()) stop();
        return true;
    }
};
}
