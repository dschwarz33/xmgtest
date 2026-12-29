#pragma once

#include <QDialog>
#include <QFutureWatcher>
#include <QJsonObject>
#include <QStringList>

class QCheckBox;
class QLabel;
class QPushButton;
class QTabWidget;
class QTextBrowser;

namespace ktc {
// Number of leading hash characters shown for each stored reference.
inline constexpr qsizetype referenceIdPreviewLength=12;

// Translate known core messages for display only. Keep unknown diagnostics verbatim.
[[nodiscard]] QString benchmarkMessage(const QString &message);
[[nodiscard]] QString stepSummary(const QJsonObject &report);
// Render immutable run or comparison output as escaped Qt rich text.
[[nodiscard]] QString benchmarkReport(const QJsonObject &output);
class BenchmarkDialog final : public QDialog {
public:
    explicit BenchmarkDialog(QWidget *parent=nullptr);

protected:
    void done(int result) override;

private:
    QString capture, protocol;
    QStringList reference, current, degraded;
    QTabWidget *tabs;
    QCheckBox *paired;
    QLabel *status;
    QTextBrowser *report;
    QPushButton *run, *save, *freeze, *chooseDegraded, *clearDegraded;
    QFutureWatcher<QJsonObject> watcher;
    QJsonObject result;
    // The GUI owns exactly one chooser, evaluation or save transaction at a time.
    enum class Phase { Ready, Choosing, Evaluating, Superseded, Saving };
    Phase phase=Phase::Ready;
    void changed();
    void refresh();
    void launch();
    void saveJson();
    void saveReference();
    void chooseDestination(const QString &referenceReason, const QJsonObject &snapshot={});
    void finish();
};
} // namespace ktc
