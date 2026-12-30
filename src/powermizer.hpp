#pragma once

#include <QFutureWatcher>
#include <QWidget>
#include <atomic>
#include <memory>

class QComboBox;
class QLabel;
class QPushButton;

namespace ktc {
namespace powermizer {
// The GUI may withdraw work until the worker has committed the assignment.
enum class Phase { Checking, Committed, Closing };
// NV_CTRL_GPU_POWER_MIZER_MODE in NVIDIA's NVCtrl.h. This GPU exposes 0..2.
inline constexpr int unknown=-1, adaptive=0, performance=1, automatic=2;
inline constexpr bool supported(int mode) {
    return mode==adaptive || mode==performance || mode==automatic;
}

struct Result {
    int mode=unknown;
    QString note;
};
[[nodiscard]] int parse(const QByteArray &output);
struct Applied {
    int previous=unknown,selected=unknown;
    QString error;
    [[nodiscard]] bool changed() const {return supported(previous) && previous!=selected;}
};
// Worker only. Restore uses the exact value observed after our own write.
[[nodiscard]] Applied apply(int target,const std::shared_ptr<std::atomic<Phase>> &phase,
                            const QString &program="/usr/bin/nvidia-settings");
[[nodiscard]] QString restore(const Applied &state,const QString &program="/usr/bin/nvidia-settings");

// The actual caller owns ktc-cooling.lock for the full transaction. Always
// read back, even if the assignment timed out with an uncertain outcome.
template <class Read,class Assign>
[[nodiscard]] Result change(int expected,int target,Read read,Assign assign) {
    if (!supported(expected) || !supported(target) || target==expected)
        return {unknown,"Ungültige Auswahl. Bitte aktualisieren."};
    const int before=read();
    if (!supported(before)) return {unknown,"NVIDIA-Modus nicht lesbar. Keine Änderung."};
    if (before!=expected) return {before,"Modus extern geändert. Bitte erneut auswählen."};
    const bool sent=assign(target);
    const int after=read();
    if (!supported(after)) return {unknown,"Übernahme unbestätigt. NVIDIA-Modus erneut laden."};
    if (after!=target) return {after,"Treiber meldet einen anderen Modus."};
    if (!sent) return {after,"Zielmodus gelesen. Befehl nicht bestätigt."};
    return {after,"Übernahme vom Treiber bestätigt."};
}
}

class PowerMizer final : public QWidget {
public:
    explicit PowerMizer(QWidget *parent=nullptr,const QString &program={});
    ~PowerMizer() override;
    void shutdown();
    bool busy() const {return busy_;}
protected:
    void showEvent(QShowEvent *event) override;
private:
    QComboBox *modes_;
    QPushButton *apply_,*reload_;
    QLabel *note_;
    QFutureWatcher<powermizer::Result> job_;
    const QString program_;
    std::shared_ptr<std::atomic<powermizer::Phase>> phase_;
    int current_=powermizer::unknown;
    bool shown_=false, busy_=false;
    void refresh();
    void run(int target=powermizer::unknown);
};
}
