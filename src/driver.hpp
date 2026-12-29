#pragma once
#include <QJsonObject>

namespace ktc::detail {
// Passive check only. A matching DMI string is not proof of working sensors.
[[nodiscard]] QJsonObject driverStatus(const QString &sysRoot,const QJsonObject &rpm);
}
