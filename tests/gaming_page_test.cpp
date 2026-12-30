#include "gaming_page.hpp"
#include "sampleclock.hpp"
#include <QLabel>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QJsonDocument>
#include <atomic>
#include <QElapsedTimer>
#include <QFile>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <cassert>

namespace {
const QUuid privateId("21111111-2222-4333-8444-555555555555");
const QString privateName="test-private-saved-profile";
std::atomic_int reads=0;
}

// No real wireless interfaces, router traffic or profile changes in a view test.
namespace ktc::netdiag {
struct Feed::State {};
Feed::Feed()=default;
Feed::~Feed()=default;
bool monitoring=false,refuse=false;
int starts=0;
double latency=6.5;
LocalLink link{"local",1,true,true,0,{{"mono_us",500000},{"type","wifi"},{"strength_pct",82},
                                {"rx_Bps",1200000},{"tx_Bps",0},{"frequency_mhz",5240}}};
LocalLink Feed::localLink() const {return link;}
quint64 Feed::startGateway(const QString &name,quint64 epoch) {
    assert(epoch==link.epoch);
    ++starts;
    if (refuse) return 0;
    assert(!monitoring && name=="local");
    monitoring=true;
    return 17;
}
GatewayBatch Feed::takeGateway(quint64 id) {
    assert(id==17 && monitoring);
    const auto now=sample_clock::bootMs();
    return {true,true,false,{{now,latency}},{now,5,6,6.0,1.3}};
}
void Feed::stopGateway(quint64 id) {assert(id==17 && monitoring);monitoring=false;}
}
namespace ktc::gaming {
struct Network::State {QUuid profile;};
Network::Network(QUuid selected):d(std::make_unique<State>()) {d->profile=selected;}
Network::~Network()=default;
QList<ProfileChoice> Network::choices() {
    return {{{},"Gaming-WLAN",false},{privateId,privateName,true}};
}
Wifi Network::read() {
    assert(d->profile==privateId);
    ++reads;
    Wifi response;
    response.available=response.connected=response.eligible=response.gaming=true;
    response.owner=":1.101";
    response.active="/active";
    response.device="/device";
    response.profile=response.target="/target";
    return response;
}
QString Network::activate(const Wifi &,bool,const QString &,std::stop_token) {std::abort();}
}
namespace {
using namespace ktc::gaming;
constexpr auto key="gaming/consent-v1";
const QString game="ktc-fictitious-game-for-consent-test.exe";
template<class T> T *control(QWidget &page,const char *name) {
    auto *widget=page.findChild<T *>(name);
    assert(widget);
    return widget;
}
void waitFor(auto condition) {
    QElapsedTimer clock;
    clock.start();
    while (!condition()) {
        assert(clock.elapsed()<5000);
        QCoreApplication::processEvents();
        QThread::msleep(10);
    }
}
void answer(QPushButton *toggle,QMessageBox::StandardButton choice,const QString &label=game,QComboBox *change=nullptr) {
    bool asked=false;
    QTimer::singleShot(0,toggle,[&] {
        auto *dialog=qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        assert(dialog && dialog->defaultButton()==dialog->button(QMessageBox::Cancel));
        assert(dialog->text().contains(label));
        if (change) change->setCurrentIndex(0);
        toggle->click(); // Reentrant click must not open another dialog.
        assert(QApplication::activeModalWidget()==dialog);
        asked=true;
        dialog->button(choice)->click();
    });
    toggle->click();
    assert(asked);
}
}

