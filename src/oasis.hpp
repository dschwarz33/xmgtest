#pragma once

#include <QJsonObject>
#include <QStringList>

namespace ktc {

// Synchronous. Call from a worker or a CLI command with a QCoreApplication.
// saved, forget and --dry-run are local. Only remember can register a live device.
// connect and remember --connect keep a verified BLE link, without setting
// pump, fan or lighting. The flow code is independent of link readiness.
[[nodiscard]] QJsonObject oasis(const QStringList &args);

} // namespace ktc
