#pragma once
#include "oasis_curve.hpp"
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
    // The shell reparents this page into the top-level OASIS group.
    QWidget *logPage() const;
    void setModePriority(bool enabled);
    void ready(bool available,bool reloadable);
    void dispatched(const QStringList &request);
    void finished(const QStringList &request,const QJsonObject &reply);
    void updateSample(const QJsonObject &sample,bool allowCommands=true);
    // Start only on the exact retained binding authorized by the selected mode.
    [[nodiscard]] QString modeTarget() const;
    [[nodiscard]] oasis_curve::Curve draft() const;
    [[nodiscard]] bool startMode(const QString &target,const oasis_curve::Curve &curve);
    [[nodiscard]] bool modeOwned() const;
    void stopMode();
    void shutdown();
    // GUI thread only. Snapshot the panel's own observations without invoking the helper.
    [[nodiscard]] QJsonObject consoleStatus() const;
    QLabel *feedback() const;
private:
    [[nodiscard]] bool startChecked(const QString &target,const oasis_curve::Curve &curve,bool forMode);
    class State;
    std::unique_ptr<State> d;
};
}