int main(int argc,char **argv) {
    QTemporaryDir tmp;
    assert(tmp.isValid());
    for (const auto *name:{"HOME","XDG_CONFIG_HOME","XDG_STATE_HOME"})
        assert(qputenv(name,tmp.path().toUtf8()));
    QApplication app(argc,argv);
    QLocale::setDefault(QLocale::c());
    auto feed=std::make_shared<ktc::netdiag::Feed>();
    QSettings prefs(QSettings::IniFormat,QSettings::UserScope,"KeyTempControl","desktop");
    assert(prefs.fileName().startsWith(tmp.path()+"/") && Log::path().startsWith(tmp.path()+"/"));
    {
        Page page(feed);
        page.show();
        auto *measure=control<QCheckBox>(page,"liveRouter");
        using namespace ktc::netdiag;
        const auto text=[&](const char *id){return control<QLabel>(page,id)->text();};
        assert(measure->isVisible() && !measure->isChecked());
        assert(text("radioDetails").contains("82 %") && text("networkDownload")=="1.2 MB/s" &&
               text("networkUpload")=="0.0 B/s" && text("routerLatency")=="—");
        assert(text("networkScans")=="0" && text("networkNearby")=="—" && !starts);
        bool diagnostics=false,overview=false;
        page.openDiagnostics=[&]{diagnostics=true;};
        page.openModes=[&]{overview=true;};
        control<QPushButton>(page,"openNetworkDiagnostics")->click();
        control<QPushButton>(page,"openNetworkModes")->click();
        assert(diagnostics && overview && !starts);
        measure->click();
        waitFor([&]{
            for (auto *l:page.findChildren<QLabel *>()) if (l->text()=="6.5 ms") return true;
            return false;
        });
        assert(monitoring && !reads && starts==1);
        assert(text("routerReplies")=="5 von 6" && text("routerQuality").contains("1.3 ms"));
        latency=42;
        waitFor([&]{return text("networkSpikes")=="1";});
        auto *events=control<QTableWidget>(page,"gamingEvents");
        assert(events->rowCount()>0 && !QFile::exists(Log::path()));
        ++link.epoch;
        link.passive={{"mono_us",1900000},{"type","wifi"}};
        waitFor([&]{return !monitoring;});
        assert(!measure->isChecked() && text("networkDownload")=="—" && text("routerLatency")=="—");
        assert(events->rowCount()==0 && starts==1);
        refuse=true;
        measure->click();
        assert(starts==2 && !monitoring && !measure->isChecked());
        refuse=false;
        assert(page.reserveModes());
        // A reserved mode with no network worker must still allow an
        // explicit tab test. Handback must disarm it and leave WLAN alone.
        assert(measure->isVisible() && !measure->isChecked() && starts==2);
        measure->click();
        assert(starts==3 && monitoring);
        page.releaseModes();
        assert(!monitoring && starts==3 && text("networkScans")=="0" && !measure->isChecked());
        measure->click();
        assert(starts==4 && monitoring);
        page.hide();
        assert(!monitoring && !reads && page.settled() && !measure->isChecked());
        page.show();
        assert(!monitoring && starts==4 && !QFile::exists(Log::path()));
    }
    prefs.setValue(key,QByteArray(R"({"enabled":true,"game":"bad","probe":0,"guard":false})"));
    prefs.sync();
    {
        Page page(feed);
        page.show();
        auto *toggle=control<QPushButton>(page,"gamingToggle");
        auto *name=control<QLineEdit>(page,"gamingExecutable");
        auto *mode=control<QComboBox>(page,"gamingMode");
        assert(!toggle->isEnabled() && !name->isEnabled() && page.settled());
        assert(page.consoleStatus()["mode"]=="off" && page.consoleStatus()["router_ms"].isNull());
        mode->setCurrentIndex(mode->findData(int(Mode::Automatic)));
        assert(toggle->isEnabled() && name->isEnabled() && page.settled());
        assert(name->text()=="PathOfExileSteam.exe");
        assert(control<QCheckBox>(page,"gamingProbe")->isChecked());
        assert(!control<QCheckBox>(page,"gamingGuard")->isChecked());
        name->setText("*/wildcard");
        toggle->click();
        assert(page.settled());
        name->setText(game);
        answer(toggle,QMessageBox::Cancel);
        assert(page.settled() && !QFile::exists(Log::path()));
        waitFor([&]{
            prefs.sync();
            return prefs.value("gaming/draft-v1").toByteArray().contains(game.toUtf8());
        });
        assert(page.consoleStatus()["mode"]=="off" && !reads);
        control<QCheckBox>(page,"gamingProbe")->setChecked(false);
        answer(toggle,QMessageBox::Yes);
        assert(!page.settled() && !name->isEnabled());
        auto *events=control<QTableWidget>(page,"gamingEvents");
        waitFor([&]{return events->rowCount()>0;});
        assert(QFile::exists(Log::path()));
        page.shutdown();
        waitFor([&]{return page.settled();});
        assert(!page.uncertain());
    }
    // Upgrade path from 0.22.0: existing automatic approval without a draft.
    prefs.remove("gaming/draft-v1");
    prefs.sync();
    {
        Page preview(nullptr);
        assert(preview.settled() && !control<QPushButton>(preview,"gamingToggle")->isEnabled());
        Page page(feed);
        assert(!page.settled() && control<QLineEdit>(page,"gamingExecutable")->text()==game);
        assert(!control<QCheckBox>(page,"gamingProbe")->isChecked());
        assert(page.consoleStatus()["mode"]=="automatic" && !reads);
        auto *toggle=control<QPushButton>(page,"gamingToggle");
        toggle->click();
        assert(!toggle->isEnabled());
        toggle->click();
        assert(!toggle->isEnabled());
        waitFor([&]{return page.settled() && toggle->isEnabled();});
        prefs.sync();
        assert(!prefs.contains(key));
        assert(prefs.value("gaming/draft-v1").toByteArray().contains(game.toUtf8()));
    }
    {
        Page page(feed);
        page.show();
        auto *mode=control<QComboBox>(page,"gamingMode");
        auto *profiles=control<QComboBox>(page,"gamingProfile");
        auto *toggle=control<QPushButton>(page,"gamingToggle");
        assert(page.settled() && control<QLineEdit>(page,"gamingExecutable")->text()==game);
        mode->setCurrentIndex(mode->findData(int(Mode::Manual)));
        assert(!profiles->isEnabled());
        control<QCheckBox>(page,"allowWifiSwitch")->click();
        waitFor([&]{return profiles->isEnabled() && profiles->count()==2;});
        const auto bound=profiles->findData(privateId);
        assert(bound>0);
        profiles->setCurrentIndex(bound);
        answer(toggle,QMessageBox::Yes,privateName,profiles);
        assert(page.settled() && !reads);
        profiles->setCurrentIndex(bound);
        answer(toggle,QMessageBox::Yes,privateName);
        waitFor([&]{return page.consoleStatus()["phase"]=="active";});
        const auto status=page.consoleStatus();
        assert(status["mode"]=="manual" && status["profile_confirmed"]==true);
        assert(status["profile_owned"]==false && status["game_detected"].isNull());
        assert(status["router_ms"].isNull() && status["spikes"].isNull());
        const auto wire=QJsonDocument(status).toJson();
        assert(!wire.contains(privateName.toUtf8()) && !wire.contains(game.toUtf8()) &&
               !wire.contains(privateId.toByteArray(QUuid::WithoutBraces)));
        page.shutdown();
        waitFor([&]{return page.settled();});
        prefs.sync();
        assert(!prefs.contains(key) && !prefs.contains("gaming/consent-v2"));
        assert(!prefs.value("gaming/draft-v1").toByteArray().contains(privateName.toUtf8()));
    }
    {
        Page again(feed);
        assert(again.settled() && again.consoleStatus()["mode"]=="off");
        again.show();
        auto *mode=control<QComboBox>(again,"gamingMode");
        auto *profiles=control<QComboBox>(again,"gamingProfile");
        assert(mode->currentData()==int(Mode::Manual) && profiles->currentData().toUuid()==privateId);
        mode->setCurrentIndex(mode->findData(int(Mode::Automatic)));
        waitFor([&]{return profiles->isEnabled();});
        answer(control<QPushButton>(again,"gamingToggle"),QMessageBox::Yes,privateName);
        prefs.sync();
        assert(!prefs.contains(key) && prefs.contains("gaming/consent-v3"));
        again.shutdown();
        waitFor([&]{return again.settled();});
    }
    {
        Page approved(feed);
        assert(!approved.settled() && approved.consoleStatus()["mode"]=="automatic");
        assert(control<QComboBox>(approved,"gamingProfile")->currentData().toUuid()==privateId);
        approved.shutdown();
        waitFor([&]{return approved.settled();});
    }
    prefs.setValue("gaming/consent-v2",QByteArray(R"({"game":"bad","probe":true,"guard":false,"enabled":true})"));
    prefs.sync();
    Page disabled(feed);
    assert(disabled.settled());
}
