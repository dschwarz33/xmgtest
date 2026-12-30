#pragma once
#include <QJsonObject>
#include <chrono>
#include <optional>

namespace ktc::thermal_notice {
// Per-source debounce in milliseconds. One cool interval ends a continuous
// episode. A longer quiet period prevents rapid flapping while gaming.
inline constexpr std::chrono::milliseconds clearPeriod=std::chrono::seconds{10};
inline constexpr std::chrono::milliseconds cooldown=std::chrono::minutes{5};
struct Options {
    bool processor=false,graphics=false;
    bool operator==(const Options &) const=default;
};
struct Alerts {
    bool amd=false,nvidia=false,intel=false;
    [[nodiscard]] bool any() const {return amd || nvidia || intel;}
};
// GUI-thread state. Accept only current samples from the local monitor.
class Filter final {
public:
    [[nodiscard]] Alerts observe(const QJsonObject &row,Options options,qint64 nowUs);
private:
    struct Episode {
        bool active=false;
        qint64 clearSince=-1,lastAlert=-1;
        bool advance(std::optional<bool> activeNow,qint64 at,bool gap);
    };
    qint64 lastUs_=-1;
    Episode amd_,gpu_;
    qint64 intelAlert_=-1;
};
}
