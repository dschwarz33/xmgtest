#include "curvepage.hpp"
#include "autostart.hpp"
#include "curve_autosave.h"
#include <QDir>
#include "monitor_shutdown.hpp"
#include "quality.hpp"
#include "telemetry.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QFile>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSemaphore>
#include <QMouseEvent>
#include <QSpinBox>
#include <QComboBox>
#include <QLineEdit>
#include "modes.hpp"
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <cassert>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#include <vector>

namespace {
const QJsonObject live{{"cpu_c",75},{"gpu_c",66},{"elapsed_ms",33},
    {"fans",QJsonObject{{"ktc_xmg fan1",4000},{"ktc_xmg fan2",3900}}}};
QJsonObject recent(QJsonObject sample) {
    sample["mono_us"]=ktc::monotonicUs();
    return sample;
}

// Drag the point at its displayed chart coordinates. Send more than one
// intermediate position so that the history must coalesce the gesture.
void drag(QWidget *plot,int temp,int startDuty,int desiredDuty,bool returnToStart=false,
          int minimum=ktc::curve::minDuty) {
    constexpr double left=53,rightInset=38,top=15,bottomInset=27,lowC=35,highC=100;
    const auto x=left+(temp-lowC)*(plot->width()-rightInset-left)/(highC-lowC);
    const auto y=[&](int duty) {
        return top+(ktc::curve::maxDuty-duty)*(plot->height()-bottomInset-top)/
            (ktc::curve::maxDuty-minimum);
    };
    const auto send=[&](QEvent::Type type,double ordinate) {
        const QPointF pos(x,ordinate);
        QMouseEvent event(type,pos,plot->mapToGlobal(pos),
            type==QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
            type==QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(plot,&event);
    };
    send(QEvent::MouseButtonPress,y(startDuty));
    send(QEvent::MouseMove,y((startDuty+desiredDuty)/2));
    send(QEvent::MouseMove,y(desiredDuty));
    send(QEvent::MouseButtonRelease,y(returnToStart?startDuty:desiredDuty));
}

template<class During>
void choose(QAbstractButton *button,QMessageBox::StandardButton answer,During during) {
    bool asked=false;
    QTimer::singleShot(0,[&] {
        auto *dialog=qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        assert(dialog && dialog->defaultButton()==dialog->button(QMessageBox::Cancel));
        asked=true;
        during();
        dialog->button(answer)->click();
    });
    button->click();
    assert(asked);
}
void untilFeedbackExpires() {
    QEventLoop events;
    QTimer::singleShot(ktc::curve::maxAgeMs+ktc::defaultIntervalMs,Qt::PreciseTimer,&events,&QEventLoop::quit);
    events.exec();
}

void checkAutosave(const QTemporaryDir &sandbox) {
    using namespace ktc;
    const auto basePath=sandbox.filePath("KeyTempControl/curves.json");
    const auto draftPath=sandbox.filePath(QStringLiteral("KeyTempControl/")+curve_draft::notebookFile);
    const auto base=curve::gaming();
    auto edited=base;
    edited.predictive=true;
    QString error;
    assert(curve::save(base,error));
    assert(autostart(true)["enabled"]==true);
    assert(loginFans(true,curve::toJson(base))["enabled"]==true);
    {
        CurvePage page;
        QObject::connect(&page,&CurvePage::requested,[]{assert(false);});
        QObject::connect(&page,&CurvePage::loginRequested,[]{assert(false);});
        page.findChild<QCheckBox *>("predictiveCooling")->click();
        assert(page.config()==edited && !QFile::exists(draftPath));
    }
    assert(QFile::exists(draftPath) && curve::loadSaved(error)==base);
    assert(loginFans()["enabled"]==true && loginFans()["curve"]==curve::toJson(base));
    {
        CurvePage manual;
        assert(manual.config()==edited);
        assert(manual.findChild<QPushButton *>("curveOpenDraft")->isHidden());
        // Login may start only the approved base. Keep the unapproved draft
        // intact and accessible for explicit editing after handback.
        CurvePage launch(nullptr,true);
        assert(launch.config()==base);
        assert(!launch.findChild<QPushButton *>("curveOpenDraft")->isHidden());
        int logins=0;
        QObject::connect(&launch,&CurvePage::loginRequested,[&]{++logins;});
        QObject::connect(&launch,&CurvePage::requested,[]{assert(false);});
        launch.setBackend(true,false,"Mainboard",true,true);
        launch.sample(recent(live));
        assert(!launch.requestLogin(edited) && !logins);
        assert(launch.requestLogin(base) && logins==1);
    }
    {
        CurvePage launch(nullptr,true);
        launch.findChild<QPushButton *>("curveOpenDraft")->click();
        assert(launch.config()==edited && !launch.requestLogin(base));
        assert(launch.findChild<QPushButton *>("curveOpenDraft")->isHidden());
    }
    assert(loginFans()["enabled"]==true && curve::loadSaved(error)==base);
    assert(autostart(false)["ok"]==true);
    assert(QFile::remove(draftPath) && QFile::remove(basePath));
}

void checkConsentOnSave(const QTemporaryDir &sandbox) {
    using namespace ktc;
    const auto path=sandbox.filePath("KeyTempControl/curves.json");
    QString error;
    assert(curve::save(curve::gaming(),error));
    assert(autostart(true)["enabled"]==true);
    const auto expected=curve::toJson(curve::gaming());
    assert(loginFans(true,expected)["enabled"]==true);
    LoginPermit permit;
    assert(loginFans(std::nullopt,{},&permit)["enabled"]==true && permit);
    const auto folder=sandbox.filePath("autostart");
    assert(QDir().rename(folder,folder+".old"));
    assert(!LoginGuard(permit,expected).valid() && autostart()["enabled"]==false);
    // A non-directory at the same path must fail closed, too.
    QFile obstruction(folder);
    assert(obstruction.open(QIODevice::NewOnly|QIODevice::WriteOnly));
    obstruction.close();
    assert(!LoginGuard(permit,expected).valid() && autostart()["ok"]==false);
    assert(!saveEditedCurve(curve::early(),error) && curve::loadSaved(error)==curve::gaming());
    assert(obstruction.remove() && QDir().rename(folder+".old",folder));
    assert(LoginGuard(permit,expected).valid());
    assert(QFile::rename(path,path+".old"));
    assert(loginFans()["configured"]==true && loginFans()["enabled"]==false);
    CurvePage page;
    auto *login=page.findChild<QCheckBox *>("loginFans");
    auto click=[&](const QString &name) {
        for (auto *item:page.findChildren<QPushButton *>()) {
            if (item->text()!=name) continue;
            assert(item->isEnabled());
            item->click();
            return;
        }
        qFatal("Fehlender Schalter %s",qPrintable(name));
    };
    assert(page.config()==curve::gaming() && login && login->isChecked());
    const int lock=::open(QFile::encodeName(sandbox.filePath("autostart")).constData(),
                          O_DIRECTORY|O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    assert(lock>=0 && ::flock(lock,LOCK_EX|LOCK_NB)==0);
    assert(loginFans()["ok"]==false);
    // The default draft matches an old approval. An unreadable approval
    // must not allow a single save to reactivate automatic fan control.
    click("Als Basis übernehmen");
    assert(!QFile::exists(path));
    assert(!login->isEnabled() && login->checkState()==Qt::PartiallyChecked);
    assert(::flock(lock,LOCK_UN)==0 && loginFans()["enabled"]==false);
    click("Als Basis übernehmen");
    assert(curve::loadSaved(error)==curve::gaming() && loginFans()["configured"]==false);
    choose(login,QMessageBox::Yes,[]{});
    assert(loginFans()["enabled"]==true);
    assert(::flock(lock,LOCK_EX|LOCK_NB)==0);
    click("Früh kühlen");
    click("Als Basis übernehmen");
    assert(curve::loadSaved(error)==curve::gaming());
    click("Gaming");
    click("Als Basis übernehmen");
    assert(login->checkState()==Qt::PartiallyChecked);
    assert(::close(lock)==0);
    page.syncLogin();
    assert(login->isEnabled() && login->isChecked() && loginFans()["enabled"]==true);
    // No change to the saved curve means no revocation.
    click("Als Basis übernehmen");
    assert(loginFans()["enabled"]==true);

    // The power option belongs to the draft and to the exact login permit.
    auto *power=page.findChild<QCheckBox *>("predictiveCooling");
    auto *program=page.findChild<QPushButton *>("programMode");
    auto *board=page.findChild<QPushButton *>("boardMode");
    assert(power && !power->isChecked() && power->isEnabled());
    page.show();
    page.setBackend(true,false,"Mainboard",true,true);
    page.sample(recent(live)); // No wattage. The temperature curve must remain usable.
    quint64 request=0;
    int cancellations=0;
    QObject::connect(&page,&CurvePage::cancelLogin,[&]{++cancellations;});
    QObject::connect(&page,&CurvePage::requested,[&](bool start,quint64 id) {
        assert(id && request!=id && start==(request==0));
        request=id;
    });
    // A direct cancellation handler can lock the editor before the draft changes.
    const auto lockDuringEdit=QObject::connect(&page,&CurvePage::cancelLogin,[&] {
        if (power->isChecked()) page.setBackend(false,true,"Programm",false,true);
    });
    power->click();
    QObject::disconnect(lockDuringEdit);
    assert(!power->isEnabled() && !power->isChecked() && page.config()==curve::gaming());
    page.setBackend(true,false,"Mainboard",true,true);
    cancellations=0;
    power->click();
    auto enabled=curve::gaming();
    enabled.predictive=true;
    assert(cancellations && page.config()==enabled && !request);
    auto *readings=page.findChild<QLabel *>("curvePower");
    assert(readings && readings->text().contains("k. A."));
    auto powerRow=recent(live);
    powerRow["cpu_w"]=54;
    powerRow["gpu_w"]=168;
    page.sample(powerRow);
    assert(readings->text().contains("CPU 54 W") && readings->text().contains("GPU 168 W"));
    powerRow["mono_us"]=ktc::monotonicUs()-ktc::curve::maxAgeMs*ktc::usPerMs;
    page.sample(powerRow);
    assert(!readings->text().contains(" W") && readings->text().contains("k. A."));
    page.sample(recent(live));
    assert(loginFans()["enabled"]==true && curve::loadSaved(error)==curve::gaming());
    assert(!page.requestLogin(curve::gaming()));
    click("Rückgängig");
    assert(!power->isChecked() && page.config()==curve::gaming());
    power->click();
    for (const auto *name:{"Leise","Früh kühlen","Gaming"}) {
        click(name);
        assert(power->isChecked() && page.config().predictive);
    }
    page.openEditor();
    assert(!page.grab().isNull());
    drag(page.findChild<QWidget *>("curvePlot"),45,60,65);
    click("Auf Lüfter 2 kopieren");
    assert(power->isChecked() && page.config().predictive && page.config().fan1==page.config().fan2);
    // Undo the power switch, three presets, one point and the copy.
    constexpr int editedSteps=6;
    for (int step=0;step<editedSteps;++step) click("Rückgängig");
    assert(!power->isChecked() && page.config()==curve::gaming());
    power->click();
    click("Als Basis übernehmen");
    assert(curve::loadSaved(error)==enabled && !login->isChecked() && loginFans()["configured"]==false);
    assert(!page.requestLogin(curve::gaming()));
    CurvePage restored;
    assert(restored.config()==enabled && restored.findChild<QCheckBox *>("predictiveCooling")->isChecked());
    const auto checkPrompt=[&] {
        auto *dialog=qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        assert(dialog && dialog->text().contains("CPU- und GPU-Leistung"));
        assert(!power->isEnabled());
        power->click();
        assert(page.config()==enabled && power->isChecked());
    };
    choose(login,QMessageBox::Yes,checkPrompt);
    assert(loginFans()["curve"]==curve::toJson(enabled));
    page.setBackend(true,false,"Mainboard",true,true);
    page.sample(recent(live));
    choose(program,QMessageBox::Cancel,checkPrompt);
    assert(!request && power->isEnabled() && page.config()==enabled);
    choose(program,QMessageBox::Yes,checkPrompt);
    const auto start=request;
    assert(start && !power->isEnabled());
    page.setBackend(false,true,"Programm",false,true,start);
    power->click();
    assert(!power->isEnabled() && page.config()==enabled);
    board->click();
    assert(request!=start && !power->isEnabled());
    page.setBackend(true,false,"Mainboard",true,true,request);
    assert(power->isEnabled() && power->isChecked());
    power->click();
    click("Als Basis übernehmen");
    assert(loginFans()["configured"]==false && curve::loadSaved(error)==curve::gaming());
    assert(autostart(false)["ok"]==true);
    assert(QFile::remove(path));
}
void checkApplicationProfile() {
    using namespace ktc;
    CurvePage page;
    const auto original=page.config();
    const auto rule=curve::early();
    quint64 start=0,stop=0,ended=0;
    QObject::connect(&page,&CurvePage::requested,[&](bool on,quint64 token,qint64){
        (on ? start : stop)=token;
    });
    QObject::connect(&page,&CurvePage::applicationEnded,[&](quint64 token){ended=token;});
    page.setBackend(true,false,{},true,true);
    assert(!page.startApplication(rule,1));
    page.sample(recent(live));
    assert(page.startApplication(rule,1) && start && !stop);
    assert(page.config()==original && page.effectiveConfig()==rule);
    assert(!page.startApplication(rule,2));
    page.stopApplication(2);
    assert(!stop);
    page.stopApplication(1);
    assert(stop>start);
    page.setBackend(false,true,{},false,true,start);
    assert(!ended);
    page.setBackend(true,false,{},true,true,stop);
    assert(ended==1 && page.effectiveConfig()==original);
    assert(page.startApplication(rule,2));
    page.setBackend(false,true,{},false,true,start);
    page.stopApplication(2);
    assert(stop>start);
    page.setBackend(true,false,{},true,true,stop);
    assert(ended==2 && page.effectiveConfig()==original);
    assert(page.startApplication(rule,3));
    page.rejectRequest(start);
    assert(ended==3 && page.effectiveConfig()==original);
    // Mimic a confirmed session previously started by the user. A profile
    // borrows the running lease without restarting the fans or changing files.
    page.setBackend(false,true,{},false,true);
    const auto owner=page.currentOwner();
    assert(owner);
    int calls=0;
    page.overlay=[&](quint64 session,quint64 token,const std::optional<curve::Curve> &config) {
        assert(session==owner && token==4);
        ++calls;
        return calls==1 ? config==original : !config;
    };
    assert(page.startApplication(original,4));
    page.curveConfirmed(owner,4,0);
    page.stopApplication(4);
    assert(page.transitioning());
    page.curveConfirmed(owner,0,3);
    page.curveConfirmed(owner+1,0,4);
    page.curveConfirmed(owner,4,0);
    assert(page.transitioning() && ended==3);
    page.curveConfirmed(owner,0,4);
    assert(ended==4 && calls==2 && !page.transitioning() && page.currentOwner()==owner);
}
void checkLiveFanFeedback() {
    ktc::CurvePage page;
    QObject::connect(&page,&ktc::CurvePage::requested,[]{assert(false);});
    page.show();
    const auto fan=[&](int i){return page.findChild<QLabel *>(QString("curveFan%1Feedback").arg(i))->text();};
    auto data=live;
    page.setBackend(true,false,"",true,true);
    page.sample(recent(data));
    assert(fan(1).contains("4000 U/min") && fan(1).contains("Kurve"));
    page.setBackend(false,true,"",false,true);
    assert(fan(1).contains("unbestätigt") && !fan(1).contains("Kurve"));
    data["fan_mode"]="program";
    data["fan_errno"]=0;
    data["fan_request1_pct"]=67;
    data["fan_readback1_pct"]=100;
    data["fan_readback2_pct"]=92;
    page.sample(recent(data));
    assert(fan(1).contains("Bestätigt 100 %") && !fan(1).contains("67 %") && fan(1).contains("4000 U/min"));
    assert(fan(2).contains("Bestätigt 92 %") && fan(2).contains("3900 U/min"));
    data["fans"]=QJsonObject{{"ktc_xmg fan2",3888}};
    data.remove("fan_readback2_pct");
    page.sample(recent(data));
    assert(fan(1).contains("Drehzahl fehlt") && fan(1).contains("100 %"));
    assert(fan(2).contains("3888 U/min") && fan(2).contains("unbestätigt"));
    data["fan_errno"]=1;
    page.sample(recent(data));
    assert(!fan(1).contains("100 %"));
    data["fan_errno"]=0;
    // Real telemetry has per-field quality. An invalid channel must never hide
    // the other channel or a valid zero, nor leave an older reading visible.
    auto row=recent(data);
    row["schema"]=ktc::telemetrySchema;
    row["fans"]=QJsonObject{{"ktc_xmg fan1",4000},{"ktc_xmg fan2",0}};
    row["fan_readback2_pct"]=92;
    QJsonObject quality;
    for (const QString key:{"fans.ktc_xmg fan1","fans.ktc_xmg fan2","fan_mode","fan_errno",
                            "fan_readback1_pct","fan_readback2_pct"}) {
        const bool stale=key=="fans.ktc_xmg fan1" || key=="fan_readback2_pct";
        quality[key]=QJsonObject{{"unit",ktc::expectedUnit(key)},{"source","test"},
                                 {"mono_us",row["mono_us"]},{"age_ms",0},{"state",stale?"stale":"valid"}};
    }
    row["quality"]=quality;
    page.sample(row);
    assert(fan(1).contains("veraltet") && !fan(1).contains("4000") && fan(1).contains("100 %"));
    assert(fan(2).contains("0 U/min") && fan(2).contains("unbestätigt") && !fan(2).contains("92 %"));
    row["quality"]=QJsonObject{{"fans.ktc_xmg fan1",QJsonObject{{"state","error"}}}};
    page.sample(row);
    assert(fan(1).contains("ungültig") && !fan(1).contains("U/min"));
    data["fan_mode"]="mainboard";
    page.sample(recent(data));
    assert(fan(1).contains("unbestätigt"));
    page.setBackend(true,false,"",true,true);
    assert(!fan(1).contains("Bestätigt") && fan(1).contains("Kurve"));
}

void checkOwnershipExpiry() {
    using ktc::detail::MonitorGate;
    ktc::CurvePage page;
    page.show();
    auto *program=page.findChild<QPushButton *>("programMode");
    auto *board=page.findChild<QPushButton *>("boardMode");
    auto *editor=page.findChild<QWidget *>("curveEditor");
    auto *notice=page.findChild<QLabel *>("notice");
    QString mirrored;
    QObject::connect(&page,&ktc::CurvePage::ownerChanged,[&](const QString &text) {mirrored=text;});
    quint64 token=0;
    bool requestedStart=false;
    QObject::connect(&page,&ktc::CurvePage::requested,[&](bool start,quint64 id,qint64 requestedBootMs) {
        assert(ktc::fan_limits::timely(requestedBootMs,MonitorGate::bootMs()));
        assert(id!=0 && id!=token);
        token=id;
        requestedStart=start;
    });
    const auto now=MonitorGate::bootMs();
    page.sample(recent(live));
    page.setBackend(false,true,"Alt",false,true,0,now-ktc::curve::maxAgeMs);
    page.setBackend(true,false,"Zukunft",true,true,0,now+ktc::curve::maxAgeMs);
    page.setBackend(true,false,"Alt",true,true,0,now-ktc::quality::maxAgeMs("fan_mode"));
    assert(mirrored.isEmpty() && !board->isChecked() && !program->isChecked() && !program->isEnabled());
    // A queued CHECK keeps only its remaining lifetime. Its age does not
    // restart at delivery, even with new measurements still arriving.
    ktc::CurvePage passive;
    passive.show();
    auto *passiveBoard=passive.findChild<QPushButton *>("boardMode");
    const auto earlier=MonitorGate::bootMs()-ktc::quality::maxAgeMs("fan_mode")+ktc::curve::maxAgeMs;
    passive.setBackend(true,false,"Mainboard",true,true,0,earlier);
    assert(passiveBoard->isChecked());
    page.setBackend(false,true,"Programm aktiv",false,true);
    assert(mirrored=="Programm aktiv" && program->isChecked() && !editor->isEnabled());
    untilFeedbackExpires();
    assert(!passiveBoard->isChecked());
    assert(!board->isChecked() && !program->isChecked() && !program->isEnabled());
    assert(board->isEnabled() && !editor->isEnabled() && notice->text().contains("unbestätigt"));
    assert(mirrored==notice->text() && !notice->text().contains("Programm aktiv"));
    board->click();
    const auto firstStop=token;
    assert(firstStop && !requestedStart && !board->isEnabled());
    assert(mirrored.contains("Warte"));
    page.hide();
    untilFeedbackExpires();
    assert(mirrored==notice->text() && mirrored.contains("unbestätigt") && !board->isEnabled());
    page.setBackend(true,false,"Späte Rückgabe",true,true,firstStop);
    page.show();
    assert(!board->isChecked() && !editor->isEnabled());
    board->click();
    assert(token==firstStop && !program->isEnabled());
    // Only a fresh status confirming continued ownership permits another STOP.
    page.setBackend(false,true,"Programm aktiv",false,true);
    assert(board->isEnabled() && program->isChecked() && !program->isEnabled());
    board->click();
    assert(!requestedStart && token!=firstStop);
    const auto retry=token;
    board->click();
    assert(token==retry);
    page.setBackend(true,false,"Mainboard",true,true,token);
    page.sample(recent(live));
    assert(board->isChecked() && program->isEnabled() && editor->isEnabled());
    choose(program,QMessageBox::Yes,[]{});
    assert(requestedStart && board->isEnabled() && !board->isChecked());
    const auto start=token;
    board->click();
    assert(!requestedStart && token!=start);
    page.setBackend(false,true,"Später Start",false,true,start);
    page.setBackend(false,true,"Alte Meldung",false,true);
    page.setBackend(false,true,"Falsche Antwort auf STOP",false,true,token);
    assert(!program->isChecked() && !board->isEnabled());
    page.setBackend(false,false,"Rückgabe offen",false,true,token);
    assert(!program->isChecked() && !board->isChecked() && !editor->isEnabled() && !board->isEnabled());
    const auto withdrawal=token;
    board->click();
    assert(token==withdrawal);
    page.setBackend(true,false,"Mainboard",true,true);
    assert(mirrored=="Mainboard" && board->isChecked() && editor->isEnabled());
    page.sample(recent(live));
    choose(program,QMessageBox::Yes,[&] {
        assert(!program->isEnabled() && !editor->isEnabled());
        program->click();
        assert(token==withdrawal);
    });
    assert(requestedStart && token!=withdrawal);
    page.rejectRequest(withdrawal);
    assert(board->isEnabled());
    page.rejectRequest(token);
    assert(!board->isEnabled() && !program->isEnabled() && !editor->isEnabled());
    page.setBackend(false,true,"Zurückgewiesener Start",false,true,token);
    assert(!program->isChecked());
    page.setBackend(true,false,"Aktueller Status",true,true);
    assert(editor->isEnabled() && program->isEnabled());
}

// Hold the simulated driver reply until the GUI itself releases it. A
// blocking join, premature completion or duplicate shutdown fails this test.
void checkShutdown(bool sessionExit) {
    class Worker final : public QThread {
    public:
        QSemaphore ready,release;
        bool stopped=false;
        void run() override {
            ready.release();
            release.acquire();
            stopped=isInterruptionRequested();
        }
    } worker;
    ktc::detail::MonitorShutdown shutdown(worker);
    QEventLoop events;
    bool stalled=false,responsive=false;
    int callbacks=0;
    worker.start();
    assert(worker.ready.tryAcquire(1,ktc::curve::maxAgeMs));
    shutdown.begin([&] {
        assert(!shutdown.joined() && responsive);
        stalled=true;
        worker.release.release();
    },[&] {
        assert(shutdown.joined() && worker.wait(0) && worker.stopped);
        ++callbacks;
        events.quit();
    });
    shutdown.begin([]{assert(false);},[]{assert(false);});
    assert(shutdown.started() && !shutdown.joined());
    if (sessionExit) {
        QObject::connect(qApp,&QCoreApplication::aboutToQuit,&events,[&] {
            if (responsive) return;
            responsive=true;
            // A duplicate exit must not unwind the first shutdown while
            // the simulated driver is still using the worker.
            QTimer::singleShot(0,&events,[]{QCoreApplication::exit();});
            QTimer::singleShot(0,&events,[&] {
                worker.release.release();
            });
            shutdown.drainOnExit();
            assert(shutdown.joined());
        });
        QTimer::singleShot(0,&events,[]{QCoreApplication::exit();});
        assert(QCoreApplication::exec()==0);
    } else {
        QTimer::singleShot(0,&events,[&] {responsive=true;});
        events.exec();
    }
    assert(responsive && stalled!=sessionExit && callbacks==1 && shutdown.joined());
}
}
int main(int argc,char **argv) {
    QTemporaryDir sandbox;
    assert(sandbox.isValid());
    qputenv("XDG_CONFIG_HOME",sandbox.path().toLocal8Bit());
    qputenv("HOME",sandbox.path().toLocal8Bit());
    qputenv("XDG_RUNTIME_DIR",sandbox.path().toLocal8Bit());
    QApplication app(argc,argv);
    checkLiveFanFeedback();
    checkAutosave(sandbox);
    checkConsentOnSave(sandbox);
    qputenv("XDG_SESSION_ID","test1");
    assert(ktc::reserveLoginAttempt() && !ktc::reserveLoginAttempt());
    qputenv("XDG_SESSION_ID","test2");
    assert(ktc::reserveLoginAttempt() && !ktc::reserveLoginAttempt());
    ktc::CurvePage page;
    std::vector<bool> requests;
    quint64 token=0;
    QObject::connect(&page,&ktc::CurvePage::requested,[&](bool active,quint64 id) {assert(id!=0 && token!=id);token=id;requests.push_back(active);});
    int loginRequests=0,cancellations=0;
    QObject::connect(&page,&ktc::CurvePage::loginRequested,[&]{++loginRequests;});
    QObject::connect(&page,&ktc::CurvePage::cancelLogin,[&]{++cancellations;});
    auto *login=page.findChild<QCheckBox *>("loginFans");
    assert(login && !login->isEnabled() && !login->isChecked());
    assert(ktc::autostart(true)["enabled"]==true);
    page.syncLogin();
    assert(!login->isEnabled()); // The built-in fallback is not a saved curve.
    auto *board=page.findChild<QPushButton *>("boardMode");
    auto *program=page.findChild<QPushButton *>("programMode");
    assert(page.findChildren<QSpinBox *>().empty());
    assert(!page.findChild<QWidget *>("curvePlot")->parentWidget()->isHidden());
    auto *editor=page.findChild<QWidget *>("curveEditor");
    auto button=[&](const QString &name)->QPushButton * {
        for (auto *item:page.findChildren<QPushButton *>())
            if (item->text()==name) return item;
        qFatal("Fehlender Schalter %s",qPrintable(name));
    };
    assert(board && program && editor);
    assert(!board->isChecked() && !program->isEnabled() && editor->isEnabled());
    assert(page.config().fan2[4]==ktc::curve::maxDuty);
    assert(page.config()==ktc::curve::gaming());
    page.setBackend(true,false,{});
    assert(!program->isEnabled());
    page.sample(recent(live));
    assert(!program->isEnabled());
    page.show();
    assert(program->isEnabled());
    page.hide();
    auto delayed=live;
    delayed["mono_us"]=ktc::monotonicUs()-ktc::curve::maxAgeMs*ktc::usPerMs;
    page.sample(delayed);
    page.show();
    assert(!program->isEnabled());
    auto invalid=recent(live);
    invalid["quality"]=QJsonObject{{"cpu_c",QJsonObject{{"state","stale"}}}};
    page.sample(invalid);
    assert(!program->isEnabled());
    page.sample(recent(live));
    assert(program->isEnabled());
    page.setBackend(false,false,"Nur Lesetreiber");
    assert(!program->isEnabled());
    page.resize(910,600);
    assert(!page.grab().isNull());

    auto *plot=page.findChild<QWidget *>("curvePlot");
    auto *copy=page.findChild<QPushButton *>("copyCurve");
    auto *undo=page.findChild<QPushButton *>("undoCurve");
    auto *fan1=button("Lüfter 1");
    auto *fan2=button("Lüfter 2");
    assert(plot && plot->isVisible() && undo && copy && fan1->isChecked());
    assert(!undo->isEnabled() && !copy->isEnabled());
    const auto preset=ktc::curve::gaming();
    // cancelLogin can synchronously revoke editing, clearing the hovered point.
    bool lockedOnPress=false;
    const auto lockDrag=QObject::connect(&page,&ktc::CurvePage::cancelLogin,[&] {
        lockedOnPress=true;
        page.setBackend(false,true,"Programm",false,true);
    });
    drag(plot,60,70,77);
    QObject::disconnect(lockDrag);
    assert(lockedOnPress && !plot->isEnabled() && !plot->testAttribute(Qt::WA_SetCursor));
    assert(page.config()==preset && !undo->isEnabled());
    page.setBackend(true,false,"Mainboard",true,true);
    fan2->click();
    drag(plot,60,70,77,true);
    assert(page.config()==preset && !undo->isEnabled() && cancellations>0);
    drag(plot,60,70,77);
    assert(page.config().fan1==preset.fan1 && page.config().fan2[1]==77);
    assert(page.config().fan2[1]==77 && fan2->isChecked() && !fan1->isChecked());
    copy->click();
    assert(page.config().fan1==page.config().fan2 && page.config().fan1[1]==77);
    undo->click();
    assert(page.config().fan1==preset.fan1 && page.config().fan2[1]==77);
    undo->click();
    assert(page.config()==preset && !undo->isEnabled());
    drag(plot,60,70,100);
    assert(page.config().fan2[1]==preset.fan2[2]);
    drag(plot,60,page.config().fan2[1],50);
    assert(page.config().fan2[1]==preset.fan2[0]);
    const auto limited=page.config();
    drag(plot,85,100,80);
    assert(page.config()==limited && ktc::curve::valid(limited));
    fan1->click();
    drag(plot,45,page.config().fan1[0],65);
    assert(fan1->isChecked() && page.config().fan1[0]==65);
    copy->click();
    assert(page.config().fan2==page.config().fan1 && page.config().fan2[0]==65);
    assert(requests.empty());
    button("Früh kühlen")->click();
    assert(page.config()==ktc::curve::early());
    drag(plot,45,page.config().fan1[0],ktc::curve::minDuty);
    const auto changed=page.config();
    assert(changed.fan1.front()==ktc::curve::minDuty && changed.fan2==ktc::curve::early().fan2);
    drag(plot,45,page.config().fan1[0],ktc::curve::maxDuty);
    assert(page.config().fan1.front()==changed.fan1[1]);
    drag(plot,45,page.config().fan1[0],ktc::curve::minDuty);
    page.findChild<QLineEdit *>("coolingName")->setText("Custom");
    page.findChild<QPushButton *>("saveCooling")->click();
    assert(ktc::modes::load()->curves.value("Custom")==changed);
    auto *profiles=page.findChild<QComboBox *>("coolingProfiles");
    assert(profiles->currentText()=="Custom");
    button("Gaming")->click();
    profiles->activated(profiles->currentIndex());
    assert(page.config()==changed);
    const auto path=sandbox.filePath("KeyTempControl/curves.json");
    assert(!QFile::exists(path));
    button("Als Basis übernehmen")->click();
    assert(QFile::exists(path));
    assert(login->isEnabled() && !login->isChecked());
    button("Gaming")->click();
    assert(page.config()==ktc::curve::gaming() && !login->isEnabled());
    undo->click();
    assert(page.config()==changed && login->isEnabled());
    assert(requests.empty());

    cancellations=0;
    board->click();
    assert(cancellations>0);
    cancellations=0;
    choose(login,QMessageBox::Cancel,[]{});
    assert(cancellations>0 && !login->isChecked() && !ktc::loginFans()["configured"].toBool());
    // A second instance changing the saved file during confirmation must not
    // obtain permission for the replacement or for the previous curve.
    QString error;
    choose(login,QMessageBox::Yes,[&]{assert(ktc::curve::save(preset,error));});
    assert(!login->isChecked() && !login->isEnabled() && ktc::loginFans()["configured"]==false);
    button("Als Basis übernehmen")->click();
    choose(login,QMessageBox::Yes,[&]{assert(ktc::autostart(false)["ok"]==true);});
    assert(!login->isChecked() && !login->isEnabled());
    assert(ktc::autostart(true)["enabled"]==true);
    page.syncLogin();
    choose(login,QMessageBox::Yes,[]{
        assert(ktc::autostart(false)["ok"]==true);
        assert(ktc::autostart(true)["ok"]==true);
    });
    assert(!login->isChecked() && ktc::loginFans()["configured"]==false);
    choose(login,QMessageBox::Yes,[]{});
    assert(login->isChecked() && ktc::loginFans()["enabled"]==true);
    assert(loginRequests==0 && requests.empty());
    assert(ktc::curve::save(preset,error));
    page.syncLogin();
    assert(login->isChecked() && login->isEnabled() && ktc::loginFans()["enabled"]==false);
    login->click(); // An invalid authorization can still be revoked.
    assert(!login->isChecked() && ktc::loginFans()["configured"]==false);
    button("Als Basis übernehmen")->click();
    choose(login,QMessageBox::Yes,[]{});
    button("Gaming")->click();
    assert(login->isChecked() && !page.requestLogin(changed));
    button("Als Basis übernehmen")->click();
    assert(!login->isChecked() && ktc::loginFans()["configured"]==false);
    undo->click();
    assert(page.config()==changed);
    button("Als Basis übernehmen")->click();
    choose(login,QMessageBox::Yes,[]{});
    assert(ktc::loginFans()["curve"]==ktc::curve::toJson(changed));
    assert(loginRequests==0 && requests.empty());

    page.setBackend(true,false,{});
    auto broken=live;
    broken["fans"]=QJsonObject{};
    page.sample(recent(broken));
    assert(!program->isEnabled());
    auto *notice=page.findChild<QLabel *>("notice");
    assert(notice && notice->text().contains("Lüfter 1"));
    page.setBackend(true,false,"Schreibfehler. Mainboard aktiv.");
    assert(notice->text().contains("Schreibfehler") && notice->text().contains("Lüfter 1"));
    broken["fans"]=QJsonObject{{"ktc_xmg fan1",3550}};
    page.sample(recent(broken));
    assert(notice->text().contains("Lüfter 2") && !program->isEnabled());
    page.setBackend(true,false,{});
    page.sample(recent(live));
    cancellations=0;
    choose(program,QMessageBox::Cancel,[]{});
    assert(cancellations>0 && requests.empty() && board->isChecked());
    choose(program,QMessageBox::Yes,[&]{page.setBackend(false,false,"Verbindung verloren");});
    assert(requests.empty() && !program->isEnabled());
    page.setBackend(true,false,{});
    choose(program,QMessageBox::Yes,[&]{page.sample(recent(broken));});
    assert(requests.empty() && !program->isEnabled());
    page.sample(recent(live));
    choose(program,QMessageBox::Yes,[]{});
    assert(requests.size()==1 && requests.back());
    assert(!board->isChecked() && !program->isChecked() && !editor->isEnabled());
    assert(!login->isEnabled() && !page.requestLogin(changed));
    assert(!plot->isEnabled() && !undo->isEnabled() && !fan1->isEnabled());
    drag(plot,60,changed.fan1[1],95);
    assert(page.config()==changed);
    const auto startToken=token;
    page.setBackend(true,false,"Mainboard");
    page.setBackend(false,true,"Falsche Antwort",false,true,startToken+1);
    assert(!editor->isEnabled() && !program->isChecked() && board->isEnabled());
    drag(plot,60,changed.fan1[1],95);
    assert(page.config()==changed);
    page.setBackend(true,true,"Bestätigt",false,false,startToken);
    assert(!plot->isEnabled());
    drag(plot,60,changed.fan1[1],95);
    undo->click();
    assert(program->isChecked() && !board->isChecked() && !plot->isEnabled());
    button("Gaming")->click();
    assert(page.config()==changed);
    board->click();
    assert(requests.size()==2 && !requests.back());
    assert(!program->isChecked() && !board->isChecked());
    page.setBackend(true,false,"Verspätete Antwort",true,false,startToken);
    page.setBackend(true,false,"Periodisch");
    assert(!program->isChecked() && !editor->isEnabled());
    page.setBackend(false,false,"Beendet",true,false,token);
    page.setBackend(true,true,"Doppelte Antwort",false,false,startToken);
    assert(board->isChecked() && !program->isEnabled() && editor->isEnabled());

    assert(plot->isEnabled() && fan1->isEnabled());
    page.setBackend(false,false,"Rückgabe noch nicht bestätigt",false);
    assert(!board->isChecked() && !program->isChecked() && !program->isEnabled());
    page.setBackend(true,false,"Mainboard",true);
    assert(board->isChecked() && program->isEnabled());
    ktc::CurvePage reopened;
    assert(reopened.config()==changed);
    assert(!reopened.findChild<QPushButton *>("boardMode")->isChecked());
    assert(reopened.findChild<QCheckBox *>("loginFans")->isChecked());
    quint64 loginToken=0;
    int results=0;
    QObject::connect(&reopened,&ktc::CurvePage::loginRequested,[&](quint64 id){++loginRequests;loginToken=id;});
    QObject::connect(&reopened,&ktc::CurvePage::loginResult,[&](bool active,const QString &message){
        ++results;
        assert(!active && message.contains("unbestätigt"));
    });
    QObject::connect(&reopened,&ktc::CurvePage::requested,[](bool){assert(false);});
    assert(!reopened.requestLogin(changed));
    reopened.setBackend(true,false,"",false);
    reopened.sample(recent(live));
    assert(!reopened.requestLogin(changed)); // No mainboard acknowledgement.
    reopened.setBackend(true,false,"",true);
    reopened.sample(recent(broken));
    assert(!reopened.requestLogin(changed));
    reopened.sample(recent(live));
    assert(!reopened.requestLogin(preset) && loginRequests==0);
    assert(reopened.requestLogin(changed) && loginRequests==1);
    assert(!reopened.requestLogin(changed));
    reopened.setBackend(true,false,"",true);
    assert(!reopened.requestLogin(changed) && loginRequests==1); // Never retry a failed handoff.
    page.setBackend(true,false,{});
    page.sample(recent(live));
    QThread::msleep(ktc::curve::maxAgeMs+10);
    // The matching reply runs before the queued timeout after UI starvation.
    reopened.setBackend(false,true,"Späte Bestätigung",false,true,loginToken);
    reopened.setBackend(false,true,"Doppelt",false,true,loginToken);
    assert(results==1 && !reopened.findChild<QPushButton *>("programMode")->isChecked());
    assert(reopened.findChild<QPushButton *>("boardMode")->isEnabled());
    assert(!page.requestLogin(changed));
    assert(ktc::autostart(false)["ok"]==true);
    assert(ktc::loginFans()["enabled"]==false);
    assert(ktc::autostart(true)["fan_consent"]==false);
    assert(ktc::loginFans()["enabled"]==false);
    assert(ktc::autostart(false)["ok"]==true);
    page.syncLogin();
    assert(!login->isChecked() && !login->isEnabled());
    program->click(); // expiry event still queued, freshness is checked again before opening any dialog
    assert(!program->isEnabled() && requests.size()==2);

    // The extended curve remains a local draft until explicitly saved. Old
    // drivers can preview and edit it, never take control or authorize login.
    assert(ktc::autostart(true)["enabled"]==true);
    page.syncLogin();
    page.setBackend(true,false,"Mainboard",true,false);
    page.sample(recent(live));
    page.openEditor();
    auto *limits=page.findChild<QLabel *>("curveLimits");
    assert(limits && ktc::curve::anchors(page.config()).size()==5 && program->isEnabled());
    const auto quiet=ktc::curve::quiet();
    auto *quietButton=button("Leise");
    quietButton->click();
    assert(page.config()==quiet && !program->isEnabled() && !login->isEnabled());
    assert(program->toolTip().contains("0.3.5") && limits->text().contains("30 %"));
    assert(page.config().fan2[8]==100 && page.config().fan2[4]==50);
    assert(ktc::curve::minimumAt(page.config(),4)==50);
    assert(ktc::curve::minimumAt(page.config(),0)==30 && ktc::curve::minimumAt(page.config(),7)==95);
    assert(ktc::curve::loadSaved(error)==changed && requests.size()==2);
    assert(!page.grab().isNull());
    fan2->click();
    drag(plot,50,30,34,false,ktc::curve::quietMinDuty);
    assert(page.config().fan2[1]==34 && page.config().fan1==quiet.fan1);
    copy->click();
    assert(page.config().layout==ktc::curve::Layout::Quiet && page.config().fan1[1]==34);
    undo->click();
    undo->click();
    assert(page.config()==quiet);
    drag(plot,80,95,75,false,ktc::curve::quietMinDuty);
    assert(page.config()==quiet); // The temperature floor exceeds the previous point.
    drag(plot,85,100,96,false,ktc::curve::quietMinDuty);
    assert(page.config()==quiet);
    undo->click();
    assert(page.config()==changed && ktc::curve::anchors(page.config()).size()==5 && page.config().fan2[4]==100);
    assert(ktc::curve::minimumAt(page.config(),0)==ktc::curve::minDuty && program->isEnabled());
    quietButton->click();
    button("Als Basis übernehmen")->click();
    assert(ktc::curve::loadSaved(error)==quiet && !login->isEnabled());
    button("Früh kühlen")->click();
    assert(page.config()==ktc::curve::early() && ktc::curve::anchors(page.config()).size()==5);
    undo->click();
    assert(page.config()==quiet && ktc::curve::anchors(page.config()).size()==9 && !program->isEnabled());
    program->click();
    assert(requests.size()==2);
    page.setBackend(true,false,"Mainboard",true,true);
    page.sample(recent(live));
    assert(program->isEnabled() && login->isEnabled());
    choose(program,QMessageBox::Yes,[&]{page.setBackend(true,false,"Mainboard",true,false);});
    assert(requests.size()==2 && !program->isEnabled());
    page.setBackend(true,false,"Mainboard",true,true);
    choose(login,QMessageBox::Yes,[]{});
    assert(login->isChecked() && ktc::loginFans()["enabled"]==true);
    page.setBackend(true,false,"Mainboard",true,false);
    assert(!page.requestLogin(quiet) && loginRequests==1);
    assert(login->isEnabled()); // A previous approval can always be revoked.
    login->click();
    assert(!login->isChecked() && !login->isEnabled() && !ktc::loginFans()["enabled"].toBool());
    assert(requests.size()==2 && loginRequests==1);
    checkApplicationProfile();
    checkOwnershipExpiry();
    checkShutdown(false);
    checkShutdown(true);
}
