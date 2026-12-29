#pragma once

#include <QJsonObject>
#include <QJsonArray>
#include <QStringList>

namespace ktc {
// Recheck shared conditions and unique sessions across all independent groups.
[[nodiscard]] QString validateCoolingGroups(const QJsonArray &clean, const QJsonArray &current,
                                            const QJsonArray &degraded);
// Arguments start with the new filename, followed by the reason and run files.
[[nodiscard]] QJsonObject referenceCommand(const QStringList &args);
[[nodiscard]] QJsonObject readReference(const QString &file);
} // namespace ktc
