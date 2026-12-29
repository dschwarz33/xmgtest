#pragma once
#include <QJsonObject>
#include <QJsonArray>
#include <memory>
#include "tunedconfig.hpp"
namespace ktc::energy {
// Worker-only snapshots. Requests target unique owners and never activate services.
[[nodiscard]] QJsonObject readSystem();
[[nodiscard]] QJsonObject readProvider(const QString &owner);
[[nodiscard]] QJsonObject captureBefore();
// Publish a command boundary only, never invoke I/O or GUI code from this call.
void publishRequest(const QJsonObject &request);
// Resolve expectations only for an identified provider and a known supply.
void verify(QJsonObject &state,const QJsonObject &policy,const QJsonValue &ac,
            const tuned::Snapshot &config);
class Observer final {
public:
    Observer();
    ~Observer();
    void start(bool asynchronous);
    [[nodiscard]] bool initialized() const;
    void reset();
    void refresh();
    // Only for callers that already perform a synchronous profile read.
    [[nodiscard]] QJsonObject readNow();
    [[nodiscard]] QJsonObject current() const;
    void append(QJsonObject &sample,QJsonArray &events,bool resumed);
private:
    struct State;
    std::unique_ptr<State> d;
};
}
