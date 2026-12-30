#include "center_shell.hpp"
#include "center_art.hpp"
#include "home_view.hpp"
#include <QDir>
#include <QFile>
#include <unistd.h>
#include "readchannel.hpp"
#include "quality.hpp"
#include "monitor.hpp"
#include "monitor_shutdown.hpp"
#include "present.hpp"
#include "recording.hpp"
#include "recordingbutton.hpp"
#include "console_protocol.hpp"
#include "session.hpp"
#include "autostart.hpp"
#include "windowactivation.hpp"
#include "monitor_gate.hpp"
#include "logincheck.hpp"
#include "livefreshness.hpp"
#include "diagnosis.hpp"
#include "net_feed.hpp"
#include "gaming_page.hpp"
#include "net_view.hpp"
#include "diagnosticpanel.hpp"
#include "energypage.hpp"
#include "mode_panel.hpp"
#include "energypolicy.hpp"
#include "healthview.hpp"
#include "coolingpage.hpp"
#include "desktop.hpp"
#include "notice_page.hpp"
#include "language.hpp"
#include "runview.hpp"
#include <QFutureWatcher>
#include <QtConcurrentRun>
#include "curvepage.hpp"
#include "control.hpp"
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QScopedValueRollback>
#include <QFrame>
#include <QMainWindow>
#include <QLibraryInfo>
#include <QTranslator>
#include <QFileInfo>
#include <QGridLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <array>
#include <algorithm>
#include <deque>
#include <limits>
#include <utility>
#include <sys/stat.h>

