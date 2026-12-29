#pragma once
#include <QJsonObject>

namespace ktc::quality {
// All durations are milliseconds. "elapsed" starts at the completion of a row,
// never at display time. For analysis/replay the row itself is the reference.
[[nodiscard]] int maxAgeMs(const QString &key);
[[nodiscard]] bool expired(const QString &key,const QJsonObject &metadata);
[[nodiscard]] int remainingMs(const QJsonObject &sample,const QString &key);
[[nodiscard]] bool usable(const QJsonObject &sample,const QString &key,qint64 elapsedMs=0);
// A transient presentation copy only. The input/output deadline is the
// remaining lifetime of the row, shortened to its next field expiry.
[[nodiscard]] QJsonObject liveView(const QJsonObject &sample,int &remainingMs);
}
