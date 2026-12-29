#pragma once
#include "curve.hpp"
#include <functional>

namespace ktc {
// One session and its file descriptor belong to the monitor thread.
// No method can start control except an explicit start() call.
class FanSession final {
public:
    FanSession()=default;
    ~FanSession();
    FanSession(const FanSession &)=delete;
    FanSession &operator=(const FanSession &)=delete;

    [[nodiscard]] bool start(curve::Layout layout=curve::Layout::Standard);
    // commit is the single dispatch decision after GET and any capability
    // checks. It must release all locks before returning to the device path.
    [[nodiscard]] bool start(curve::Layout layout,qint64 requestedAtBootMs,
                             const std::function<bool()> &cancelled,
                             const std::function<bool()> &commit={});
    // A cancelled handoff may have reached the controller before its reply.
    [[nodiscard]] bool hadControl() const { return hadControl_; }
    // A later CHECK can confirm firmware control even after the lease was lost.
    [[nodiscard]] bool stoppedByOwner() const { return stoppedByOwner_; }
    [[nodiscard]] bool update(curve::Duty duty);
    [[nodiscard]] bool stop();
    [[nodiscard]] bool active() const { return fd_>=0; }
    [[nodiscard]] std::optional<curve::Duty> confirmed() const {return confirmed_;}
    [[nodiscard]] std::optional<int> quietEcC() const {return quietEcC_;}
    [[nodiscard]] QString message() const { return message_; }
    // Source of truth for GUI, trace and interprocess gate after a handoff.
    // Empty before a transition or when preflight failed without a START.
    [[nodiscard]] QJsonObject lastProbe() const {return lastProbe_;}
private:
    bool abortSession(const QString &reason);
    int fd_=-1;
    bool hadControl_=false;
    bool stoppedByOwner_=false;
    curve::Layout layout_=curve::Layout::Standard;
    std::optional<curve::Duty> confirmed_;
    std::optional<int> quietEcC_;
    QString message_;
    QJsonObject lastProbe_;
};

enum class Capabilities { Skip, Read };
// A background reader may skip a busy driver. A direct probe for a
// deliberate transition must obtain the serialized controller reply.
// Only the isolated sensor worker can wait briefly between nonblocking
// CHECK attempts. Shutdown and owner handshakes never use this path.
enum class StatusAccess { Direct, Background, SensorWorker };
// Passive GET only describes kernel ownership. It cannot prove who currently
// controls the EC, even when no error was previously recorded.
[[nodiscard]] bool confirmedMainboard(const QJsonObject &status);
[[nodiscard]] QJsonObject fanControlStatus(bool probe=false,Capabilities capabilities=Capabilities::Skip,
                                          StatusAccess access=StatusAccess::Direct);
}
