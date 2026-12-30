#include "control.hpp"
#include "center_shell.hpp"
#include <QTabWidget>
#include <QFormLayout>
#include "curvepage.hpp"
#include "energypage.hpp"
#include "gaming_page.hpp"
#include "mode_panel.hpp"
#include "oasis_profiles.hpp"
#include "mode_edit.hpp"
#include "telemetry.hpp"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QLineEdit>
#include <QProcess>
#include <QFile>
#include <cstdio>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QPushButton>
#include <QResizeEvent>
#include <QTemporaryDir>
#include <QThread>
#include <cassert>
#include <source_location>

// No NetworkManager, gateway, power-profile or fan requests in these tests.
namespace ktc::netdiag {
struct Feed::State {};
Feed::Feed()=default;
Feed::~Feed()=default;
LocalLink Feed::localLink() const {return {};}
quint64 Feed::startGateway(const QString &,quint64) {std::abort();}
GatewayBatch Feed::takeGateway(quint64) {std::abort();}
void Feed::stopGateway(quint64) {std::abort();}
}
namespace ktc::gaming {
struct Network::State {};
Network::Network(QUuid) {}
Network::~Network()=default;
QList<ProfileChoice> Network::choices() {
    return {{{},"Gaming-WLAN",false,QUuid("51111111-2222-4333-8444-555555555555")}};
}
Wifi Network::read() {std::abort();}
QString Network::activate(const Wifi &,bool,const QString &,std::stop_token) {std::abort();}
}
namespace {
void waitFor(auto condition,std::source_location where=std::source_location::current()) {
    QElapsedTimer clock;
    clock.start();
    while (!condition()) {
        if (clock.elapsed()>=5000) qFatal("Timed out at line %u",where.line());
        QCoreApplication::processEvents();
        QThread::msleep(5);
    }
}
void answer(QPushButton *button,QMessageBox::StandardButton response) {
    bool asked=false;
    QTimer::singleShot(0,button,[&]{
        auto *box=qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        assert(box && box->defaultButton()==box->button(QMessageBox::Cancel));
        button->click();
        assert(QApplication::activeModalWidget()==box);
        asked=true;
        box->button(response)->click();
    });
    button->click();
    assert(asked);
}
QPushButton *save(QWidget *widget) {
    return widget->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save);
}
}
int main(int argc,char **argv) {
    using namespace ktc;
    // A real, uniquely named child allows the process scanner to observe
    // startup and exit without depending on unrelated desktop applications.
    if (argc==2 && QString::fromLocal8Bit(argv[1])=="--wait-for-input")
        return std::getchar()==EOF?0:1;
    QTemporaryDir root;
    assert(root.isValid());
    for (const auto *key:{"HOME","XDG_CONFIG_HOME","XDG_STATE_HOME","XDG_RUNTIME_DIR"})
        assert(qputenv(key,root.path().toUtf8()));
    QApplication app(argc,argv);
    app.setStyleSheet(center::styleSheet());
    Control control(nullptr,root.filePath("unused"));
    EnergyPage energy(control.profilePage());
    // Exercise both layout transitions while all device widgets stay hidden.
    const auto columns=[&](int width) {
        const auto old=energy.size();
        energy.resize(width,900);
        QResizeEvent resize(energy.size(),old);
        QApplication::sendEvent(&energy,&resize);
        return energy.findChild<QBoxLayout *>("energyColumns")->direction();
    };
    assert(columns(1120)==QBoxLayout::LeftToRight);
    assert(columns(660)==QBoxLayout::TopToBottom);
    assert(columns(1120)==QBoxLayout::LeftToRight);
    CurvePage cooling;
    energy.bindRules(&control,[](const curve::Curve &,quint64)->bool{std::abort();},[](quint64){std::abort();});
    gaming::Page network(std::make_shared<netdiag::Feed>());
    bool routed=false;
    energy.openDiagnostics=[&]{routed=true;};
    energy.push({{"gpu_power_cap",true},{"quality",QJsonObject{{"gpu_power_cap",QJsonObject{{"state","valid"}}}}}});
    energy.findChild<QPushButton *>("openPowerDiagnostics")->click();
    energy.push({});
    assert(routed && energy.diagnostics()->findChild<QLabel *>("notice")->text().contains("NVIDIA Leistungsgrenze"));
    OasisPanel device(nullptr,{{}, {}, {}, {}});
    const QStringList lookup{"oasis","saved"};
    const QString id(32,'b');
    device.dispatched(lookup);
    device.finished(lookup,{{"action","saved"},{"ok",true},{"saved",true},{"id",id},
                            {"model","LCT22002"},{"label","LCT22002 · …:AB:CD"}});
    assert(device.modeTarget()=="saved:"+id);
    const oasis_curve::Profiles presets{{"Abend",*modes::preset("quiet")}};
    assert(oasis_curve::saveProfiles({},presets));
    ModePanel panel(&energy,&cooling,&network,true,&device);
    panel.show();
    panel.start();
    assert(!panel.reserved() && !panel.automatic());
    auto *fallback=panel.findChild<QComboBox *>("modeFallback");
    assert(fallback->count()==2 && fallback->findData(modes::Gamer)<0 &&
           fallback->currentData()==modes::Balanced && fallback->itemData(1)==modes::Saving);
    assert(panel.findChild<QPushButton *>("editMode2")->mapTo(&panel,QPoint{}).y()<fallback->mapTo(&panel,QPoint{}).y());
    QString saved;
    auto *power=modes::editPower(&panel,modes::defaults(),{},false,[&](const QString &key){saved=key;});
    assert(power && power==QApplication::activeModalWidget());
    waitFor([&]{return save(power)->isEnabled();});
    power->findChild<QLineEdit *>("energyName")->setText("Work");
    save(power)->click();
    assert(saved=="Work" && modes::load()->powers.value("Work").fedora=="balanced");
    panel.hide();
    panel.show();
    panel.findChild<QPushButton *>("editMode2")->click();
    auto *dialog=QApplication::activeModalWidget();
    assert(dialog);
    auto *oasis=dialog->findChild<QComboBox *>("modeOasis");
    assert(oasis && oasis->count()==6 && oasis->currentIndex()==0);
    QCoreApplication::processEvents();
    auto *form=dialog->findChild<QFormLayout *>();
    assert(form);
    const auto *caption=form->labelForField(oasis);
    assert(caption && caption->isVisible() && caption->width()>=caption->minimumSizeHint().width());
    assert(oasis->findData("quiet")>=0);
    oasis->setCurrentIndex(oasis->findData("profile/Abend"));
    dialog->findChild<QComboBox *>("modePower")->setCurrentText("Work");
    auto *wifi=dialog->findChild<QComboBox *>("modeWifi");
    waitFor([&]{return wifi->count()==2;});
    assert(wifi->currentIndex()==0 && wifi->itemText(1)=="Gaming-WLAN" && !wifi->itemData(1).toUuid().isNull());
    wifi->setCurrentIndex(1);
    dialog->findChild<QCheckBox *>("modeNetwork")->setChecked(false);
    if (auto *tabs=dialog->findChild<QTabWidget *>("modeSections")) {
        assert(tabs->count()==2);
        tabs->setCurrentIndex(1);
    }
    auto *apps=dialog->findChild<QListWidget *>("modePrograms");
    waitFor([&]{return !apps->findItems("mode_panel_test",Qt::MatchExactly).empty();});
    auto *self=apps->findItems("mode_panel_test",Qt::MatchExactly).first();
    assert(self->data(Qt::AccessibleDescriptionRole).toString()=="Beim Öffnen aktiv");
    for (int i=0;i<apps->count();++i) {
        auto *item=apps->item(i);
        item->setCheckState(item->text()=="mode_panel_test"?Qt::Checked:Qt::Unchecked);
    }
    auto *selected=dialog->findChild<QCheckBox *>("modeSelectedOnly");
    selected->click();
    QCoreApplication::processEvents();
    assert(selected->isVisible() && selected->width()>=selected->minimumSizeHint().width());
    for (int i=0;i<apps->count();++i)
        assert(apps->item(i)->isHidden()==(apps->item(i)->text()!="mode_panel_test"));
    save(dialog)->click();
    auto config=modes::load();
    assert(config && config->modes[modes::Gamer].power=="Work");
    const auto &external=config->modes[modes::Gamer].oasis;
    assert(oasis_curve::saveProfiles(presets,{}) && modes::load()==config);
    assert(external && external->preset=="profile/Abend" && external->target==device.modeTarget() && external->curve==*modes::preset("quiet"));
    assert(config->modes[modes::Gamer].programs==QStringList{"mode_panel_test"});
    assert(!config->modes[modes::Gamer].network && config->modes[modes::Gamer].wifi.isNull());
    auto *preview=panel.findChild<QPushButton *>("modePreview");
    auto *trigger=panel.findChild<QLabel *>("modeTrigger");
    preview->click();
    assert(!preview->isEnabled());
    preview->click();
    waitFor([&]{return preview->isEnabled();});
    assert(trigger->isVisible() && trigger->text().contains("mode_panel_test") && trigger->text().contains("Gamer"));
    assert(!panel.reserved() && !energy.ruleActive() && !device.modeOwned() && modes::load()==config);
    // A hidden/reloaded page invalidates an outstanding preview.
    preview->click();
    panel.hide();
    panel.show();
    waitFor([&]{return preview->isEnabled();});
    assert(!trigger->isVisible() && !panel.reserved());
    auto *standard=panel.findChild<QPushButton *>("selectMode0");
    auto *automatic=panel.findChild<QPushButton *>("modeAutomatic");
    answer(standard,QMessageBox::Cancel);
    assert(!panel.reserved() && !energy.ruleActive());
    const auto observe=[&] {
        const auto now=ktc::monotonicUs();
        const QJsonObject meta{{"unit","text"},{"source","PowerProfiles"},{"state","valid"},{"mono_us",now},{"age_ms",0}};
        energy.observe({{"schema",telemetrySchema},{"profile","balanced"},{"mono_us",now},
            {"energy",QJsonObject{{"owner",":1.27"},{"active","balanced"},{"mono_us",now},{"holds",QJsonArray{}}}},
            {"quality",QJsonObject{{"profile",meta}}}},false);
    };
    QTimer timer;
    QObject::connect(&timer,&QTimer::timeout,&panel,observe);
    timer.start(100);
    waitFor([&]{return !control.busy();});
    observe();
    answer(standard,QMessageBox::Yes);
    assert(panel.reserved());
    assert(energy.rules()->readyForMode());
    waitFor([&]{return panel.activeName()==modes::name(modes::Balanced);});
    assert(energy.ruleActive() && !automatic->isEnabled() && !preview->isEnabled());
    standard->click();
    waitFor([&]{return !panel.reserved();});
    assert(!energy.ruleActive());
    answer(automatic,QMessageBox::Yes);
    waitFor([&]{return panel.activeName()=="Gamer";});
    assert(panel.automatic() && modes::load()->automatic && !standard->isEnabled());
    assert(panel.findChild<QLabel *>("modeTrigger")->text().contains("mode_panel_test"));
    assert(!device.modeOwned());
    automatic->click();
    waitFor([&]{return !panel.reserved();});
    assert(!energy.ruleActive() && !modes::load()->automatic);
    // Cancel an automatic session with the first scan still in flight.
    answer(automatic,QMessageBox::Yes);
    automatic->click();
    waitFor([&]{return !panel.reserved();});
    assert(!energy.ruleActive() && !modes::load()->automatic);
    // The standalone rule sheet must not rebind any hardware settings.
    auto before=modes::load().value();
    auto setup=before;
    setup.modes[modes::Gamer].oasis.reset();
    setup.modes[modes::Saving].power="Work";
    assert(modes::save(before,setup));
    panel.hide();
    panel.show();
    const auto exe="Game-"+QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto path=root.filePath(exe);
    assert(QFile::copy(QCoreApplication::applicationFilePath(),path));
    auto *editRule=panel.findChild<QPushButton *>("editRule2");
    editRule->click();
    auto *sheet=QApplication::activeModalWidget();
    assert(sheet && !sheet->findChild<QComboBox *>("modeWifi"));
    auto *after=sheet->findChild<QComboBox *>("modeAfter");
    assert(after && after->count()==2 && after->findData(modes::Gamer)<0);
    after->setCurrentIndex(after->findData(modes::Saving));
    auto *steam=sheet->findChild<QListWidget *>("modePrograms")->findItems("steam",Qt::MatchExactly).first();
    QCoreApplication::processEvents();
    auto *programs=sheet->findChild<QListWidget *>("modePrograms");
    const auto position=programs->visualItemRect(steam).center();
    auto *view=programs->viewport();
    assert(view->rect().contains(position));
    for (auto event:{QEvent::MouseButtonPress,QEvent::MouseButtonRelease}) {
        QMouseEvent click(event,position,view->mapToGlobal(position),Qt::LeftButton,
                          event==QEvent::MouseButtonPress?Qt::LeftButton:Qt::NoButton,Qt::NoModifier);
        QApplication::sendEvent(view,&click);
    }
    assert(steam->checkState()==Qt::Checked);
    assert(sheet->findChild<QLabel *>("ruleSentence")->text().contains("nach Spielende"));
    auto *condition=sheet->findChild<QComboBox *>("modeCondition");
    assert(condition && condition->isEnabled());
    condition->setCurrentIndex(condition->findData(true));
    assert(sheet->findChild<QLabel *>("ruleSentence")->text().contains("Alle 2 Apps"));
    sheet->close();
    assert(modes::load()==setup);
    editRule->click();
    sheet=QApplication::activeModalWidget();
    auto *list=sheet->findChild<QListWidget *>("modePrograms");
    list->findItems("mode_panel_test",Qt::MatchExactly).first()->setCheckState(Qt::Unchecked);
    auto *search=sheet->findChild<QLineEdit *>("modeSearch");
    search->setText(exe);
    QKeyEvent enter(QEvent::KeyPress,Qt::Key_Return,Qt::NoModifier);
    QApplication::sendEvent(search,&enter);
    assert(sheet==QApplication::activeModalWidget() && modes::load()==setup);
    assert(list->findItems(exe,Qt::MatchExactly).first()->checkState()==Qt::Checked);
    after=sheet->findChild<QComboBox *>("modeAfter");
    assert(after->isEnabled());
    after->setCurrentIndex(after->findData(modes::Saving));
    assert(sheet->findChild<QLabel *>("ruleSentence")->text().contains("Energiesparen"));
    save(sheet)->click();
    setup.fallback=modes::Saving;
    setup.modes[modes::Gamer].programs={exe};
    assert(modes::load()==setup && fallback->currentData()==modes::Saving);
    panel.resize(680,900);
    QCoreApplication::processEvents();
    assert(editRule->accessibleName().contains(exe) && editRule->text().contains(QChar(0x2026)));
    panel.resize(1600,900);
    QCoreApplication::processEvents();
    assert(editRule->text()==exe);
    // Keep the test process alive throughout. The second application alone
    // should determine both edges of an all-of rule, even across a reload.
    editRule->click();
    sheet=QApplication::activeModalWidget();
    list=sheet->findChild<QListWidget *>("modePrograms");
    waitFor([&]{return !list->findItems("mode_panel_test",Qt::MatchExactly).empty();});
    list->findItems("mode_panel_test",Qt::MatchExactly).first()->setCheckState(Qt::Checked);
    condition=sheet->findChild<QComboBox *>("modeCondition");
    condition->setCurrentIndex(condition->findData(true));
    save(sheet)->click();
    setup.modes[modes::Gamer].programs.append("mode_panel_test");
    setup.modes[modes::Gamer].requireAll=true;
    assert(modes::load()==setup && editRule->accessibleName().contains(" und "));
    answer(automatic,QMessageBox::Yes);
    waitFor([&]{return panel.activeName()=="Energiesparen";});
    assert(!editRule->isEnabled());
    QProcess child;
    child.start(path,{"--wait-for-input"});
    assert(child.waitForStarted());
    waitFor([&]{return panel.activeName()=="Gamer";});
    assert(trigger->text().contains(exe) && trigger->text().contains("Energiesparen"));
    child.closeWriteChannel();
    assert(child.waitForFinished() && child.exitCode()==0);
    waitFor([&]{return trigger->text().contains("Nächste Prüfung");});
    assert(panel.activeName()=="Gamer");
    waitFor([&]{return panel.activeName()=="Energiesparen";});
    assert(panel.automatic() && trigger->text().contains("Nach Gamer"));
    automatic->click();
    waitFor([&]{return !panel.reserved();});
    assert(!energy.ruleActive() && modes::load()==setup);
    // Moving an app out of a pair reduces the old rule to a single match.
    // Nothing on disk changes until the new selection is saved.
    panel.findChild<QPushButton *>("moreRules")->click();
    panel.findChild<QPushButton *>("editRule0")->click();
    sheet=QApplication::activeModalWidget();
    auto *target=sheet->findChild<QListWidget *>("modePrograms");
    target->findItems(exe,Qt::MatchExactly).first()->setCheckState(Qt::Checked);
    assert(modes::load()==setup);
    save(sheet)->click();
    setup.modes[modes::Gamer].programs={"mode_panel_test"};
    setup.modes[modes::Gamer].requireAll=false;
    setup.modes[modes::Balanced].programs={exe};
    assert(modes::load()==setup);
    panel.shutdown();
    assert(panel.finish(true));
    energy.shutdown();
    network.shutdown();
    control.shutdown();
}
