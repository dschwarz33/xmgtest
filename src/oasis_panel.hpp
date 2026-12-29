#pragma once
#include <QWidget>
#include <QJsonObject>
#include <functional>
#include <memory>

class QLabel;
namespace ktc {
// All calls are on the GUI thread. The existing Control owns the only
// helper process and reserves it before any prompt or automatic dispatch.
class OasisPanel final : public QWidget {
public:
    struct Host {
        std::function<bool(const QStringList &)> reserve;
        std::function<void()> dispatch;
        std::function<void()> release;
        std::function<void(bool)> monitoring{};
    };
    explicit OasisPanel(QWidget *parent,Host host);
    ~OasisPanel() override;
    void ready(bool available,bool reloadable);
    void dispatched(const QStringList &request);
    void finished(const QStringList &request,const QJsonObject &reply);
    void updateSample(const QJsonObject &sample,bool allowCommands=true);
    void shutdown();
    // GUI thread only. Snapshot the panel's own observations without invoking the helper.
    [[nodiscard]] QJsonObject consoleStatus() const;
    QLabel *feedback() const;
private:
    class State;
    std::unique_ptr<State> d;
};
}
