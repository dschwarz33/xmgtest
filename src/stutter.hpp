#pragma once
#include "records.hpp"
#include <deque>

namespace ktc {
// One detector per stream. Only a bounded window and the first few examples are kept.
class StutterDetector final {
public:
    // Returns a single event at the start of a disturbance, otherwise {}.
    [[nodiscard]] QJsonObject push(const QJsonObject &row);
    [[nodiscard]] QJsonObject summary() const;
private:
    struct Point { qint64 at; double fps; };
    std::deque<Point> history_;
    QJsonObject previous_;
    QJsonArray examples_;
    qint64 valid_=0,evaluated_=0,incidents_=0,clocks_=0,low_=0;
    QJsonObject lastGap_;
    qint64 resumedGaps_=0;
    double longestResumedMs_=0;
    int recoveryLeft_=0;
};
[[nodiscard]] QJsonObject gameplaySummary(const Samples &rows);
}
