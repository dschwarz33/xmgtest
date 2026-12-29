#pragma once
#include "readchannel.hpp"
#include "readerlimits.h"

namespace ktc::detail {
// Private to one sampler. The only synchronous wait in passive operation is
// the bounded initial read. No cached reply authorizes START or a benchmark.
class BoardProbe final {
public:
    // Public millisecond budget retained for callers using integer Qt timeouts.
    static constexpr int primeBudgetMs=int(reader::primeBudget.count());
    void prime();
    void poll() { receive(0); }
    void prefetch(qint64 periodUs,bool rpm,bool capabilities=false,bool owned=false,bool rescan=false);
    // Collect the timestamped channels available at the sampling boundary.
    QJsonObject collect(QJsonObject *raw=nullptr,int budgetMs=0);
    void invalidate(const QJsonObject &replacement={});
    const QJsonObject &status() const {return status_;}
    [[nodiscard]] QJsonObject readerHealth() const {return channel_.health();}
private:
    ReadChannel channel_;
    std::optional<Query> afterRetirement_;
    QJsonObject status_,pending_,lastRpm_;
    bool owned_=false,deferred_=false;
    qint64 checkedUs_=0;
    void receive(int budgetMs);
};
}
