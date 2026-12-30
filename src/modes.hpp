#pragma once
#include "appprofiles.hpp"
#include <QMap>
#include <QUuid>

namespace ktc::modes {
// Stable indices on disk and in the overview. Higher indices win a tie.
enum Kind { Balanced, Performance, Gamer, Count };
// Per-mode process limit, matching the existing application rule budget.
inline constexpr int maxPrograms=apps::maxRules;
// Upper bound in bytes for profiles, curves, approvals and executable names.
inline constexpr int maxBytes=128*1024;
// A new layout of the persisted approvals requires an explicit migration.
inline constexpr int schema=1;
struct Power {
    QString fedora;
    // Empty values follow the Fedora mapping. Named TuneD choices pin it.
    QString amdAc,amdBattery;
    int nvidia=-1;
    bool operator==(const Power &) const=default;
};
struct Mode {
    QString power,fan;
    QStringList programs;
    bool network=false,switchWifi=false,probe=true,guard=false;
    QUuid wifi;
    bool operator==(const Mode &) const=default;
};
struct Config {
    QMap<QString,Power> powers;
    QMap<QString,curve::Curve> curves;
    std::array<Mode,Count> modes;
    int fallback=Balanced;
    bool automatic=false;
    bool operator==(const Config &) const=default;
};
[[nodiscard]] QString name(int kind);
[[nodiscard]] Config defaults();
[[nodiscard]] bool validName(const QString &name);
[[nodiscard]] bool valid(const Config &config);
[[nodiscard]] int choose(const Config &config,const QSet<QString> &found);
[[nodiscard]] QSet<QString> wanted(const Config &config);
// Callers keep the prior value if a locked, malformed or newer file is found.
[[nodiscard]] std::optional<Config> load();
[[nodiscard]] bool save(const Config &before,const Config &next);
}
