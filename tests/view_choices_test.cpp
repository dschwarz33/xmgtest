#include "view_choices.hpp"
#include <QApplication>
#include <QSignalBlocker>
#include <QTemporaryDir>
#include <cassert>

int main(int argc,char **argv) {
    QTemporaryDir tmp;
    assert(tmp.isValid());
    qputenv("HOME",tmp.path().toUtf8());
    qputenv("XDG_CONFIG_HOME",tmp.path().toUtf8());
    QApplication app(argc,argv);
    using ui::ViewChoice;
    QSettings values(QSettings::IniFormat,QSettings::UserScope,"KeyTempControl","desktop");
    {
        QSpinBox before;
        before.setRange(0,120);
        ViewChoice::remember(&before,"before");
        for (int n=1;n<=60;++n) before.setValue(n);
        assert(!values.contains("views-v1/before"));
        const QSignalBlocker console(before);
        before.setValue(30);
        QComboBox mode;
        mode.addItems({"CPU","GPU"});
        ViewChoice::remember(&mode,"mode");
        mode.setCurrentIndex(1);
        mode.activated(1);
        mode.setCurrentIndex(0);
        QCheckBox smoke;
        ViewChoice::remember(&smoke,"smoke");
        smoke.click();
    }
    {
        QSpinBox before;
        ViewChoice::remember(&before,"before");
        assert(before.value()==60);
        QComboBox mode;
        mode.addItems({"CPU","GPU"});
        ViewChoice::remember(&mode,"mode");
        assert(mode.currentIndex()==1);
        QCheckBox smoke;
        ViewChoice::remember(&smoke,"smoke");
        assert(smoke.isChecked());
        before.setValue(39);
        QTimer::singleShot(std::chrono::seconds{1},&app,&QCoreApplication::quit);
        app.exec();
        values.sync();
        assert(values.value("views-v1/before").toInt()==39);
    }
    for (const QString text:{"-1","1.5","2000","unknown","0x01"}) {
        values.setValue("views-v1/mode",text);
        values.sync();
        QComboBox mode;
        mode.addItems({"CPU","GPU"});
        ViewChoice::remember(&mode,"mode");
        assert(mode.currentIndex()==0);
    }
    assert(values.status()==QSettings::NoError);
}
