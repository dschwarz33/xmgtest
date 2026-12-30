#pragma once
#include <QMenu>
#include <QSystemTrayIcon>
#include <QTimer>
#include <chrono>

class QCheckBox;
class QLabel;
namespace ktc {
struct Preferences final {
    bool english=false;
    bool closeToTray=true;
    static Preferences load();
    [[nodiscard]] bool save() const;
};

class SettingsPage final : public QWidget {
public:
    explicit SettingsPage(QWidget *fanOptions);
    QCheckBox *startup;
    QLabel *loginStatus;
    void setTrayAvailable(bool available);
    bool keepRunning() const { return saved.closeToTray; }
private:
    Preferences saved=Preferences::load();
    QLabel *trayStatus;
};

class DesktopTray final : public QObject {
    Q_OBJECT
public:
    explicit DesktopTray(QWidget *window);
    void start(bool login);
    bool available() const;
    [[nodiscard]] bool messagesAvailable() const;
    [[nodiscard]] bool notify(const QString &title,const QString &message);
    // Never strand a hidden application if the shell has no tray.
    static bool hideOnClose(bool enabled,bool present,bool explicitQuit,bool sessionEnd) {
        return enabled && present && !explicitQuit && !sessionEnd;
    }
signals:
    void open();
    void settings();
    void quit();
    void availabilityChanged(bool available);
private:
    // Give the Plasma shell time to register its service at login or after a restart.
    static constexpr auto shellGrace=std::chrono::seconds{15};
    QMenu menu;
    QSystemTrayIcon icon;
    QTimer fallback;
    QWidget *owner;
    void shellChanged();
};
}
