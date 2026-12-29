#pragma once
#include "session.hpp"
#include "console_history_limits.h"

namespace ktc::console {
// Project one fixed end point and resume by exact timestamp, without retaining a reader.
[[nodiscard]] QJsonObject historyPage(const IncidentRing &ring,const QString &session,int seconds,
                                      qint64 endUs,qint64 cursorUs);
using HistoryFetcher=std::function<QJsonObject(qint64 cursorUs)>;
enum class Detail { Samples, Events, Summary };
[[nodiscard]] QJsonObject collectHistory(const SessionView &view,int seconds,Detail detail,
                                        const std::atomic_bool &stop,const HistoryFetcher &fetch,
                                        SessionDeadline deadline=SessionDeadline(limits::historyTimeout));
}
