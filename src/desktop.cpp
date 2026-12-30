#include "desktop.hpp"
#include "language.hpp"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDBusConnection>
#include <QDBusServiceWatcher>
#include <QFrame>
#include <QLabel>
#include <QSettings>
#include <QVBoxLayout>

namespace ktc {
namespace {
QSettings preferences() {
    return QSettings(QSettings::IniFormat,QSettings::UserScope,"KeyTempControl","desktop");
}
QLabel *note(const QString &text,QVBoxLayout *layout,const char *role="sub") {
    auto *label=new QLabel(text);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setObjectName(role);
    layout->addWidget(label);
    return label;
}
QVBoxLayout *section(QVBoxLayout *parent,const QString &title) {
    auto *box=new QFrame;
    box->setObjectName("box");
    auto *column=new QVBoxLayout(box);
    note(title,column,"heading");
    parent->addWidget(box);
    return column;
}
}
Preferences Preferences::load() {
    auto store=preferences();
    store.setFallbacksEnabled(false);
    return {store.value("language").toString()=="en",store.value("closeToTray",true).toBool()};
}
bool Preferences::save() const {
    auto store=preferences();
    store.setFallbacksEnabled(false);
    store.setValue("language",english ? "en" : "de");
    store.setValue("closeToTray",closeToTray);
    store.sync();
    return store.status()==QSettings::NoError;
}

SettingsPage::SettingsPage(QWidget *fanOptions) {
    auto *layout=new QVBoxLayout(this);
    auto *general=section(layout,ui::tr("Sprache","Language"));
    auto *language=new QComboBox;
    language->setObjectName("language");
    language->addItem("Deutsch",false);
    language->addItem("English",true);
    language->setCurrentIndex(language->findData(saved.english));
    general->addWidget(language,0,Qt::AlignLeft);
    note(ui::tr("Änderungen gelten nach dem Beenden und erneuten Öffnen der App.",
                "Changes take effect after quitting and reopening the app."),general);
    auto *desktop=section(layout,ui::tr("Start und Schließen","Startup and closing"));
    desktop->addWidget(startup=new QCheckBox(ui::tr("Bei der Anmeldung im Infobereich starten",
                                                    "Start in the system tray at login")));
    startup->setObjectName("autostart");
    auto *close=new QCheckBox(ui::tr("Beim Schließen im Infobereich weiterlaufen",
                                      "Keep running in the system tray on close"));
    close->setObjectName("closeToTray");
    close->setChecked(saved.closeToTray);
    desktop->addWidget(close);
    trayStatus=note({},desktop);
    setTrayAvailable(QSystemTrayIcon::isSystemTrayAvailable());
    note(ui::tr("Die Sensorabfrage kann die NVIDIA-GPU auf Akku wach halten.",
                "Sensor polling can keep the NVIDIA GPU awake on battery."),desktop);
    auto *fans=section(layout,ui::tr("Automatische Lüftersteuerung","Automatic fan control"));
    note(ui::tr("Beim Hochfahren regelt das Mainboard. Nach der Anmeldung prüft XMG Thermik die gespeicherte Kurve, den Treiber und beide Lüfter.",
                "Firmware controls the fans at boot. After login XMG Thermik checks the saved curve, the driver and both fans."),fans);
    fans->addWidget(fanOptions);
    loginStatus=note(ui::tr("Diese Sitzung wurde manuell gestartet.","This session was started manually."),fans,"notice");
    loginStatus->setObjectName("loginStatus");
    auto *result=note({},layout,"notice");
    const auto persist=[this,language,close,result] {
        const Preferences next{language->currentData().toBool(),close->isChecked()};
        if (!next.save()) {
            language->setCurrentIndex(language->findData(saved.english));
            close->setChecked(saved.closeToTray);
            result->setText(ui::tr("Einstellungen konnten nicht gespeichert werden.","Could not save settings."));
            return;
        }
        saved=next;
        result->setText(saved.english==ui::english.load() ? ui::tr("Gespeichert.","Saved.") :
            QStringLiteral("Sprache nach App-Neustart aktiv. Language changes after an app restart."));
    };
    connect(language,&QComboBox::activated,this,persist);
    connect(close,&QCheckBox::clicked,this,persist);
    layout->addStretch();
}
void SettingsPage::setTrayAvailable(bool available) {
    trayStatus->setText(available ?
        ui::tr("Öffnen oder vollständig beenden über das Symbol im Infobereich.",
               "Use the tray icon to open the window or quit the app.") :
        ui::tr("Kein Infobereich verfügbar. Beim Schließen wird die App beendet.",
               "No system tray available. Closing the window quits the app."));
}
DesktopTray::DesktopTray(QWidget *window):QObject(window),owner(window) {
    icon.setIcon(qApp->windowIcon());
    icon.setToolTip(qApp->applicationName());
    menu.addAction(ui::tr("Öffnen","Open"),this,&DesktopTray::open);
    menu.addAction(ui::tr("Einstellungen","Settings"),this,&DesktopTray::settings);
    menu.addSeparator();
    menu.addAction(ui::tr("Beenden","Quit"),this,&DesktopTray::quit);
    icon.setContextMenu(&menu);
    connect(&icon,&QSystemTrayIcon::activated,this,[this](QSystemTrayIcon::ActivationReason reason) {
        if (reason==QSystemTrayIcon::Trigger || reason==QSystemTrayIcon::DoubleClick) emit open();
    });
    fallback.setSingleShot(true);
    connect(&fallback,&QTimer::timeout,this,[this] {
        const bool present=available();
        emit availabilityChanged(present);
        if (!present && owner->isHidden()) owner->showMinimized();
    });
    auto *watcher=new QDBusServiceWatcher("org.kde.StatusNotifierWatcher",QDBusConnection::sessionBus(),
                                          QDBusServiceWatcher::WatchForOwnerChange,this);
    connect(watcher,&QDBusServiceWatcher::serviceOwnerChanged,this,[this] {
        QTimer::singleShot(0,this,&DesktopTray::shellChanged);
    });
}
bool DesktopTray::available() const {
    return icon.isVisible() && !icon.icon().isNull() && QSystemTrayIcon::isSystemTrayAvailable();
}
bool DesktopTray::messagesAvailable() const {
    return available() && QSystemTrayIcon::supportsMessages();
}
bool DesktopTray::notify(const QString &title,const QString &message) {
    if (!messagesAvailable()) return false;
    icon.showMessage(title,message,QSystemTrayIcon::Information);
    return true;
}
void DesktopTray::shellChanged() {
    const bool present=available();
    if (!present && !fallback.isActive()) fallback.start(shellGrace);
    emit availabilityChanged(present);
}
void DesktopTray::start(bool login) {
    icon.show();
    if (login) fallback.start(shellGrace);
    shellChanged();
}
}
