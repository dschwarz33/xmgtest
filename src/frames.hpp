#pragma once
#include "capture.hpp"

namespace ktc {
// Offset is the start of the MangoHud logger relative to the first KTC sample.
// No absolute time can be inferred from a classic CSV or its file name.
inline constexpr int maxFrameOffsetMs=24*60*60*millisecondsPerSecond;
// The comparison keeps only interval statistics and their source identity.
// Raw temperature, sensor and journal objects are needed only for export.
struct FrameInterval {
    qint64 count=0,lastUs=0,peakUs=0;
    double sum=0,peak=0;
};
struct FrameMapping {
    QJsonObject result;
    QByteArray fingerprint;
    std::vector<FrameInterval> intervals;
};
[[nodiscard]] FrameMapping mapFrames(const QString &path,const QByteArray &fingerprint,
                                      const QString &csvPath,qint64 offsetMs);
[[nodiscard]] QString saveFrameCopy(const QString &source,const QByteArray &fingerprint,
                                    const FrameMapping *mapping,const QString &destination);
[[nodiscard]] QJsonObject attachFrames(Capture &capture,const QString &csvPath,qint64 offsetMs);
[[nodiscard]] QJsonObject importFrames(const QString &capturePath,const QString &csvPath,
                                       qint64 offsetMs,const QString &outputDir={});
}
