#pragma once

#include <QList>
#include <QString>

namespace ktc::gaming {
enum class Level { Info, Warning, Error };
enum class Event {
    Enabled, Disabled, GameStart, GameStop, AlreadyActive, Activate, Active, Unavailable,
    Conflict, Lost, Restore, Restored, Failed, GuardReady, GuardUnavailable, GuardReleased,
    Scan, Spike, Overlap, ProbeUnavailable, Stale
};

namespace log_limits {
// Version of each independent, language-neutral JSON line.
inline constexpr int schema = 1;
// The UI receives the most recent 200 transitions, in arrival order.
inline constexpr qsizetype entries = 200;
// Keep at most one MiB per file and one previous generation.
inline constexpr qint64 fileBytes = 1024 * 1024;
// Optional duration in milliseconds. Zero is a valid observation.
inline constexpr int noDuration = -1;
// Last millisecond in the four-digit UTC year range.
inline constexpr qint64 lastUtcMs = 253402300799999LL;
}

struct Entry {
    Level level;
    Event event;
    qint64 utcMs;
    int valueMs = log_limits::noDuration;
    bool operator==(const Entry &) const = default;
};

// Owned exclusively by the background worker. Do not pass free text or
// network identifiers to the journal. Only copy snapshots to the UI.
class Log final {
public:
    Log();
    ~Log() = default;
    Log(const Log &) = delete;
    Log &operator=(const Log &) = delete;
    // A valid record survives a disk error in RAM. False means it was not
    // confirmed on disk; do not loop or replay an uncertain write.
    [[nodiscard]] bool append(const Entry &entry);
    [[nodiscard]] QList<Entry> recent() const { return entries_; }
    [[nodiscard]] static QString path();
private:
    const QString base_;
    QList<Entry> entries_;
};
}
