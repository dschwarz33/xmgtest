#pragma once
#include <QJsonObject>
#include <QStringList>
#include <atomic>

namespace ktc::console {
// Blocking CLI entry points. Never call from the GUI thread.
// False means delivery is unconfirmed. An action may already have taken effect.
[[nodiscard]] bool sendLine(const QString &name,QJsonObject data);
[[nodiscard]] QJsonObject command(const QStringList &args,const std::atomic_bool &stop);
[[nodiscard]] int shell(const std::atomic_bool &stop);
}
