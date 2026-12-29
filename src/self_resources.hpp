#pragma once
#include "self_resources_limits.h"
#include "sampleclock.hpp"
#include <QByteArray>
#include <QJsonObject>
#include <array>

namespace ktc {
// A single owner polls an independent copy. Publishing it transfers all baselines
// together. snapshot() never opens procfs or changes those baselines.
class SelfResources final {
public:
    SelfResources();
    void poll();
    [[nodiscard]] QJsonObject snapshot() const;
    // Missing process data has the same keys as a complete reading, all null.
    [[nodiscard]] static QJsonObject emptyValues();

    // In-process test seam. Function pointers are non-owning and copyable.
    using Stamp=sample_clock::Stamp;
    // The owner schedules the next poll from the actual reading, not mailbox delivery.
    [[nodiscard]] Stamp sampledAt() const {return sampled_;}
    struct Reading {qint64 cpuUs=-1;QByteArray status,io;};
    SelfResources(Stamp (&now)(),Reading (&read)()):now_(&now),read_(&read) {}
private:
    Stamp (*now_)();
    Reading (*read_)();
    Stamp sampled_;
    qint64 cpuUs_=-1,written_=-1;
    struct Memory {qint64 monoUs=-1,kib=-1;};
    std::array<Memory,self_limits::historyPoints> history_{};
    QJsonObject values_;
    void updateMemory(qint64 kib,bool contiguous);
};
}
