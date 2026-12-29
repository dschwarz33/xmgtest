#pragma once

#include <QJsonObject>
#include <QString>
#include <optional>

namespace ktc::lct {

struct Error { QString message; };
inline void require(bool condition, const QString &message) {
    if (!condition)
        throw Error{message};
}

inline constexpr int selectionSeconds = 90;
[[nodiscard]] bool validId(const QString &id);
[[nodiscard]] QString newId();

struct Binding {
    QString address;
    QString model;
    QString id;
    [[nodiscard]] bool matches(const QString &target) const;
    [[nodiscard]] QJsonObject describe() const;
};

// The permanent binding is written only after the firmware handshake.
// All modifying calls run under the same per-user lock as the transport.
[[nodiscard]] std::optional<Binding> savedBinding();
void saveBinding(const Binding &device);
void forgetBinding();

// Single-use scan tickets in the runtime directory store only salted digests,
// never the actual addresses of unselected devices.
[[nodiscard]] QString digest(const QString &token, const QString &address, const QString &model);
void replaceTickets(const QString &runtime, const QJsonObject &tickets);
[[nodiscard]] QString takeTicket(const QString &runtime, const QString &token);

} // namespace ktc::lct
