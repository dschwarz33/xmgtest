#pragma once

#include "fanclient.hpp"
#include "fanlimits.h"
#include "sampleclock.hpp"
#include <QLockFile>
#include <QStandardPaths>
#include <memory>

namespace ktc::detail {
// Owned by the monitor thread. No automatic retry, including after resume.
class MonitorGate final {
    std::shared_ptr<QLockFile> lock_;
    qint64 minimumBootUs_=-1,minimumMonoUs_=-1;
public:
    static qint64 bootMs() { return sample_clock::bootMs(); }
    [[nodiscard]] bool held() const { return bool(lock_); }
    // The owner never calls unlock. A concurrent transaction can retain the
    // exact lock until its own acknowledgement, even if firmware takes over.
    [[nodiscard]] std::shared_ptr<const QLockFile> pin() const {return lock_;}
    [[nodiscard]] QString acquire(qint64 requestedAtMs) {
        if (lock_) return "Die Rückgabe der Lüfter an das Mainboard ist noch nicht bestätigt.";
        const auto runtime=QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
        if (runtime.isEmpty()) return "Kein Laufzeitverzeichnis für die Lüftersperre.";
        lock_=std::make_shared<QLockFile>(runtime+"/ktc-cooling.lock");
        lock_->setStaleLockTime(0);
        if (!lock_->tryLock(0)) {
            const bool busy=lock_->error()==QLockFile::LockFailedError;
            lock_.reset();
            return busy ? "Keine Übernahme. Ein Messlauf oder eine andere Steuerung ist aktiv. Bei Bedarf erneut anfordern."
                        : "Keine Übernahme. Die Lüftersperre ist nicht verfügbar.";
        }
        // CLOCK_BOOTTIME also counts time asleep, unlike the sample clock.
        requireFreshCheck();
        const auto now=sample_clock::millis(minimumBootUs_);
        if (minimumMonoUs_<0 || !fan_limits::timely(requestedAtMs,now)) {
            lock_.reset();
            return "Die Anfrage ist abgelaufen. Bitte die Lüftersteuerung erneut bestätigen.";
        }
        return {};
    }
    // A failed handoff invalidates even a recently started background CHECK.
    void requireFreshCheck() {
        minimumBootUs_=sample_clock::readUs(CLOCK_BOOTTIME);
        minimumMonoUs_=sample_clock::readUs(CLOCK_MONOTONIC);
    }
    // Only called after the session descriptor has been closed. The kernel
    // may still be retrying a handoff. Passive GET cannot confirm it.
    bool releaseIfReturned(const QJsonObject &status) {
        if (!lock_ || !confirmedMainboard(status)) return false;
        if (minimumBootUs_<0 || minimumMonoUs_<0) {
            requireFreshCheck();
            return false;
        }
        if (status.value("boot_us").toInteger(-1)<minimumBootUs_ ||
            status.value("mono_us").toInteger(-1)<minimumMonoUs_) return false;
        lock_.reset();
        return true;
    }
};
}
