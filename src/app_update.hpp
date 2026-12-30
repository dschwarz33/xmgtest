#pragma once
#include <QElapsedTimer>
#include <QProcess>
#include <QTimer>
#include <functional>
class QLabel;
class QDialog;
class QProgressBar;
class QPlainTextEdit;
class QPushButton;
class QVBoxLayout;
class QCheckBox;

namespace ktc::home {
namespace update_limits {
// UI refresh period for elapsed time and last progress, in seconds.
inline constexpr auto progressTick=std::chrono::seconds{1};
// Grace period on forced session shutdown for worker cleanup, in milliseconds.
inline constexpr auto cleanup=std::chrono::milliseconds{3000};
// Bound the newline-delimited JSON messages from the embedded worker in bytes.
inline constexpr int messageBytes=8192;
// Bound the number of untrusted plain-text release notes displayed per check.
inline constexpr int maxNotes=40;
}

class AppUpdate final:public QObject {
public:
    explicit AppUpdate(QVBoxLayout *panel,QByteArray worker={});
    void startup();
    void failedShutdown();
    void shutdown();
    void drainOnExit();
    [[nodiscard]] bool busy() const;
    [[nodiscard]] bool installing() const {return phase_==Phase::Installing;}
    // The quit request follows the ordinary GUI shutdown path. The file
    // transaction starts only after all hardware users report a clean exit.
    std::function<void()> requestQuit;
    std::function<bool()> pendingWork;
    std::function<void(const QString &)> notify;
    bool commit(std::function<void(QString)> finished);
private:
    enum class Phase { Idle, Checking, Confirming, Preparing, Ready, Cancelling, Installing, Installed };
    void check();
    void prepare();
    void start(const QStringList &arguments);
    void cancel();
    void refresh();
    void read();
    void finish(bool success);
    void progress();
    void requestInstall();
    void showUpdater();
    QProcess process_;
    QTimer ticker_;
    QElapsedTimer elapsed_;
    qint64 last_=0;
    QByteArray worker_;
    QString candidate_,sha_,stage_,failure_,localNotes_;
    QPushButton *check_,*apply_,*cancel_;
    QCheckBox *automatic_;
    QLabel *status_,*timing_,*step_,*time_,*changesTitle_;
    QPlainTextEdit *changes_;
    QStringList notes_;
    QDialog *window_;
    QProgressBar *bar_;
    QPushButton *stop_,*retry_;
    Phase phase_=Phase::Idle;
    bool closing_=false,armed_=false,installed_=false,waiting_=false;
    std::function<void(QString)> finished_;
};
}
