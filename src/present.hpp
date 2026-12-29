#pragma once
#include <QJsonObject>
#include <memory>

namespace ktc {
// Both binaries run the same private worker before initializing the GUI.
inline constexpr char presentWorkerArg[]="--ktc-present-worker";
int presentWorker();
// Optional private X11 connection. Never hooks into Wine or the game's address space.
class Present final {
    struct Impl;
    std::unique_ptr<Impl> impl;
public:
    Present();
    ~Present();
    void append(QJsonObject &sample);
};
}
