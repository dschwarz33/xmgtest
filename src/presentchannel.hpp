#pragma once
#include "readerlimits.h"
#include <QDeadlineTimer>
#include <QJsonObject>
#include <functional>
#include <sys/types.h>

namespace ktc::detail {
bool isWorkerChannel();
int serveFrames(const std::function<void(QJsonObject &)> &poll);

struct ReaderSlot;

// One sampler owns the socket and child until close() transfers a delayed
// exit to the process-wide reaper. Only that owner can signal the child.
class ReaderProcess final {
public:
    ReaderProcess()=default;
    ~ReaderProcess();
    ReaderProcess(const ReaderProcess &)=delete;
    ReaderProcess &operator=(const ReaderProcess &)=delete;
    [[nodiscard]] bool start(ReadGroup group);
    [[nodiscard]] int socket() const {return socket_;}
    void cancel();
    [[nodiscard]] bool finishRetirement(QDeadlineTimer deadline={});
    void close();
private:
    int socket_=-1;
    pid_t child_=-1;
    ReaderSlot *slot_=nullptr;
};
}
