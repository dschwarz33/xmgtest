#pragma once

#include <QJsonObject>
#include <QList>
#include <QWidget>
#include <memory>

namespace ktc::netdiag {

// GUI-thread only. Samples carry public role data. The gateway preview belongs
// exclusively to the controlling window and never enters the chart or replay.
class NetworkView final : public QWidget {
    Q_OBJECT
public:
    explicit NetworkView(QWidget *parent=nullptr);
    ~NetworkView() override;
    void updateSample(const QJsonObject &sample);
    void setControl(bool local);
    void setReplay(bool enabled);
    // Replay-only. The caller supplies the rows through the cursor with
    // unavailable or unaligned system fields removed. Only the last is rendered.
    void replayRange(const QList<QJsonObject> &rows);
    void setGateway(const QString &gateway,quint64 epoch);
    // Synchronous hand-off only. Completion requires a subsequent snapshot
    // acknowledging at least this command number from the owning session.
    void accepted(bool ok,quint64 command=0);
signals:
    void startRequested(quint64 epoch,QString gateway,QString reference);
    void stopRequested();
    void markRequested();
protected:
    void showEvent(QShowEvent *event) override;
private:
    class State;
    std::unique_ptr<State> state_;
    void ingest(const QJsonObject &sample);
    void preview();
    void requestStop();
    void render();
};
}
