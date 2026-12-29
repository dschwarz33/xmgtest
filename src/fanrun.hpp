#pragma once
#include <QJsonObject>
#include <QStringList>
#include <atomic>
namespace ktc {
[[nodiscard]] QJsonObject runFans(const QStringList &args,const std::atomic_bool &stop);
}
