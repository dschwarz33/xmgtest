#include "desktop.hpp"
#include "notice_page.hpp"
#include "telemetry.hpp"
#include <QPushButton>
#include "language.hpp"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QTemporaryDir>
#include <cassert>

int main(int argc,char **argv) {
    QTemporaryDir dir;
    assert(dir.isValid());
    qputenv("XDG_CONFIG_HOME",dir.path().toUtf8());
    QApplication app(argc,argv);
    using namespace ktc;
    assert(Preferences::load().closeToTray && !Preferences::load().english);
    NoticePage notices;
    auto *cpu=notices.findChild<QCheckBox *>("notifyProcessor");
    auto *gpu=notices.findChild<QCheckBox *>("notifyGraphics");
    auto *test=notices.findChild<QPushButton *>("testNotification");
    assert(!cpu->isChecked() && !gpu->isChecked() && !test->isEnabled());
    int sent=0;
    notices.notify=[&](const QString &title,const QString &body){
        assert(title.contains("Test") && !body.isEmpty());
        ++sent;
        return true;
    };
    cpu->click();
    notices.setAvailable(true);
    test->click();
    notices.setAvailable(false);
    test->click();
    assert(sent==1);
    NoticePage saved;
    assert(saved.findChild<QCheckBox *>("notifyProcessor")->isChecked());
    assert(!saved.findChild<QCheckBox *>("notifyGraphics")->isChecked());
    saved.setAvailable(true);
    saved.findChild<QCheckBox *>("notifyGraphics")->click();
    saved.notify=[&](const QString &title,const QString &body) {
        assert(title.contains("Temperatur") && body.contains("AMD") && body.contains("NVIDIA"));
        ++sent;
        return true;
    };
    const auto now=monotonicUs();
    const auto field=[&](const char *unit){
        return QJsonObject{{"unit",unit},{"source","test"},{"state","valid"},{"mono_us",now},{"age_ms",0}};
    };
    const QJsonObject alert{{"schema",telemetrySchema},{"mono_us",now},{"amd_status",16},{"gpu_thermal",true},
                            {"quality",QJsonObject{{"amd_status",field("bitmask")},{"gpu_thermal",field("bool")}}}};
    saved.observe(alert);
    saved.observe(alert);
    assert(sent==2);
    SettingsPage settings(new QWidget);
    auto *close=settings.findChild<QCheckBox *>("closeToTray");
    auto *language=settings.findChild<QComboBox *>("language");
    assert(close && close->isChecked() && language);
    close->click();
    assert(!settings.keepRunning() && !Preferences::load().closeToTray);
    language->setCurrentIndex(language->findData(true));
    emit language->activated(language->currentIndex());
    assert(Preferences::load().english && !ui::english);
    ui::english=true;
    SettingsPage next(new QWidget);
    assert(next.startup->text().contains("tray") && !next.keepRunning());
    using Tray=DesktopTray;
    // Exercise the actual menu signals without registering a visible tray icon.
    QWidget window;
    Tray tray(&window);
    int opens=0,preferences=0,quits=0;
    QObject::connect(&tray,&Tray::open,[&]{++opens;});
    QObject::connect(&tray,&Tray::settings,[&]{++preferences;});
    QObject::connect(&tray,&Tray::quit,[&]{++quits;});
    for (auto *widget:QApplication::topLevelWidgets()) {
        auto *menu=qobject_cast<QMenu *>(widget);
        if (!menu) continue;
        for (auto *action:menu->actions())
            if (action->text()=="Open" || action->text()=="Settings" || action->text()=="Quit")
                action->trigger();
    }
    assert(opens==1 && preferences==1 && quits==1);
    assert(!tray.available() && window.isHidden());
    assert(Tray::hideOnClose(true,true,false,false));
    assert(!Tray::hideOnClose(false,true,false,false));
    assert(!Tray::hideOnClose(true,false,false,false));
    assert(!Tray::hideOnClose(true,true,true,false));
    assert(!Tray::hideOnClose(true,true,false,true));
}