namespace ktc {
namespace {
QString format(const QJsonValue &v,const QString &unit={},int decimals=0) {
    if (!v.isDouble()) return ui::tr("k. A.","n/a");
    return QString::number(v.toDouble(),'f',decimals).replace('.',ui::english.load() ? '.' : ',')+unit;
}
QString readings(const QJsonObject &obj,const QString &unit) {
    QStringList fields;
    for (auto i=obj.begin();i!=obj.end();++i)
        if (i.value().isDouble())
            fields << (i.key()+" "+format(i.value(),unit)).replace(' ',QChar::Nbsp);
    return fields.join("   ·   ");
}
// Compact recent trends. Each trace has its own scale and leaves gaps for
// missing readings. The larger chart below provides the absolute axes.
class Trend final : public QWidget {
    static constexpr int spanMs=30*millisecondsPerSecond;
    static constexpr int capacity=spanMs/defaultIntervalMs+1;
    struct Point { qint64 stamp; QJsonValue value; };
    std::deque<Point> history;
    QColor ink;
    double minSpan;
public:
    Trend(const QColor &color,double span):ink(color),minSpan(span) {
        setFixedHeight(26);
        setToolTip(ui::tr("Die letzten 30 Sekunden mit eigener Skala. Lücken zeigen fehlende Messwerte.","Last 30 seconds, with independent scales. Gaps indicate missing data."));
    }
    void append(qint64 stamp,const QJsonValue &value) {
        if (!history.empty() && stamp<=history.back().stamp) history.clear();
        history.push_back({stamp,value});
        while (history.size()>capacity || stamp-history.front().stamp>spanMs) history.pop_front();
        update();
    }
private:
    void paintEvent(QPaintEvent *) override {
        if (history.empty()) return;
        double lo=std::numeric_limits<double>::max(),hi=std::numeric_limits<double>::lowest();
        for (const auto &p:history) if (p.value.isDouble()) {
            lo=std::min(lo,p.value.toDouble());
            hi=std::max(hi,p.value.toDouble());
        }
        if (lo>hi) return;
        const double span=std::max(hi-lo,minSpan), mid=(lo+hi)/2;
        constexpr int inset=4;
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(ink,2,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
        QPainterPath path;
        bool active=false;
        qint64 last=0;
        for (const auto &p:history) {
            if (!p.value.isDouble()) {active=false;continue;}
            const auto x=inset+(width()-2*inset)*(1.-double(history.back().stamp-p.stamp)/spanMs);
            const auto y=height()/2.-(p.value.toDouble()-mid)*(height()-2*inset)/span;
            if (active && p.stamp-last<=curve::maxAgeMs) path.lineTo(x,y);
            else path.moveTo(x,y);
            last=p.stamp;
            active=true;
        }
        painter.drawPath(path);
        if (active) {
            painter.setBrush(ink);
            painter.setPen(Qt::NoPen);
            painter.drawEllipse(path.currentPosition(),3,3);
        }
    }
};
struct Card {
    QLabel *number=nullptr;
    QLabel *info=nullptr;
    Trend *trend=nullptr;
    void set(const QString &v,const QString &detail) const {
        number->setText(v);
        info->setText(detail);
    }
};
}
class Dashboard final:public QMainWindow {
    Monitor monitor;
    detail::MonitorShutdown shutdown{monitor};
    QStackedWidget *screens;
    QLabel *closingMessage;
    LoginCheck loginCheck;
    std::optional<curve::Curve> authorized;
    LoginPermit loginPermit;
    Diagnosis *diagnosis;
    netdiag::NetworkView *netView;
    bool localSession=false;
    std::shared_ptr<netdiag::Feed> network;
    gaming::Page *gamingPage;
    DiagnosticPanel *diagnosticPanel;
    HealthView *health;
    home::View *home_;
    EnergyPage *energy;
    ModePanel *modes_;
    bool curveAlias=false;
    RunView *benchmark;
    SettingsPage *settings;
    NoticePage *notices_;
    CoolingPage *performance;
    DesktopTray *tray=nullptr;
    bool explicitQuit=false;
    bool closeAfterRun=false,confirmingClose=false;
    bool writing=false;
    Control *control;
    CurvePage *curvePage;
    center::Shell *shell_;
    QPushButton *recordLink_;
    Graph *graph;
    std::array<Card,4> cards;
    QLabel *info, *fans, *duration;
    RecordingButton *record;
    QPushButton *save;
    Recording recording;
    bool switching=false;
    QElapsedTimer lastRecordClick;
    QJsonObject latest;
    detail::LiveFreshness freshness;
    QTimer liveExpiry;
public:
    bool restartAfterUpdate=false;
    explicit Dashboard(bool login,bool previewMode) {
        setWindowTitle("XMG Thermik");
        resize(1280,900);
        setMinimumSize(740,490);
        shell_=new center::Shell;
        home_=new home::View(shell_);
        screens=new QStackedWidget;
        setCentralWidget(screens);
        screens->addWidget(shell_);
        closingMessage=new QLabel;
        closingMessage->setTextFormat(Qt::PlainText);
        closingMessage->setWordWrap(true);
        closingMessage->setAlignment(Qt::AlignCenter);
        screens->addWidget(closingMessage);
        recordLink_=new QPushButton(ui::tr("Messung","Recordings"));
        recordLink_->setIcon(center::icon(center::Icon::Record,QColor("#70e3bf")));
        recordLink_->setToolTip(ui::tr("Aufnahme und Export öffnen","Open recording and export"));
        connect(recordLink_,&QPushButton::clicked,this,[this]{shell_->go("measurements");});
        shell_->addAction(recordLink_);
        auto *runStatus=new QPushButton;
        runStatus->setToolTip(ui::tr("Zum laufenden Benchmark wechseln","Go to active benchmark"));
        runStatus->hide();
        shell_->addAction(runStatus);
        auto *stopRun=new QPushButton(ui::tr("Test abbrechen","Cancel test"));
        stopRun->hide();
        stopRun->setEnabled(false);
        shell_->addAction(stopRun);
        control=new Control;
        benchmark=new RunView(shell_,RunView::Mode::Embedded);
        diagnosis=new Diagnosis(false,[this]{showBenchmark();});
        shell_->setHost(diagnosis->host());
        diagnosticPanel=new DiagnosticPanel;
        netView=new netdiag::NetworkView;
        // A duplicate, preview or remote window must never instantiate a second observer.
        localSession=diagnosis->ownsSession() && !previewMode;
        if (localSession) network=std::make_shared<netdiag::Feed>();
        gamingPage=new gaming::Page(network);
        gamingPage->openDiagnostics=[this]{shell_->go("network");};
        gamingPage->openModes=[this]{shell_->go("gamermode");};
        netView->setControl(bool(network));
        connect(netView,&netdiag::NetworkView::startRequested,this,
                [this](quint64 epoch,const QString &gateway,const QString &reference) {
            const auto command=network && !shutdown.started() && !confirmingClose
                ?network->start(epoch,gateway,reference):0;
            netView->accepted(command!=0,command);
        });
        connect(netView,&netdiag::NetworkView::stopRequested,this,[this] {
            const auto command=network?network->stop():0;
            netView->accepted(command!=0,command);
        });
        health=new HealthView(shell_);
        health->setWindowFlags(Qt::Widget);
        diagnosis->setHealthView(health);
        connect(netView,&netdiag::NetworkView::markRequested,this,[this] {
            if (shutdown.started() || confirmingClose) return;
            diagnosis->markNetwork();
            shell_->go("incidents");
        });
        curvePage=new CurvePage(nullptr,login);
        performance=new CoolingPage(benchmark);
#ifdef KTC_HISTORY_DIR
        performance->loadHistory(QStringLiteral(KTC_HISTORY_DIR "/Vorher.json"),
                                 QStringLiteral(KTC_HISTORY_DIR "/Nachher.json"));
#endif
        energy=new EnergyPage(control->profilePage());
        settings=new SettingsPage(curvePage->loginOptions());
        notices_=new NoticePage;
        control->editFedora=[this]{energy->showTuned();};
        control->inspectFedora=[this]{energy->showDetails();};
        energy->openDiagnostics=[this]{shell_->go("system");};
        auto *systemPage=new QWidget;
        auto *systemLayout=new QVBoxLayout(systemPage);
        systemLayout->setContentsMargins(0,0,0,0);
        systemLayout->addWidget(energy->diagnostics());
        systemLayout->addWidget(health,1);
        modes_=new ModePanel(energy,curvePage,gamingPage,localSession,control->oasisPage());
        static_cast<QVBoxLayout *>(control->layout())->insertWidget(0,curvePage);
        static_cast<QVBoxLayout *>(control->layout())->addStretch();
        using center::Group;
        shell_->add(Group::Dashboard,"dashboard","Home",home_->dashboard());
        shell_->add(Group::Dashboard,"processes",ui::tr("Prozesse","Processes"),home_->processes());
        shell_->add(Group::Dashboard,"update","Update",home_->updates());
        shell_->add(Group::Gamer,"gamermode",ui::tr("Übersicht","Overview"),modes_);
        shell_->add(Group::Gamer,"cooling",ui::tr("Kühlung","Cooling"),control);
        shell_->add(Group::Gamer,"energy",ui::tr("Energie","Power"),energy);
        shell_->add(Group::Gamer,"gaming",ui::tr("Netzwerk","Network"),gamingPage);
        shell_->add(Group::Diagnostics,"diagnostics",ui::tr("Live-Diagramme","Live charts"),diagnosticPanel);
        shell_->add(Group::Diagnostics,"measurements",ui::tr("Messung","Recording"),measurePage());
        shell_->add(Group::Diagnostics,"incidents",ui::tr("Vorfälle","Incidents"),diagnosis);

        shell_->add(Group::Diagnostics,"performance",ui::tr("Kühlleistung","Cooling performance"),performance);
        shell_->add(Group::Diagnostics,"network",ui::tr("Netzwerk","Network"),netView);
        shell_->add(Group::Diagnostics,"system","System",systemPage);
        shell_->add(Group::Benchmark,"benchmark","Benchmark",benchmark);
        auto *oasis=control->oasisPage();
        shell_->add(Group::Oasis,"oasis",ui::tr("Übersicht","Overview"),oasis);
        shell_->add(Group::Oasis,"oasis-log",ui::tr("Protokoll","Log"),oasis->logPage());
        oasis->logPage()->show();
        shell_->add(Group::Settings,"settings",ui::tr("Allgemein","General"),settings);
        shell_->add(Group::Settings,"notifications",ui::tr("Mitteilungen","Notifications"),notices_);
        shell_->go("dashboard");
        if (!previewMode) {
            home_->updater()->pendingWork=[this]{
                return writing || diagnosis->busy() || control->busy() || home_->actionBusy() || closeAfterRun;
            };
            home_->updater()->requestQuit=[this]{quitApp();};
            home_->updater()->startup();
            diagnosis->applicationState=[this]{return applicationState();};
            diagnosis->bindApplication([this](const QString &action,const QString &value){
                return applyConsole(action,value);
            });
            tray=new DesktopTray(this);
            connect(tray,&DesktopTray::open,this,&Dashboard::restore);
            connect(tray,&DesktopTray::settings,this,[this]{shell_->go("settings");restore();});
            connect(tray,&DesktopTray::quit,this,&Dashboard::quitApp);
            connect(tray,&DesktopTray::availabilityChanged,settings,&SettingsPage::setTrayAvailable);
            notices_->notify=[this](const QString &title,const QString &message){
                return !shutdown.started() && tray && tray->notify(title,message);
            };
            connect(tray,&DesktopTray::availabilityChanged,notices_,[this]{
                notices_->setAvailable(tray && tray->messagesAvailable());
            });
            tray->start(login);
            energy->pinCooling=[this]{return monitor.pinCooling(curvePage->currentOwner());};
            energy->bindRules(control,[this](const curve::Curve &config,quint64 token) {
                return !shutdown.started() && !confirmingClose && !loginCheck.pending() &&
                       !benchmark->running() && curvePage->startApplication(config,token);
            },[this](quint64 token){curvePage->stopApplication(token);});
            connect(curvePage,&CurvePage::manualHandback,energy,&EnergyPage::manualHandback);
            connect(curvePage,&CurvePage::applicationEnded,energy,&EnergyPage::coolingEnded);
            modes_->start();
        }
        benchmark->ruleActive=[this]{return modes_->reserved() || energy->changing() || control->profileBusy();};
        connect(runStatus,&QPushButton::clicked,this,[this]{showBenchmark();});
        connect(stopRun,&QPushButton::clicked,benchmark,&RunView::cancel);
        connect(benchmark,&RunView::cancellableChanged,stopRun,&QPushButton::setEnabled);
        connect(benchmark,&RunView::progressChanged,runStatus,[runStatus](const QString &summary) {
            runStatus->setText("Test · "+summary);
        });
        connect(benchmark,&RunView::energySample,energy,&EnergyPage::benchmarkSample);
        connect(benchmark,&RunView::activityChanged,this,[this,runStatus,stopRun](bool active) {
            energy->benchmarkActive(active);
            runStatus->setVisible(active);
            stopRun->setVisible(active);
            if (!active && std::exchange(closeAfterRun,false))
                QTimer::singleShot(0,this,&Dashboard::quitApp);
        });
        curvePage->overlay=[this](quint64 owner,quint64 rule,const std::optional<curve::Curve> &config) {
            return monitor.overlay(owner,rule,config);
        };
        connect(curvePage,&CurvePage::requested,this,[this](bool on,quint64 token,qint64 requestedBootMs){
            if (shutdown.started() || !monitor.selectControl(on,curvePage->effectiveConfig(),token,requestedBootMs))
                curvePage->rejectRequest(token);
        });
        connect(curvePage,&CurvePage::cancelLogin,this,&Dashboard::cancelLogin);
        connect(curvePage,&CurvePage::loginRequested,this,[this](quint64 token,qint64 requestedBootMs) {
            if (shutdown.started() || !monitor.selectControl(true,curvePage->config(),token,requestedBootMs,
                                                              Monitor::Origin::Login,std::move(loginPermit)))
                curvePage->rejectRequest(token);
        });
        connect(curvePage,&CurvePage::loginResult,this,[this](bool active,const QString &message) {
            loginMessage(active ? ui::tr("Übernahme bei Anmeldung bestätigt. Aktueller Zustand unter Kühlung.","Login fan control confirmed. Check Cooling for the current status.") :
                                   ui::tr("Automatische Übernahme nicht bestätigt. ","Automatic control not confirmed. ")+message);
        });
        connect(&monitor,&Monitor::curveConfirmed,curvePage,&CurvePage::curveConfirmed,Qt::QueuedConnection);
        connect(&monitor,&Monitor::backend,curvePage,&CurvePage::setBackend,Qt::QueuedConnection);
        connect(curvePage,&CurvePage::ownerChanged,control,&Control::updateFanOwner);
        auto *startup=settings->startup;
        const auto syncStartup=[startup](const QJsonObject &result) {
            startup->setChecked(result["enabled"].toBool());
            startup->setEnabled(result["ok"].toBool());
            startup->setToolTip(result["ok"].toBool() ?
                ui::tr("Die Lüfterübernahme braucht eine separate Freigabe.","Fan control requires separate permission.") : result["message"].toString());
        };
        syncStartup(autostart());
        connect(startup,&QCheckBox::pressed,this,&Dashboard::cancelLogin);
        connect(startup,&QCheckBox::clicked,this,[this,syncStartup](bool enabled) {
            const auto result=autostart(enabled);
            syncStartup(result["ok"].toBool() ? result : autostart());
            curvePage->syncLogin();
            shell_->message(result["ok"]==true ?
                (result["enabled"]==true ? ui::tr("Autostart im Infobereich aktiviert.","Tray startup enabled.") :
                                           ui::tr("Autostart deaktiviert.","Autostart off.")) : result["message"].toString());
        });
        connect(shell_,&center::Shell::changed,this,[this,syncStartup] {
            curveAlias=false;
            if (currentPage()=="notifications") notices_->setAvailable(tray && tray->messagesAvailable());
            if (currentPage()=="settings") {
                syncStartup(autostart());
                curvePage->syncLogin();
                settings->setTrayAvailable(tray && tray->available());
            }
            refreshLabels();
        });
        liveExpiry.setSingleShot(true);
        liveExpiry.setTimerType(Qt::PreciseTimer);
        connect(&liveExpiry,&QTimer::timeout,this,&Dashboard::refreshLabels);
        connect(&monitor,&Monitor::sample,this,&Dashboard::updateSample,Qt::QueuedConnection);
        connect(&monitor,&Monitor::cooling,control,&Control::updateCooling,Qt::QueuedConnection);
        connect(control,&Control::oasisMonitoring,this,[this](bool active){
            monitor.externalCooling.store(active,std::memory_order_relaxed);
        });
        connect(control,&Control::refreshRequested,this,[this]{monitor.refresh=true;});
        // Only the XDG launcher is eligible. Opening a tab, restoring the
        // ordinary application or ticking a box never starts a fan session.
        if (login) prepareLogin();
        connect(qApp,&QCoreApplication::aboutToQuit,this,[this] {
            if (!shutdown.started()) startShutdown();
            shutdown.drainOnExit();
            modes_->finish(true);
            benchmark->drainOnExit();
            home_->drainOnExit();
        });
        monitor.start();
    }
    void restore() {
        if (isMinimized()) setWindowState(windowState() & ~Qt::WindowMinimized);
        show();
        raise();
        activateWindow();
    }
    void showDiagnostics() {shell_->go("diagnostics");}
    void showEnergy() {shell_->go("energy");}
    void showBenchmark() {shell_->go("benchmark");}
    void showCurves() {
        shell_->go("cooling");
        curvePage->openEditor();
        curveAlias=true;
    }
    void preparePreview() {
        // Allow the local profile map to populate, then collect Home data.
        showEnergy();
        shell_->go("dashboard");
    }
    void preview(const QString &folder) {
        const auto capture=[&](const QString &name) {
            QCoreApplication::sendPostedEvents(nullptr,QEvent::LayoutRequest);
            grab().save(folder+"/KeyTempControl-"+name+".png");
        };
        // Keep the original numbered previews available to existing users.
        const QStringList previous{"dashboard","diagnostics","cooling","energy","gaming","benchmark","oasis","settings"};
        auto order=console::pages;
        // Capture both consumers of the live process snapshot before leaving Dashboard.
        order.move(order.indexOf("processes"),1);
        for (const auto &name:order) {
            if (name=="curves") showCurves();
            else if (!shell_->go(name)) continue;
            capture(name);
            const auto idx=previous.indexOf(name);
            if (idx>=0) capture(QString::number(idx+1));
        }
        showEnergy();
        capture("Energie");
        shell_->go("gamermode");capture("Profile");
        showCurves();capture("Kurven");
        shell_->go("performance");capture("Kuehlleistung");
        shell_->go("network");capture("Netzwerk");
        shell_->go("gaming");capture("Gaming");
        shell_->go("incidents");capture("Vorfaelle");
    }
private:
    QString currentPage() const {return curveAlias && shell_->current()=="cooling" ? QString("curves") : shell_->current();}
    bool unavailable() const {
        return recording.confirming() || shutdown.started() || explicitQuit || confirmingClose ||
               closeAfterRun || qApp->activeModalWidget();
    }
    QJsonObject applicationState() const {
        return {{"page",currentPage()},{"visible",isVisible() && !isMinimized()},
                {"busy",switching || unavailable() || writing},{"helper_busy",control->busy() || home_->actionBusy()},
                {"gaming",gamingPage->consoleStatus()},
                {"benchmark_active",benchmark->running()},{"oasis",control->oasisState()},
                {"trace",diagnosis->traceState()},
                {"recording",QJsonObject{{"active",recording.active()},{"unsaved",recording.unsaved()},
                    {"samples",recording.rows().size()},{"bytes",recording.rows().bytes()},{"token",record->revision()}}}};
    }
    QJsonObject applyConsole(const QString &action,const QString &value) {
        const auto refuse=[](const QString &message) {
            return QJsonObject{{"ok",false},{"reason","rejected"},{"message",message}};
        };
        if (switching || unavailable() || writing || !console::validAction(action,value))
            return refuse("Oberfläche belegt oder Aktion ungültig.");
        {
            QScopedValueRollback reserve(switching,true);
            if (action=="trace-start" || action=="trace-stop") {
                if (!diagnosis->applyTrace(action,value))
                    return refuse("Trace bereits geändert, belegt oder nicht verfügbar.");
            } else if (action=="show") {
                if (value=="curves") {showCurves();restore();}
                else if (shell_->go(value)) restore();
                if (currentPage()!=value) return refuse("Seitenwechsel unbestätigt.");
            } else {
                const bool on=action=="start";
                if (value!=record->revision() || on==recording.active())
                    return refuse("Aufnahmezustand geändert. Aktuellen Status lesen.");
                if (on && recording.unsaved())
                    return refuse("Ungesicherte Aufnahme. Zuerst über Diagnose → Messung exportieren.");
                lastRecordClick.start();
                toggle(on);
                if (recording.active()!=on || record->revision()==value)
                    return refuse("Aufnahmewechsel unbestätigt. Status lesen.");
            }
        }
        return {{"ok",true},{"app",applicationState()},{"message","App-Zustand bestätigt."}};
    }
    void quitApp() {
        if (confirmingClose || recording.confirming() || explicitQuit || qApp->activeModalWidget()) return;
        QScopedValueRollback reserve(explicitQuit,true);
        restore();
        close();
    }
    void loginMessage(const QString &message) {
        settings->loginStatus->setText(message);
        shell_->message(message);
    }
    void prepareLogin() {
        LoginPermit permit;
        const auto permission=loginFans(std::nullopt,{},&permit);
        if (permission["ok"]!=true || permission["configured"]!=true) {
            loginMessage(permission["ok"]==true ? ui::tr("Keine automatische Übernahme angefordert.","No automatic fan takeover requested.") :
                         permission["message"].toString());
            return;
        }
        authorized=curve::fromJson(permission["curve"].toObject());
        if (!permit || permission["enabled"]!=true || !authorized || curvePage->config()!=*authorized) {
            loginMessage(ui::tr("Keine automatische Übernahme. Die bestätigte Lüfterkurve fehlt.","Automatic control skipped. The approved fan curve is missing."));
            return;
        }
        if (!QDBusConnection::sessionBus().isConnected() || !reserveLoginAttempt()) {
            loginMessage(ui::tr("Keine automatische Übernahme. Keine neue Anmeldesitzung bestätigt.","Automatic control skipped. No new login session confirmed."));
            return;
        }
        loginPermit=std::move(permit);
        loginCheck.arm(detail::MonitorGate::bootMs());
        monitor.checkingLogin=loginCheck.pending();
        loginMessage(loginCheck.message());
    }
    void cancelLogin() {
        monitor.withdrawLogin();
        if (!loginCheck.pending()) return;
        loginPermit.reset();
        loginCheck.cancel();
        monitor.checkingLogin=false;
        loginMessage(loginCheck.message());
    }
    void checkLogin(const QJsonObject &sample) {
        if (!loginCheck.pending()) return;
        const bool ready=loginCheck.push(sample,detail::MonitorGate::bootMs(),monotonicUs());
        if (loginCheck.pending()) {loginMessage(loginCheck.message());return;}
        monitor.checkingLogin=false;
        if (!ready) loginMessage(loginCheck.message());
        else if (!authorized || !curvePage->requestLogin(*authorized))
            loginMessage(ui::tr("Keine automatische Übernahme. Kurve, Freigabe und Treiber prüfen.","Automatic control skipped. Check the curve, permission and driver."));
        else loginMessage(ui::tr("Lüfterübernahme angefordert. Rückmeldung unter Kühlung.","Fan control requested. See Cooling for confirmation."));
        loginPermit.reset();
    }
    QWidget *measurePage() {
        auto *page=new QWidget;
        auto *v=new QVBoxLayout(page);
        v->setContentsMargins(0,16,0,0);
        v->setSpacing(13);
        const std::array<QString,4> names{"CPU · Tctl","GPU · NVIDIA","CPU · V-Cache",ui::tr("GPU · Leistung","GPU · Power")};
        const std::array<const char*,4> colors{"#ffb573","#58e0c0","#89bdff","#d1a4ff"};
        constexpr std::array<double,4> spans{5.,5.,1000.,20.}; // °C, °C, MHz, W
        auto *grid=new QGridLayout;
        grid->setSpacing(12);
        v->addLayout(grid);
        for (size_t i=0;i<cards.size();++i) {
            auto *block=new QFrame;
            block->setObjectName("box");
            auto *col=new QVBoxLayout(block);
            col->setContentsMargins(16,14,16,14);
            col->setSpacing(6);
            auto &card=cards[i];
            col->addWidget(text(names[i],"plain"));
            col->addWidget(card.number=text("…","metric"));
            card.number->setWordWrap(false);
            card.number->setStyleSheet(QString("color: %1").arg(colors[i]));
            col->addWidget(card.trend=new Trend(QColor(colors[i]),spans[i]));
            col->addWidget(card.info=text(ui::tr("Warte auf Sensor","Waiting for sensor")));
            grid->addWidget(block,0,int(i));
            grid->setColumnStretch(int(i),1);
        }
        auto *box=new QFrame;
        box->setObjectName("box");
        auto *body=new QVBoxLayout(box);
        body->setContentsMargins(17,15,17,13);
        body->setSpacing(10);
        auto *title=new QHBoxLayout;
        title->addWidget(text(ui::tr("Temperatur und Takt","Temperature and clock speed"),"heading"));
        title->addStretch();
        const QStringList legends{"●  CPU (Tctl)","●  GPU",ui::tr("●  V-Cache-Takt","●  V-Cache clock")};
        for (int i=0;i<legends.size();++i) {
            auto *key=text(legends[i]);
            key->setStyleSheet(QString("color: %1").arg(colors.at(i)));
            title->addWidget(key);
        }
        body->addLayout(title);
        graph=new Graph(box);
        body->addWidget(graph,1);
        body->addWidget(info=text(""));
        // The summary always has a sensor line and a resource line.
        info->setMinimumHeight(2*info->fontMetrics().lineSpacing());
        body->addWidget(fans=text(""));
        v->addWidget(box,1);
        auto *bottom=new QHBoxLayout;
        bottom->addStretch();
        bottom->addWidget(duration=text(ui::tr("Nur live","Live only")));
        auto *run=new QPushButton(ui::tr("Messlauf …","Benchmark …"));
        connect(run,&QPushButton::clicked,this,[this]{showBenchmark();});
        bottom->addWidget(run);
        bottom->addWidget(save=new QPushButton("Export …"));
        save->setEnabled(false);
        bottom->addWidget(record=new RecordingButton);
        connect(save,&QPushButton::clicked,this,&Dashboard::exportLog);
        record->onClick([this](bool on) {
            if (switching || confirmingClose || shutdown.started() || writing || recording.confirming() ||
                (lastRecordClick.isValid() && lastRecordClick.elapsed()<QApplication::doubleClickInterval())) {
                record->sync(recording.active());
                return;
            }
            QScopedValueRollback reserve(switching,true);
            lastRecordClick.start();
            toggle(on);
        });
        v->addLayout(bottom);
        return page;
    }
    void toggle(bool on) {
        if (on) {
            record->sync(false);
            if (!recording.start([this]{return confirmDiscard();})) return;
            record->commit(true);
            requestFullPolicies();
            duration->setText(ui::tr("0 Werte","0 samples"));
            shell_->message(ui::tr("Aufnahme im RAM. Nach dem Stoppen als CSV oder JSONL exportieren.","Recording in RAM. Stop to export as CSV or JSONL."));
        } else {
            recording.stop();
            record->commit(false);
            shell_->message(ui::tr("Aufnahme angehalten. Die Messwerte liegen im RAM.","Recording stopped. The samples are in memory."));
        }
        save->setEnabled(!on && !recording.rows().empty());
        recordLink_->setText(on?ui::tr("Aufnahme läuft","Recording"):ui::tr("Messung","Recordings"));
    }
    bool confirmDiscard() {
        return QMessageBox::question(this,ui::tr("Aufnahme im RAM","Recording in memory"),ui::tr("Nicht exportierte Messwerte oder Vorfälle verwerfen?","Discard unexported readings or incidents?"),
                                     QMessageBox::Yes|QMessageBox::Cancel,QMessageBox::Cancel)==QMessageBox::Yes;
    }
    void exportLog() {
        if (writing || recording.active() || recording.confirming() || recording.rows().empty() ||
            confirmingClose || shutdown.started()) return;
        writing=true;
        save->setEnabled(false);
        record->setEnabled(false);
        const auto base=QDir::homePath()+QDateTime::currentDateTime().toString("'/Thermik_'yyyyMMdd_HHmmss");
        QString filter;
        auto path=QFileDialog::getSaveFileName(this,ui::tr("Neue Datei anlegen","Create new file"),base,
                         "CSV (*.csv);;JSON Lines (*.jsonl)",&filter,QFileDialog::DontConfirmOverwrite);
        if (path.isEmpty() || shutdown.started()) {
            writing=false;
            save->setEnabled(true);
            record->setEnabled(true);
            return;
        }
        if (QFileInfo(path).suffix().isEmpty()) path+=filter.startsWith("CSV")?".csv":".jsonl";
        auto job=new QFutureWatcher<QString>(this);
        connect(job,&QFutureWatcher<QString>::finished,this,[this,job,path]{
            const auto error=job->result();
            if (error.isEmpty()) {
                recording.exported();
                record->commit(recording.active());
            }
            shell_->message(error.isEmpty()?ui::tr("Gespeichert   ·   ","Saved   ·   ")+path:error);
            writing=false;
            save->setEnabled(true);
            record->setEnabled(true);
            job->deleteLater();
        });
        job->setFuture(QtConcurrent::run([data=recording.rows(),path]{
            QString error;
            data.save(path,error);
            return error;
        }));
    }
    void updateSample(QJsonObject d,qint64 sampledBootMs) {
        monitor.deliveryPending=false;
        if (shutdown.started()) return;
        const auto readers=d.take("_readers").toObject();
        if (network) {
            const auto preview=network->append(d);
            netView->setGateway(preview.gateway,preview.epoch);
            netView->updateSample(netdiag::displaySample(d));
        }
        const bool current=fan_limits::timely(sampledBootMs,detail::MonitorGate::bootMs());
        const auto visible=current ? d : QJsonObject{};
        freshness.receive(visible);
        diagnosis->push(d,completedBootMs(d,sampledBootMs),readers);
        diagnosticPanel->push(d);
        latest=d;
        benchmark->previewSample(d);
        curvePage->sample(visible);
        monitor.acknowledgeSample(sampledBootMs);
        if (tray && localSession && current) notices_->observe(visible);
        checkLogin(visible);
        if (tray) {
            const bool blockNew=confirmingClose || loginCheck.pending() || curvePage->transitioning();
            // A refused reservation may still be showing its notice. It
            // must never terminate the active rule that blocked the start.
            energy->observe(visible,(benchmark->running() || blockNew) && !energy->ruleActive());
        }
        control->updateFans(visible,localSession && !confirmingClose && !closeAfterRun && !shutdown.started());
        constexpr std::array<const char*,4> keys{"cpu_c","gpu_c","cpu_mhz","gpu_w"};
        for (size_t i=0;i<cards.size();++i)
            cards[i].trend->append(d.value("elapsed_ms").toInteger(),
                                   quality::usable(d,keys[i]) ? d.value(keys[i]) : QJsonValue());
        home_->samples(d);
        energy->appendPower(visible);
        graph->push(d);
        refreshLabels();
        if (recording.active()) {
            if (recording.rows().empty()) d["host"]=hostInfo();
            const bool accepted=recording.append(d);
            duration->setText(QString(ui::tr("%1 Werte","%1 samples")).arg(recording.rows().size()));
            if (!recording.active()) {
                toggle(false);
                if (recording.rows().empty()) shell_->message(ui::tr("Messpunkt zu groß. Aufnahme gestoppt.","Sample too large. Recording stopped."));
                else shell_->message(accepted ? ui::tr("Aufnahmegrenze erreicht. Bitte exportieren.","Recording limit reached. Please export.") :
                    ui::tr("Größenlimit erreicht. Alle bisherigen Messpunkte stehen zum Export bereit.","Size limit reached. All samples so far are ready for export."));
            }
        }
    }
    void showEvent(QShowEvent *event) override {
        QMainWindow::showEvent(event);
        refreshLabels();
    }
    void hideEvent(QHideEvent *event) override {
        home_->visible(false);
        QMainWindow::hideEvent(event);
    }
    void changeEvent(QEvent *event) override {
        QMainWindow::changeEvent(event);
        if (event->type()==QEvent::WindowStateChange) refreshLabels();
    }
    void refreshLabels() {
        // Continue recording and validating every control sample when minimized.
        // Only formatting for the hidden views is deferred.
        home_->visible(!shutdown.started() && isVisible() && !isMinimized());
        if (latest.isEmpty() || !isVisible() || isMinimized() || shutdown.started()) {
            liveExpiry.stop();
            return;
        }
        int remaining=freshness.remainingMs();
        int networkRemaining=remaining;
        const auto net=home::liveNetwork(latest,networkRemaining);
        const auto d=quality::liveView(latest,remaining);
        remaining=std::min(remaining,networkRemaining);
        const auto name=control->updateProfile(d);
        if (remaining) liveExpiry.start(remaining);
        else liveExpiry.stop();
        const auto mode=name=="balanced"?ui::tr("Ausgeglichen","Balanced"):name=="performance"?ui::tr("Leistung","Performance"):
                        name=="power-saver"?ui::tr("Energiesparen","Power saver"):ui::tr("Profil unbekannt","Profile unknown");
        const auto timestamp=QDateTime::fromString(d.value("time").toString(),Qt::ISODateWithMs);
        const bool readingsPresent=d["cpu_c"].isDouble() || d["gpu_c"].isDouble() ||
                                   d["cpu_mhz"].isDouble() || d["gpu_w"].isDouble();
        shell_->live(mode,readingsPresent?timestamp.toLocalTime().toString("HH:mm:ss"):QString{});
        home_->show(d,net,gamingPage->consoleStatus(),mode,
                    {modes_->reserved()?modes_->activeName():energy->activeName(),energy->ruleActive(),
                     modes_->automatic() || energy->automationReady(),modes_->reserved()});
        if (currentPage()=="energy" || currentPage()=="system") energy->push(d);
        if (!graph->isVisible()) return;
        cards[0].set(format(d["cpu_c"]," °C",1),"CCD 1 / 2   "+format(d["ccd1_c"])+" / "+format(d["ccd2_c"]," °C"));
        cards[1].set(format(d["gpu_c"]," °C",1),ui::tr("Auslastung   ","Utilization   ")+format(d["gpu_pct"]," %"));
        cards[2].set(d["cpu_mhz"].isDouble()?format(d["cpu_mhz"].toDouble()/1000.," GHz",2):ui::tr("k. A.","n/a"),
                     !d["cpu_boost"].isBool()?ui::tr("Boost unbekannt","Boost unknown"):d["cpu_boost"].toBool()?ui::tr("CPU-Boost aktiv","CPU boost on"):ui::tr("CPU-Boost aus","CPU boost off"));
        cards[3].set(format(d["gpu_w"]," W",1),ui::tr("Grafiktakt   ","Graphics clock   ")+format(d["gpu_mhz"]," MHz"));
        const auto vram=d["gpu_allocated_mib"].isDouble() ? format(d["gpu_allocated_mib"]," MiB") :
            d["gpu_used_mib"].isDouble() ? format(d["gpu_used_mib"],ui::tr(" MiB inkl. Reserve"," MiB incl. reserved")) : QString(ui::tr("k. A.","n/a"));
        info->setText(readings(d["extra"].toObject()," °C")+ui::tr("\nCPU gesamt   ","\nCPU total   ")+format(d["cpu_pct"]," %",1)+
            ui::tr("    ·    CPU Paket   ","    ·    CPU package   ")+format(d["cpu_w"]," W",1)+"    ·    RAM   "+format(d["ram_used_mib"]," MiB")+
            "    ·    VRAM   "+vram+ui::tr("    ·    Akku   ","    ·    Battery   ")+format(d["battery_pct"]," %"));
        auto rpm=readings(d["fans"].toObject(),ui::tr(" U/min"," rpm"));
        rpm.replace(QString("ktc_xmg")+QChar::Nbsp+"fan",QString(ui::tr("Lüfter","Fan"))+QChar::Nbsp);
        if (d["gpu_fan_pct"].isDouble()) rpm+=ui::tr("   GPU-Lüfter ","   GPU fan ")+format(d["gpu_fan_pct"]," %");
        const auto thermal=!d["gpu_thermal"].isBool()?ui::tr("GPU-Status unbekannt","GPU state unknown"):d["gpu_thermal"].toBool()?
                           ui::tr("GPU thermisch gedrosselt","GPU thermal throttling"):ui::tr("Keine thermische GPU-Drosselung gemeldet","No GPU thermal throttling reported");
        fans->setText((rpm.isEmpty()?ui::tr("Keine Drehzahldaten","No fan speeds"):rpm)+"    ·    "+thermal);
    }
    void startShutdown() {
        home_->shutdown();
        modes_->shutdown();
        gamingPage->shutdown();
        if (network) network->shutdown();
        diagnosis->setClosing(true);
        diagnosis->stopMonitoring();
        diagnosis->bindApplication({});
        diagnosis->applicationState={};
        benchmark->shutdown();
        energy->shutdown();
        control->shutdown();
        cancelLogin();
        liveExpiry.stop();
        closingMessage->setText(ui::tr("Überwachung wird beendet. Eine aktive Lüftersteuerung wird an das Mainboard zurückgegeben.","Stopping monitoring and returning active fans to firmware control."));
        screens->setCurrentWidget(closingMessage);
        shutdown.begin([this] {
            closingMessage->setText(ui::tr("Die Überwachung antwortet noch nicht. Der Lüfterstatus ist unbestätigt. XMG Thermik wartet auf den Abschluss aller Zugriffe.","The monitor has not responded. Fan status is unconfirmed. XMG Thermik is waiting for all operations to finish."));
            if (isMinimized()) showNormal();
        },[this] {finishShutdown();});
    }
    void finishShutdown() {
        if (!gamingPage->settled()) {
            closingMessage->setText(ui::tr("Gaming-Modus beendet die WLAN-Überwachung und prüft die Profilrückgabe.",
                                           "Gaming mode is stopping monitoring and verifying Wi-Fi profile restoration."));
            QTimer::singleShot(gaming::limits::recheck,this,&Dashboard::finishShutdown);
            return;
        }
        if (!modes_->finish()) {
            closingMessage->setText(ui::tr("NVIDIA-Modus wird zurückgegeben …","Restoring NVIDIA mode …"));
            QTimer::singleShot(gaming::limits::recheck,this,&Dashboard::finishShutdown);
            return;
        }
        auto error=monitor.shutdownError();
        if (!error.isEmpty()) error+=ui::tr("\nBitte den Lüfterstatus prüfen.","\nCheck the fan status.");
        if (!modes_->shutdownError().isEmpty()) error+="\n"+modes_->shutdownError();
        if (gamingPage->uncertain()) {
            if (!error.isEmpty()) error+="\n";
            error+=ui::tr("WLAN-Profilwechsel unbestätigt. Bitte das aktive WLAN prüfen.",
                          "Wi-Fi profile switch unconfirmed. Check the active network.");
        }
        if (error.isEmpty()) {
            if (home_->updater()->commit([this](const QString &failure){
                if (failure.isEmpty()) {restartAfterUpdate=true;close();return;}
                closingMessage->setText(failure+ui::tr("\nZum Beenden das Fenster schließen.","\nClose the window to quit."));
                restore();
            })) {
                hide();
                return;
            }
            close();
            return;
        }
        home_->updater()->failedShutdown();
        closingMessage->setText(error+ui::tr("\n\nZum Beenden das Fenster erneut schließen.","\n\nClose the window again to quit."));
        if (isMinimized()) showNormal();
    }
    void closeEvent(QCloseEvent *event) override {
        if (shutdown.started()) {
            const bool done=shutdown.joined() && gamingPage->settled() && modes_->finish() && !home_->updater()->installing();
            event->setAccepted(done);
            if (done) QCoreApplication::quit();
            return;
        }
        event->ignore();
        if (confirmingClose || recording.confirming()) return;
        if (tray && DesktopTray::hideOnClose(settings->keepRunning(),tray->available(),
                                              explicitQuit || closeAfterRun,qApp->isSavingSession())) {
            hide();
            return;
        }
        QScopedValueRollback reserve(confirmingClose,true);
        cancelLogin();
        if (benchmark->running()) {
            event->ignore();
            if (closeAfterRun) return;
            const auto reservation=benchmark->reservation();
            const auto answer=QMessageBox::question(this,ui::tr("Messlauf aktiv","Benchmark in progress"),
                ui::tr("Messlauf abbrechen und nach dem Speichern der verfügbaren Messpunkte schließen?","Cancel the benchmark and quit after saving the available samples?"),
                QMessageBox::Yes|QMessageBox::Cancel,QMessageBox::Cancel);
            if (answer!=QMessageBox::Yes) return;
            // The worker may have finished while the confirmation dialog was open.
            if (benchmark->running()) {
                if (reservation!=benchmark->reservation()) return;
                closeAfterRun=true;
                showBenchmark();
                benchmark->requestClose();
                return;
            }
        }
        if (writing || diagnosis->busy() || control->busy() || home_->actionBusy()) {shell_->message(ui::tr("Bitte den laufenden Vorgang abwarten.","Please wait for the current operation to finish."));event->ignore();return;}
        // Close the receiver before inspecting dirty data: the confirmation
        // dialog itself dispatches D-Bus, timer and worker callbacks.
        diagnosis->setClosing(true);
        if ((recording.unsaved() || diagnosis->unsaved()) && !confirmDiscard()) {
            if (!shutdown.started()) diagnosis->setClosing(false);
            return;
        }
        if (shutdown.started()) return;
        if (benchmark->running() || control->busy() || home_->actionBusy()) {
            diagnosis->setClosing(false);
            shell_->message(ui::tr("Bitte den laufenden Vorgang abwarten.","Please wait for the current operation to finish."));
            return;
        }
        startShutdown();
    }
};
}
static int runGui(int argc,char **argv,QByteArray &restart) {
    ::umask(S_IRWXG|S_IRWXO);
    if (argc==2 && QByteArrayView(argv[1])==ktc::detail::sensorWorkerArg) return ktc::detail::sensorWorker();
    if (argc==2 && QByteArrayView(argv[1])==ktc::presentWorkerArg) return ktc::presentWorker();
    QApplication app(argc,argv);
    ui::english=ktc::Preferences::load().english;
    QLocale::setDefault(QLocale(ui::english.load() ? QLocale::English : QLocale::German));
    QTranslator qtLanguage;
    if (!ui::english && qtLanguage.load("qtbase_de",QLibraryInfo::path(QLibraryInfo::TranslationsPath)))
        app.installTranslator(&qtLanguage);
    app.setStyle("Fusion");
    app.setApplicationName("XMG Thermik");
    app.setDesktopFileName("xmg-thermik");
    app.setWindowIcon(QIcon(":/assets/keytempcontrol.svg"));
    app.setStyleSheet(ktc::center::styleSheet());
    const auto args=app.arguments();
    if (args.size()==3 && args.at(1)=="--replay") {
        ktc::Diagnosis replay(true);
        replay.show();
        replay.load(args.at(2));
        return app.exec();
    }
    if (args.size()==2 && args[1]=="--mark") {
        const auto result=ktc::markCommand({});
        if (result["ok"]!=true) {
            QMessageBox::warning(nullptr,"XMG Thermik",result["message"].toString());
            return 1;
        }
        return 0;
    }
    const bool login=args.size()==2 && args[1]=="--autostart";
    const bool remote=args.size()==2 && args[1]=="--session";
    if (remote || login || args.size()==1 || (args.size()==2 && args[1]=="--diagnostics")) {
        const auto caps=remote ? QJsonObject{} : ktc::sessionCommand({"status"}).value("capabilities").toObject();
        if (remote || caps["mode"]=="watch" || caps["mode"]=="service") {
            if (login) return 0; // A separate recorder already owns the live session.
            ktc::Diagnosis view(true);
            view.follow();
            view.show();
            return app.exec();
        }
    }
    const bool preview=app.platformName()=="offscreen" && args.size()==3 && args.at(1)=="--preview";
    const auto page=args.value(1);
    ktc::WindowActivation window;
    if (!preview && !window.claim()) {
        if (login) return 0; // A duplicate login request must not raise the window.
        return window.forward(page) ? 0 : 1;
    }
    app.setQuitOnLastWindowClosed(false);
    ktc::Dashboard dash(login,preview);
    window.showPage=[&dash](const QString &target) {
        if (target=="--diagnostics") dash.showDiagnostics();
        if (target=="--curves") dash.showCurves();
        if (target=="--benchmark") dash.showBenchmark();
        if (target=="--energy") dash.showEnergy();
        dash.restore();
    };
    if (!login) window.showPage(page);
    if (preview) {
        constexpr int previewDelayMs=12700;
        dash.preparePreview();
        QTimer::singleShot(previewDelayMs,&dash,[&]{dash.preview(args.at(2));dash.close();});
    }
    const int result=app.exec();
    window.showPage={};
    if (dash.restartAfterUpdate) restart=QFile::encodeName(QDir::homePath()+"/.local/bin/xmg-thermik");
    return result;
}
int main(int argc,char **argv) {
    QByteArray restart;
    const int result=runGui(argc,argv,restart);
    if (restart.isEmpty()) return result;
    // Replace the process only after releasing the session and activation bus
    // names. A detached launch before teardown would focus the closing window.
    ::execl(restart.constData(),restart.constData(),static_cast<char *>(nullptr));
    QApplication fallback(argc,argv);
    QMessageBox::warning(nullptr,"XMG Thermik",ui::tr("Update installiert. Bitte XMG Thermik manuell öffnen.",
                                                      "Update installed. Open XMG Thermik manually."));
    return 1;
}
