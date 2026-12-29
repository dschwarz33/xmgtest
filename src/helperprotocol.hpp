#pragma once

#include "records.hpp"
#include <QStringList>

namespace ktc::helper {
// Old command parsers must reject the *first* argument. A separate version
// query is insufficient because the executable can be replaced between calls.
inline constexpr auto request="--require-version";
inline QStringList guarded(const QStringList &operation) {
    return QStringList{request,QString::number(apiVersion),KTC_VERSION}+operation;
}
inline constexpr qsizetype prefixLength=3;
inline bool compatible(const QStringList &args) {
    return args.size()>prefixLength && args.front()==request &&
           args.at(1)==QString::number(apiVersion) && args.at(2)==KTC_VERSION;
}
}
