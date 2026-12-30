#pragma once
#include "appprofiles.hpp"
#include "oasis_curve.hpp"
#include <QMap>
#include <QUuid>

namespace ktc::modes {
// Preserve disk indices across layout changes. Visual order also decides ties.
enum Kind { Balanced, Saving, Gamer, Count };
inline constexpr std::array order{Gamer,Balanced,Saving};
// Per-mode process limit, matching the existing application rule budget.
inline constexpr int maxPrograms=apps::maxRules;
// Upper bound in bytes for profiles, curves, approvals and executable names.
inline constexpr int maxBytes=128*1024;
// File revisions introducing OASIS, per-mode return and all-app matching.
inline constexpr int oasisSchema=2,returnSchema=3,schema=4;
// Sentinel distinct from all persisted mode indices. Follow the global default.
inline constexpr int useDefault=-1;
struct External {
    QString target,preset;
    oasis_curve::Curve curve;
    bool operator==(const External &) const=default;
};
// Presets are identified by locale-independent keys. A custom curve is a
// frozen copy, never an indirect authorization for future edits.
[[nodiscard]] std::optional<oasis_curve::Curve> preset(const QString &key);
[[nodiscard]] QString externalLabel(const QString &key);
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
    std::optional<External> oasis{};
    int after=useDefault;
    bool requireAll=false;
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
struct Match {
    int selected;
    QStringList hits,otherModes;
    int returningFrom=useDefault;
    bool waiting=false;
};
[[nodiscard]] int returnMode(const Config &config,int selected);
// Owned by a single automatic session. Only complete, fresh scans advance it.
class RuleState final {
public:
    [[nodiscard]] Match observe(const Config &config,const QSet<QString> &found);
private:
    int lastMatched_=useDefault,misses_=0;
};
[[nodiscard]] Match resolve(const Config &config,const QSet<QString> &found);
[[nodiscard]] int choose(const Config &config,const QSet<QString> &found);
[[nodiscard]] QSet<QString> wanted(const Config &config);
// Callers keep the prior value if a locked, malformed or newer file is found.
[[nodiscard]] std::optional<Config> load();
[[nodiscard]] bool save(const Config &before,const Config &next);
}
