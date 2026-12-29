#pragma once

#include <QJsonObject>
#include <QStringList>
#include <optional>

namespace ktc {

// No PWM mode is entered. The firmware owns the fan curve even after a crash.
[[nodiscard]] QJsonObject fans(const QStringList &args);

namespace detail {
// Restricted to the periodic reader. No profile-setting operation here.
[[nodiscard]] QJsonObject backgroundFans(bool check,const std::optional<QJsonObject> &prefetchedFans);
// Fixed /sys in production. Only the unit tests supply an isolated fixture tree.
[[nodiscard]] QJsonObject fanCommand(const QString &sysRoot,const QStringList &args,
                                     const std::optional<QJsonObject> &prefetchedFans=std::nullopt);
} // namespace detail

} // namespace ktc
