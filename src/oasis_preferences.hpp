#pragma once
#include "oasis_panel_limits.h"
#include <QString>
#include <optional>

namespace ktc::oasis_panel {
// Local edits never grant permission to start a pump, lighting or a curve.
struct Draft {
    int fan{},pump{};
    QString effect,rgb;
    bool operator==(const Draft &) const=default;
};
[[nodiscard]] std::optional<Draft> loadDraft();
[[nodiscard]] bool saveDraft(const Draft &draft);
// The consent key contains only the opaque local binding. Replacing a
// device, even with an identical model or label, needs fresh consent.
[[nodiscard]] bool approved(const QString &target);
[[nodiscard]] bool approve(const QString &target,bool enable);

// GUI-owned. There is only one helper slot, no extra polling thread. Failed
// discovery backs off from completion, including time spent waiting for BlueZ.
class Retry final {
public:
    void reset();
    void failed(qint64 bootMs);
    [[nodiscard]] bool due(qint64 bootMs) const;
    [[nodiscard]] qint64 delaySeconds() const;
private:
    qint64 failedAt_=-1;
    std::size_t failures_=0;
};
}
