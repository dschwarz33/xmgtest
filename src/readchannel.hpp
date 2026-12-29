#pragma once
#include "presentchannel.hpp"
#include <QJsonObject>
#include <array>
#include <functional>
#include <optional>
namespace ktc::detail {
// Read-only. Each sampler owns its channels. One in-flight request per channel.
struct Query {
    ReadGroup group;
    bool rpm=false, check=false, capabilities=false, rescan=false;
    // Local to the worker. An empty object is still an attempted tachometer read.
    std::optional<QJsonObject> prefetchedFans=std::nullopt;
};
using ReadHandler=std::function<QJsonObject(Query)>;
int serveReadings(const ReadHandler &handler);
int sensorWorker();
class ReadChannel final {
public:
    ReadChannel()=default;
    ReadChannel(const ReadChannel &)=delete;
    ReadChannel &operator=(const ReadChannel &)=delete;
    bool request(Query query);
    [[nodiscard]] QJsonObject receive(int waitMs=0);
    [[nodiscard]] QJsonObject receive(QDeadlineTimer deadline);
    [[nodiscard]] bool finishRetirement(QDeadlineTimer deadline={}) {
        return worker_.finishRetirement(deadline);
    }
    [[nodiscard]] bool busy() const {return startedUs_!=0;}
    // Snapshot on the sampler thread only. No polling, device access or advancement.
    [[nodiscard]] QJsonObject health() const;
    void invalidate();
private:
    // Each admitted request has exactly one final result, even for two-part RPM replies.
    enum class Result { Success, Cancelled, Timeout, Protocol, Transport, Start, Count };
    std::array<qint64,static_cast<std::size_t>(Result::Count)> outcomes_{};
    std::optional<Result> latest_;
    qint64 attempts_=0,lastUs_=-1,maxUs_=-1;
    qint64 lastWorkerUs_=-1,maxWorkerUs_=-1;
    qint64 earlyCompleted_=0,lastEarlyUs_=-1,maxEarlyUs_=-1;
    void record(Result result);
    void stop(Result reason);
    ReaderProcess worker_;
    quint64 seq_=0;
    qint64 startedUs_=0,retryUs_=0;
    // A split exchange requires exactly one early RPM packet before its final reply.
    enum class Phase { Single, EarlyRpm, Final };
    Phase phase_=Phase::Single;
};
}
