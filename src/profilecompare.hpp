#pragma once
#include "records.hpp"
#include "profilecompare_limits.h"
#include <atomic>
#include <functional>

namespace ktc::comparison {
using Progress=std::function<void(const QJsonObject &)>;
struct Plan {
    QString owner,tunedOwner,a,b,workload,setup;
    QString config;
    int pairs=standardPairs;
    bool operator==(const Plan &) const=default;
};
struct Preview {
    Plan plan;
    QString error,description;
};
// Worker-only operations. Preview and import never change a profile or start work.
[[nodiscard]] Preview inspect();
[[nodiscard]] bool usablePolicies(const QJsonObject &snapshot);
[[nodiscard]] QJsonObject run(const Plan &,const QString &folder,const std::atomic_bool &,
                              const Progress &,const std::function<void()> &seal);
[[nodiscard]] QJsonObject importFolder(const QString &folder,const QString &a,const QString &b);
// Aggregate one complete recording. The measurement window is identical to
// benchmark(), while game clips contain only the timed, post-warmup frames.
[[nodiscard]] QJsonObject extract(const Samples &,const QJsonObject &host,const QJsonObject &protocol,
                                  const QJsonObject &assessment);
[[nodiscard]] QJsonObject statistics(QList<QJsonObject> runs,const QString &a,const QString &b);

// The driver owns no hardware. The caller supplies one lease and lock
// lifetime; returnToBaseline always runs after an attempted acquisition.
struct Operations {
    std::function<QJsonObject()> read;
    std::function<QString(bool)> enter;
    std::function<QJsonObject(bool,int)> trial;
    std::function<QString()> returnToBaseline;
};
[[nodiscard]] QJsonObject sequence(const Plan &,const Operations &,const std::atomic_bool &,
                                   const std::function<void()> &seal);
}
