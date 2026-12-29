#pragma once
#include "home_data.hpp"

class QDBusConnection;

namespace ktc::home::usb {
// UDisks2 publishes its object manager and filesystem changes on the system bus.
inline constexpr auto service="org.freedesktop.UDisks2";
inline constexpr auto root="/org/freedesktop/UDisks2";
inline constexpr auto filesystem="org.freedesktop.UDisks2.Filesystem";
// Maximum wait for a read-only UDisks inventory or owner query.
inline constexpr auto readTimeout=std::chrono::milliseconds{1500};
// Leave time for a polkit prompt or pending writes to finish. A timed-out
// request can still complete on the daemon and must never be resubmitted.
inline constexpr auto actionTimeout=std::chrono::seconds{30};

enum class Result {
    Mounted, Ejected, Unmounted, OtherVolumes, PowerOffFailed,
    Busy, Denied, Changed, Unavailable, Failed, Unconfirmed
};

// Run on a worker. The displayed mount state fixes the requested direction.
[[nodiscard]] Result change(const Volume &selected);

namespace detail {
// The offscreen test supplies its own isolated bus and kernel attribute tree.
[[nodiscard]] Result changeOn(const Volume &selected,const QDBusConnection &bus,const QString &blockRoot);
}
}
