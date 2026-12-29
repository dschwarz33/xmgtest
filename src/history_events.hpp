#pragma once
#include <QJsonObject>

namespace ktc::console {
// Project one ring row and its compact(row,0). Flags describe that row.
// Queued events keep their own monotonic timestamps. A quiet row returns {}.
// The optional onset was classified by the ring while its FPS baseline was available.
[[nodiscard]] QJsonObject historyEvents(const QJsonObject &original,const QJsonObject &compact,
                                        bool stutter=false);
}
