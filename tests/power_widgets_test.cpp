#include "center_shell.hpp"
#include "power_presets.hpp"
#include "power_strip.hpp"
#include "quality.hpp"
#include "telemetry.hpp"
#include <QApplication>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QTemporaryDir>
#include <QThread>
#include <QVBoxLayout>
#include <cassert>

namespace {
using namespace ktc;
void waitFor(auto check) {
    QElapsedTimer clock;
    clock.start();
    while (!check()) {
        assert(clock.elapsed()<5000);
        QCoreApplication::processEvents();
        QThread::msleep(5);
    }
}
QJsonObject row(int ms,double cpu,double gpu,int segment=0) {
    const auto now=qint64(ms)*1000;
    const QJsonObject q{{"state","valid"},{"source","test"},{"unit","W"},{"mono_us",now},{"age_ms",0}};
    return {{"schema",telemetrySchema},{"mono_us",now},{"elapsed_ms",ms},{"segment",segment},
            {"cpu_w",cpu},{"gpu_w",gpu},{"quality",QJsonObject{{"cpu_w",q},{"gpu_w",q}}}};
}
void checkReadings(PowerStrip &strip) {
    const auto value=[&](const char *id){return strip.findChild<QLabel *>(id)->text();};
    const auto show=[&](const QJsonObject &s){strip.append(s);strip.present(s);};
    show(row(500,80,140));
    assert(value("wattsCombined")=="220.0 W");
    show(row(1000,50,100));
    assert(value("wattsCombined")=="150.0 W" && value("wattsCombinedPeak").contains("220.0 W"));
    auto partial=row(1500,100,150);
    auto q=partial["quality"].toObject();
    q.remove("cpu_w");
    partial["quality"]=q;
    show(partial);
    assert(value("wattsCpu")=="—" && value("wattsCombined")=="—" && value("wattsGpu")=="150.0 W");
    show(row(2000,0,0));
    // The highest combined sample must not add peaks from different rows.
    assert(value("wattsCombined")=="0.0 W" && value("wattsCombinedPeak").contains("220.0 W"));
    show(row(31000,5,20));
    assert(value("wattsCombinedPeak").contains("150.0 W"));
    show(row(31500,8,2,1));
    assert(value("wattsCombinedPeak").contains("10.0 W"));
    int expired=0;
    strip.present(quality::liveView(row(31500,8,2,1),expired));
    assert(value("wattsCpu")=="—" && !value("wattsCombinedPeak").contains("10.0 W"));
    show(row(500,-1,50,2));
    assert(value("wattsCombined")=="—");
    show(row(1000,20,30,2));
    assert(value("wattsCombinedPeak").contains("50.0 W"));
}
void checkProfiles(PowerPresets &card) {
    const auto button=[&](const char *id){return card.findChild<QPushButton *>(id);};
    auto *choice=card.findChild<QComboBox *>("powerPreview");
    auto *remove=button("deletePower");
    const auto base=modes::defaults();
    assert(modes::load()==base && choice->count()==3);
    choice->setCurrentText("Performance");
    assert(card.findChild<QLabel *>("previewFedora")->text()=="Leistung");
    assert(card.findChild<QLabel *>("previewUsage")->text()=="Gamer");
    assert(!remove->isEnabled() && modes::load()==base);
    card.setLocked(true);
    card.showActive("Gamer","Performance");
    assert(!button("editEnergy")->isEnabled() && !button("newPower")->isEnabled() && !button("copyPower")->isEnabled());
    assert(card.findChild<QLabel *>("notice")->text().contains("Gamer"));
    card.showActive({},{});
    card.setLocked(false);
    const auto form=[&](const char *id) {
        button(id)->click();
        auto *dialog=QApplication::activeModalWidget();
        assert(dialog);
        auto *save=dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save);
        waitFor([&]{return save->isEnabled();});
        return std::pair{dialog,save};
    };
    auto [fresh,create]=form("newPower");
    assert(create->isEnabled());
    button("newPower")->click();
    assert(fresh==QApplication::activeModalWidget());
    card.setLocked(true);
    assert(!fresh->isVisible() && modes::load()==base);
    card.setLocked(false);
    auto [copy,commit]=form("copyPower");
    auto *name=copy->findChild<QLineEdit *>("energyName");
    assert(name->text()=="Performance – Kopie");
    assert(copy->findChild<QComboBox *>("modeFedora")->currentData()=="performance");
    name->setText("Performance");
    commit->click();
    assert(copy->isVisible() && modes::load()==base);
    name->setText("Race");
    commit->click();
    auto stored=modes::load().value();
    assert(stored.powers["Race"]==base.powers["Performance"] && choice->currentText()=="Race");
    assert(remove->isEnabled() && stored.modes==base.modes);
    auto [edit,save]=form("editEnergy");
    assert(edit->findChild<QLineEdit *>("energyName")->isReadOnly());
    auto *gpu=edit->findChild<QComboBox *>("modeGpu");
    gpu->setCurrentIndex(gpu->findData(2));
    save->click();
    assert(modes::load()->powers.value("Race").nvidia==2 && card.findChild<QLabel *>("previewNvidia")->text()=="Automatisch");
    const auto ask=[&]{
        remove->click();
        auto *box=qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        assert(box && box->defaultButton()==box->button(QMessageBox::Cancel) && !remove->isEnabled());
        remove->click();
        assert(box==QApplication::activeModalWidget());
        return box;
    };
    auto *question=ask();
    question->button(QMessageBox::Cancel)->click();
    assert(modes::load()->powers.contains("Race"));
    question=ask();
    stored=modes::load().value();
    auto assigned=stored;
    assigned.modes[modes::Gamer].power="Race";
    assert(modes::save(stored,assigned));
    question->button(QMessageBox::Yes)->click();
    assert(modes::load()==assigned && !remove->isEnabled());
    assert(modes::save(assigned,stored));
    card.hide();
    card.show();
    question=ask();
    question->button(QMessageBox::Yes)->click();
    assert(modes::load()==base);
    const QString full(apps::maxTitle,'X');
    auto many=base;
    many.powers[full]=base.powers.value("Performance");
    assert(modes::save(base,many));
    card.hide();
    card.show();
    for (int i=0;i<2;++i) {
        choice->setCurrentText(full);
        auto [dialog,saveCopy]=form("copyPower");
        const auto suggestion=dialog->findChild<QLineEdit *>("energyName")->text();
        assert(modes::validName(suggestion) && !many.powers.contains(suggestion));
        saveCopy->click();
        many.powers[suggestion]=many.powers.value(full);
        assert(modes::load()==many && choice->currentText()==suggestion);
    }
}
}
int main(int argc,char **argv) {
    QTemporaryDir root;
    assert(root.isValid() && qputenv("XDG_CONFIG_HOME",root.path().toUtf8()));
    QApplication app(argc,argv);
    app.setStyleSheet(ktc::center::styleSheet());
    QLocale::setDefault(QLocale::c());
    QWidget window;
    auto *body=new QVBoxLayout(&window);
    auto *strip=new ktc::PowerStrip;
    auto *card=new ktc::PowerPresets;
    body->addWidget(strip);
    body->addWidget(card);
    window.show();
    checkReadings(*strip);
    checkProfiles(*card);
}
