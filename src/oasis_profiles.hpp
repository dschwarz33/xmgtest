#pragma once
#include "oasis_curve.hpp"
#include <QMap>
#include <algorithm>

namespace ktc::oasis_curve {
// The editor, named profiles and explicit startup consent share the same
// temperatures and duty validation, but are published to separate files.
[[nodiscard]] QJsonObject encodePair(const Curve &value);
[[nodiscard]] std::optional<Curve> decodePair(const QJsonObject &data);
using Profiles=QMap<QString,Curve>;
// Bound the library to a single 4 KiB private settings document.
inline constexpr int maxProfiles=12,maxProfileChars=36;
// Distinguish frozen named curves in modes.json from the built-in presets.
inline constexpr QLatin1StringView namedPrefix{"profile/"};
[[nodiscard]] inline bool profileName(const QString &name) {
    return !name.isEmpty() && name.size()<=maxProfileChars && name.trimmed()==name &&
        std::all_of(name.cbegin(),name.cend(),[](QChar ch){return ch.isPrint();});
}
[[nodiscard]] std::optional<Profiles> profiles();
[[nodiscard]] bool saveProfiles(const Profiles &before,const Profiles &after);

// Empty target means disabled. A stored approval cannot follow edits,
// a new binding with the same label, or a reference to a named profile.
struct Startup {
    QString target;
    Curve curve{};
    bool operator==(const Startup &) const=default;
};
[[nodiscard]] bool savedDraftMatches(const Curve &curve);
[[nodiscard]] std::optional<Startup> startup();
[[nodiscard]] bool saveStartup(const Startup &before,const Startup &after);
}
