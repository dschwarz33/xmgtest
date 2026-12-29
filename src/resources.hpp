#pragma once
#include <QJsonObject>
#include <QString>
#include <array>
#include <vector>

namespace ktc {
// Per-collector counters. Paths may be redirected only by in-process tests.
class SystemResources final {
public:
    explicit SystemResources(QString procRoot="/proc",QString supplies="/sys/class/power_supply");
    QString supplyName(bool mains) const;
    void append(QJsonObject &sample, QJsonObject &states, bool resumed, QJsonObject *timestamps=nullptr);
private:
    QString proc_,supplies_,ac_,battery_;
    enum Field : size_t {User,Nice,System,Idle,IoWait,Irq,SoftIrq,Steal,Count};
    struct Counters {
        std::array<quint64,Count> ticks{};
        bool valid=false;
    };
    Counters total_;
    std::vector<Counters> cpus_;
    void cpuLoad(QJsonObject &sample,QJsonObject &states,bool resumed);
    qint64 scanAt_=0;
    void scan();
};
}
