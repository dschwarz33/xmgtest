#pragma once

#include "curve.hpp"
#include <QSet>
#include <QLockFile>
#include <QString>
#include <atomic>
#include <chrono>
#include <memory>
#include <optional>

namespace ktc::apps {
// The first private, versioned format of application profiles.
inline constexpr int schema=1;
// Cap the number of saved presets and the per-scan candidate set.
inline constexpr int maxRules=32;
// UTF-16 code units in display names and executable basenames.
inline constexpr int maxTitle=48,maxExecutable=128;
// Maximum encoded size in bytes, including escaped text and two fan channels.
inline constexpr qint64 maxBytes=64*1024;
// Limit /proc work per pass, including other users' numeric entries.
inline constexpr int processLimit=16384;
// Limit a /proc symlink or Wine argument prefix to one Linux path, in bytes.
inline constexpr int pathBytes=4096;
// Avoid continuous polling. A scan delayed by a full period is obsolete.
inline constexpr auto scanPeriod=std::chrono::milliseconds(3000);
// Ignore a single transient miss, e.g. while a launcher replaces a process.
inline constexpr int missesToRelease=2;
// PowerProfiles can hold only performance or power-saver. An empty string
// leaves the current system setting (including balanced) untouched.
struct Rule {
    QString title, executable, ac, battery;
    bool automatic=false;
    std::optional<curve::Curve> cooling;
    bool operator==(const Rule &) const=default;
};
using Rules=QList<Rule>;
[[nodiscard]] QString validate(const Rules &rules);
// Shared private directory for user profile rules and mode approvals.
[[nodiscard]] QString profileDirectory(bool create);
[[nodiscard]] std::optional<Rules> load(QString &error);
[[nodiscard]] QString save(const Rules &previous,const Rules &rules);
// Normalized, exact basenames. Linux remains case-sensitive. Both Steam
// binaries of PoE 2 share one key and also require the game directory.
[[nodiscard]] QString key(QString executable);
[[nodiscard]] bool validExecutable(const QString &name);
[[nodiscard]] QString identify(QString exe,QByteArray wineArgs={},QString cwd={});
struct Scan {
    qint64 startedMs=-1;
    QSet<QString> found;
    bool complete=false;
    [[nodiscard]] bool current(qint64 nowMs) const;
};
[[nodiscard]] Scan scan(QSet<QString> wanted);
[[nodiscard]] Scan running();
[[nodiscard]] int choose(const Rules &rules,const QSet<QString> &found,const QSet<QString> &suppressed);

// The transition to Committed is the cancellation boundary. No GUI object
// or user-controlled command line is passed to the worker.
enum class Phase { Checking, Committed, Withdrawn };
using Permit=std::shared_ptr<std::atomic<Phase>>;
class Lease;
struct Result {
    std::shared_ptr<Lease> lease;
    QString error;
    qint64 confirmedUs=-1;
};
[[nodiscard]] Result acquire(const QString &target,const QString &expected,const Permit &permit,qint64 startedMs,
                             std::shared_ptr<const QLockFile> pin,const QString &owner);
// Blocking worker APIs. The comparison holds performance only on a verified
// balanced baseline. A null lease means the unmodified side of the pair.
[[nodiscard]] Result acquireForComparison(const QString &owner,std::shared_ptr<const QLockFile> pin,
                                          const std::atomic_bool &stop);
[[nodiscard]] QString checkComparison(const QString &owner,const std::shared_ptr<Lease> &lease);
struct ReleaseResult {
    QString profile,error;
    qint64 confirmedUs=-1;
};
// This operation consumes the lease. Its private bus connection is also
// closed on cancellation or loss of the owner, without issuing a stale Set.
[[nodiscard]] ReleaseResult release(std::shared_ptr<Lease> lease);
[[nodiscard]] bool ownHold(const QJsonObject &provider,const std::shared_ptr<Lease> &lease);
}
