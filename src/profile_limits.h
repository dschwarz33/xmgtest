#pragma once
#include <chrono>
#include <QtGlobal>
#include <QString>

namespace ktc::profile_limits {
// Bus identity lookup only. No profile transition or authorization is involved.
inline constexpr auto ownerTimeout=std::chrono::milliseconds(300);
// Two additional key/value pairs for the private, version-matched helper.
inline constexpr qsizetype identityFields=4;
// Each pair consists of an option name followed by its string value.
inline constexpr qsizetype optionWidth=2;
// Application ID advertised to PowerProfiles and verified before release.
inline constexpr auto application="xmg-thermik";
}

namespace ktc::ppd {
inline const QString service=QStringLiteral("org.freedesktop.UPower.PowerProfiles"); // Current PowerProfiles bus interface.
inline const QString path=QStringLiteral("/org/freedesktop/UPower/PowerProfiles"); // Standard service object.
}
