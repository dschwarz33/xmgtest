#pragma once
#include "home_tasks.hpp"
#include "app_update.hpp"
#include "home_usb.hpp"
#include <QFutureWatcher>
#include <QTimer>
#include <array>
#include <functional>
class QVBoxLayout;
class QLabel;
class QPushButton;
namespace ktc::center {class Shell;class Banner;}
namespace ktc::home {
class Metric;
// Workers receive independent callables and never capture the owning view.
struct Sources {
    Snapshot (*processes)()=collect;
    Inventory (*drives)()=inventory;
    usb::Result (*changeUsb)(const Volume &)=usb::change;
    StopResult (*stop)(const QList<Target> &)=stopTasks;
};
struct ApplicationStatus {
    QString name;
    bool busy=false;
    bool ready=false;
};
class View final:public QObject {
    Q_OBJECT
public:
    explicit View(center::Shell *shell,Sources sources={});
    QWidget *dashboard();
    QWidget *processes();
    QWidget *updates();
    QWidget *gamer();
    std::function<void()> manageProfiles;
    void visible(bool enabled);
    [[nodiscard]] bool usbBusy() const {return changingUsb_;}
    [[nodiscard]] bool actionBusy() const {return changingUsb_ || stopping_ || (update_ && update_->busy());}
    AppUpdate *updater() const {return update_;}
    void shutdown();
    void drainOnExit();
    void samples(const QJsonObject &row);
    void show(const QJsonObject &fresh,const QJsonObject &network,const QJsonObject &gaming,
              const QString &profile,const ApplicationStatus &app);
private slots:
    void driveEvent();
private:
    void poll();
    void scanDrives();
    void clearTasks();
    void expire();
    void displayDrives(const Inventory &drives);
    void changeUsb(const Volume &selected);
    void enableDriveActions();
    void enableStop();
    void requestStop();
    center::Shell *shell_;
    AppUpdate *update_=nullptr;
    const Sources sources_;
    center::Banner *banner_=nullptr;
    std::array<Metric*,4> metrics_{};
    QLabel *taskStatus_=nullptr,*count_=nullptr,*drives_=nullptr,*usb_=nullptr;
    QLabel *gamerState_=nullptr,*power_=nullptr,*fans_=nullptr,*wifi_=nullptr,*automation_=nullptr;
    QVBoxLayout *storage_=nullptr,*removable_=nullptr;
    QLabel *usbNotice_=nullptr;
    QString usbSubject_;
    QPushButton *refresh_=nullptr;
    QPushButton *stop_=nullptr;
    QLabel *outcome_=nullptr;
    QFutureWatcher<StopResult> stopJob_;
    Tasks summary_{true},all_{false};
    QFutureWatcher<Snapshot> processes_;
    QFutureWatcher<Inventory> inventory_;
    QFutureWatcher<usb::Result> usbJob_;
    QTimer periodic_,expireTasks_,expireDrives_;
    QTimer hotplug_,clearNotice_,clickGuard_;
    Snapshot last_;
    sample_clock::Stamp disksAt_,scanStarted_;
    quint64 generation_=0,processGeneration_=0,diskGeneration_=0;
    bool running_=false,showDisks_=false,closing_=false,processBusy_=false,diskBusy_=false;
    bool changingUsb_=false,stopping_=false;
};
}
