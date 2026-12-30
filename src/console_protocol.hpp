#pragma once
#include "console_limits.h"
#include "sessionlimits.h"
#include "capture.hpp"
#include <optional>
#include <QStringList>
#include <QUuid>

namespace ktc::console {
// Stable protocol names are independent of translations and tab positions.
inline const QStringList pages{"dashboard","diagnostics","incidents","network","gaming","system","cooling",
                               "curves","performance","energy","benchmark","oasis","oasis-log","settings",
                               "processes","update","gamermode","measurements","notifications"};
inline QString token() {return QUuid::createUuid().toString(QUuid::Id128);}
inline bool validToken(const QString &id) {
    if (id.size()!=limits::tokenChars) return false;
    for (const auto ch:id)
        if (!(ch>=u'0' && ch<=u'9') && !(ch>=u'a' && ch<=u'f')) return false;
    return true;
}
struct TraceSettings {
    QString revision;
    int thresholdMHz,beforeS,afterS;
};
inline std::optional<TraceSettings> traceSettings(const QString &value) {
    if (value.size()>limits::maxLineBytes) return {};
    const auto parts=value.split(',');
    if (parts.size()!=limits::traceParts || !validToken(parts.front())) return {};
    const auto number=[](const QString &word,int max) {
        bool ok=false;
        const int parsed=word.toInt(&ok);
        return ok && parsed>=0 && parsed<=max && QString::number(parsed)==word?parsed:-1;
    };
    TraceSettings out{parts.front(),number(parts[1],maxCoreMHz),number(parts[2],maxBeforeS),number(parts[3],maxAfterS)};
    if (out.thresholdMHz<1 || out.beforeS<0 || out.afterS<0) return {};
    return out;
}
inline bool validAction(const QString &action,const QString &value) {
    if (action=="show") return pages.contains(value);
    if (action=="trace-start") return traceSettings(value).has_value();
    return (action=="start" || action=="stop" || action=="trace-stop") && validToken(value);
}
inline bool timely(qint64 issued,qint64 now) {
    return issued>0 && issued<=now && now-issued<session_limits::methodTimeout.count();
}
}
