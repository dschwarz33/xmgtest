#pragma once
#include <QJsonObject>
#include <optional>

namespace ktc::oasis_panel {
struct Identity {
    QString target,label,model;
    bool operator==(const Identity &) const=default;
    [[nodiscard]] bool bound() const {return !target.isEmpty();}
};
[[nodiscard]] Identity binding(const QJsonObject &reply);
[[nodiscard]] bool validLabel(const QString &label);
enum class Delivery { None, Invalid, NotSent, Uncertain, Partial, Accepted };
struct Feedback {
    Delivery delivery=Delivery::Invalid;
    int accepted{},expected{};
    QString firmware;
    std::optional<int> flow;
    // A matching transport acknowledgment never proves actual duty or color.
    [[nodiscard]] bool usable() const;
};
// Control already validated the process, API, version and exit status.
// Only validate radio transactions after matching the complete saved identity.
[[nodiscard]] Feedback evaluate(const QStringList &request,const QJsonObject &reply);
}
