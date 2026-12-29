#pragma once
#include "oasis_curve_limits.h"

#include <QJsonObject>
#include <QString>
#include <optional>

namespace ktc::oasis_curve {
using Points=std::array<int,limits::temperatures.size()>;
struct Curve {
    Points fan=limits::balancedFan,pump=limits::balancedPump;
    bool operator==(const Curve &) const=default;
};
struct Duty {
    int fan{},pump{};
    bool operator==(const Duty &) const=default;
};
[[nodiscard]] bool valid(const Curve &curve);
[[nodiscard]] std::optional<Duty> preview(const Curve &curve,double celsius);
// A live row must have valid timestamps and metadata for both thermometers.
[[nodiscard]] std::optional<double> hottest(const QJsonObject &sample,qint64 nowUs);

// Single GUI-thread owner. Feed each new monitor row exactly once, including
// while waiting for an outstanding acknowledgment. A proposal may be dropped.
// A fresh proposal is required after an idle or busy period. No I/O is performed.
class Controller final {
public:
    [[nodiscard]] std::optional<Duty> update(const Curve &curve,const QJsonObject &sample,
                                              qint64 nowUs,qint64 bootMs);
    // Called at dispatch, synchronously with the update that produced the duty.
    // The owner handles transport failure, flow checks and complete loss of data.
    void sent(Duty duty,qint64 bootMs);
    [[nodiscard]] bool failed() const {return failure_;}
    void reset();
private:
    struct State {
        Curve curve;
        QString session,boot;
        qint64 segment{},seq{},sampleUs{},nowUs{},bootMs{},cpuUs{},gpuUs{};
        double previous{},latest{},held{},fan{},pump{};
    };
    std::optional<State> state_;
    std::optional<Duty> proposed_,last_;
    qint64 sentMs_=-1;
    bool failure_=false;
};
}
