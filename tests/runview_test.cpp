#include "runview.hpp"
#include "runner.hpp"
#include "coolingpage.hpp"
#include "language.hpp"
#include "benchview.hpp"
#include "compareview.hpp"
#include "benchmark.hpp"
#include "reference.hpp"
#include "gpuwork.hpp"
#include <QCheckBox>
#include <QFile>
#include <QJsonDocument>
#include <QLabel>
#include "runview_limits.h"
#include <QApplication>
#include <QComboBox>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QKeyEvent>
#include <QMessageBox>
#include <QPushButton>
#include <QSemaphore>
#include <QTemporaryDir>
#include <QThreadPool>
#include <QTimer>
#include <atomic>
#include <cassert>
#include <thread>

namespace {
using ktc::RunView;
using namespace ktc::runview_test;
QSemaphore entered,allowSeal,sealed,allowExit;
std::atomic<int> calls=0;
std::atomic_bool stopped=false;
QStringList received;

void await(QSemaphore &signal) {
    assert(signal.tryAcquire(1,int(timeout.count())));
}
void until(auto predicate) {
    QElapsedTimer wait;
    wait.start();
    while (!predicate()) {
        assert(wait.elapsed()<timeout.count());
        QApplication::processEvents();
        std::this_thread::sleep_for(poll);
    }
}

struct Controls {
    RunView view{nullptr,RunView::Mode::Embedded};
    QPushButton header;
    QPushButton *start=view.findChild<QPushButton*>("record");
    QPushButton *cancel=nullptr;
    QList<bool> activity;
    int cancellations=0;

    Controls() {
        for (auto *button:view.findChildren<QPushButton*>())
            if (button->text()=="Abbrechen") cancel=button;
        assert(start && cancel);
        header.setEnabled(false);
        QObject::connect(&header,&QPushButton::clicked,&view,&RunView::cancel);
        QObject::connect(&view,&RunView::cancellableChanged,&header,&QPushButton::setEnabled);
        QObject::connect(&view,&RunView::activityChanged,&header,[this](bool active){
            activity.append(active);
            header.setVisible(active);
        });
        QObject::connect(&view,&RunView::progressChanged,&header,[this](const QString &text){
            if (text=="Abbruch läuft") ++cancellations;
        });
    }
    void check(bool busy,bool canCancel) const {
        assert(view.running()==busy && start->isEnabled()!=busy);
        assert(cancel->isEnabled()==canCancel && header.isEnabled()==canCancel);
        assert(header.isVisible()==busy);
    }
    void duplicateInputs() {
        QKeyEvent escape(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);
        QApplication::sendEvent(&view,&escape);
        header.click();
        cancel->click();
        view.reject();
        view.cancel();
        view.start("duplicate");
        start->click();
    }
};

void comparisonPreview() {
    Controls ui;
    auto *button=ui.view.findChild<QPushButton*>("compareProfiles");
    assert(button && button->isEnabled());
    const int before=calls;
    button->click();
    auto *dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget());
    assert(dialog);
    auto *choice=dialog->findChild<QComboBox*>("profileQuestion");
    auto *start=dialog->findChild<QPushButton*>("prepareProfileComparison");
    assert(choice && start && !start->isEnabled());
    button->click();
    ui.view.start("blocked");
    assert(QApplication::activeModalWidget()==dialog && !ui.view.running());
    until([&]{return choice->isEnabled();});
    choice->setCurrentIndex(1);
    assert(!start->isEnabled());
    start->click();
    dialog->reject();
    assert(calls==before && !ui.view.running());
}

void profileLock() {
    Controls ui;
    bool blocked=true;
    const int before=calls;
    ui.view.ruleActive=[&]{
        assert(ui.view.running());
        ui.view.start("nested");
        return blocked;
    };
    const auto dismiss=[&]{
        ui.check(true,false);
        auto *notice=qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        assert(notice && notice->text().contains("Anwendungsprofil"));
        notice->button(QMessageBox::Ok)->click();
        ui.check(false,false);
    };
    ui.view.start("locked");
    dismiss();
    blocked=false;
    auto *kind=ui.view.findChild<QComboBox*>();
    kind->setCurrentIndex(kind->findData("cpu"));
    ui.view.start("changed");
    auto *consent=qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
    assert(consent);
    blocked=true;
    consent->button(QMessageBox::Yes)->click();
    dismiss();
    assert(before==calls);
}

QJsonObject measured(int id,int cpu) {
    QJsonObject protocol{{"mode","cooling"},{"block_id",QString::number(id)},{"fan_mode","mainboard"},
        {"stationary_basis","fixture"},{"max_half_drift_k",1},{"technical_tolerance_k",2}};
    for (const auto *key:{"machine","workload","workload_version","load_point","setup",
         "power_source","firmware","driver","kernel","intake_source","throughput_unit"}) protocol[key]="fixture";
    for (const auto *key:{"baseline_span_k","temp_span_k","power_span_w","rpm_span",
         "intake_span_k","baseline_match_k","power_match_w","rpm_match","intake_match_k"}) protocol[key]=1;
    QJsonArray phases;
    int offset=0;
    for (const auto &phase:QStringList{"Prepare","Baseline","Load","Measure","Cooldown","Complete"}) {
        phases.append(QJsonObject{{"phase",phase},{"offset_us",offset}});
        if (phase!="Prepare" && phase!="Complete") {
            protocol[phase.toLower()+"_s"]=2;
            offset+=2*ktc::microsecondsPerSecond;
        }
    }
    QJsonObject m{{"cpu_c",cpu},{"gpu_c",55},{"baseline_cpu_c",48},{"baseline_gpu_c",42},
        {"cpu_w",45},{"gpu_w",85},{"fan1_rpm",3000},{"fan2_rpm",3100},
        {"ambient_c",20},{"delta_cpu_k",cpu-20},{"delta_gpu_k",35},{"throughput",200}};
    QJsonObject sources{{"ambient_c","fixture"},{"throughput","fixture"}},spans;
    QJsonObject curve{{"verified",true},{"cpu_epp","balance_power"},{"cpu_boost",true}};
    for (const auto *key:{"cpu_c","gpu_c","cpu_w","gpu_w","fan1_rpm","fan2_rpm"}) {
        QJsonArray values;
        for (int i=0;i<ktc::thermal::binCount;++i) values.append(m[key]);
        curve[key]=values;
        spans[key]=0;
        sources[key]="fixture";
    }
    return {{"ok",true},{"phase","Complete"},{"benchmark_schema",ktc::benchmarkSchema},{"comparable",true},
        {"issues",QJsonArray{}},{"thermal_curve",curve},{"metrics",m},{"protocol",protocol},{"sources",sources},
        {"half_drift_k",QJsonObject{{"cpu_c",0},{"gpu_c",0}}},{"spans",spans},{"stationary_protocol_met",true},
        {"mode","cooling"},{"profile","balanced"},{"phases",phases},{"session_id",QString::number(id)}};
}

QJsonObject systemTest(int id,int cpu) {
    auto run=measured(id,cpu);
    auto protocol=run["protocol"].toObject();
    protocol["mode"]="system";
    protocol["runner_workload"]="combined";
    protocol["power_source"]="AC0";
    protocol["simulation"]=false;
    protocol["throughput_unit"]="GFLOP/s";
    protocol["cpu_throughput_unit"]="MiB/s";
    QJsonObject host;
    for (auto key:{"cpu","gpu","sku","board","bios","ec"}) host[key]="fixture";
    protocol["host"]=host;
    run["protocol"]=protocol;
    run["mode"]="system";
    run["comparable"]=false;
    auto sources=run["sources"].toObject();
    sources["cpu_throughput"]="SHA-256";
    sources["throughput"]="CUDA FP32 FMA";
    run["sources"]=sources;
    return run;
}

void englishUi() {
    ui::english=true;
    RunView tab(nullptr,RunView::Mode::Embedded);
    ktc::CoolingPage page(&tab);
    ktc::BenchmarkDialog bench;
    ktc::CompareView compare(nullptr);
    assert(page.findChild<QPushButton*>("record")->text().startsWith("Record cooling"));
    assert(tab.findChild<QPushButton*>("record")->text().startsWith("Start simulation"));
    assert(bench.findChild<QPushButton*>("record")->text()=="Analyze");
    assert(compare.windowTitle().contains("Compare curves"));
    assert(ktc::benchmarkReport(measured(1,60)).contains("Temperature curve"));
    ui::english=false;
}

void cooling(const QTemporaryDir &dir) {
    Controls ui;
    ktc::CoolingPage page(&ui.view);
    page.resize(970,690);
    auto *record=page.findChild<QPushButton*>("record");
    assert(record && record->isEnabled()==ktc::GpuWork::built());
    for (auto *box:ui.view.findChildren<QCheckBox*>()) assert(!box->text().contains("PoE"));
    const auto has=[&](const QString &piece){
        for (auto *l:page.findChildren<QLabel*>()) if (l->text().contains(piece)) return true;
        return false;
    };
    const auto save=[&](const QString &file,const QJsonObject &object) {
        QFile output(dir.filePath(file));
        const auto bytes=QJsonDocument(object).toJson();
        assert(output.open(QIODevice::WriteOnly|QIODevice::NewOnly) && output.write(bytes)==bytes.size());
        return dir.filePath(file);
    };
    const auto load=[&](int slot,const QString &file){
        auto *open=page.findChild<QPushButton*>(QString("loadCooling%1").arg(slot));
        assert(open && open->isEnabled());
        open->click();
        auto *picker=qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
        assert(picker && !open->isEnabled() && !record->isEnabled());
        open->click();
        record->click();
        assert(QApplication::activeModalWidget()==picker && !ui.view.running());
        picker->setDirectory(dir.path());
        picker->selectFile(file);
        static_cast<QDialog*>(picker)->accept();
        until([&]{return open->isEnabled();});
    };
    using namespace ktc::cooling_page;
    const auto old=save("old.json",systemTest(50,68));
    const auto clean=save("clean.json",systemTest(51,60));
    auto *open=page.findChild<QPushButton*>("loadCooling0");
    page.loadHistory(old,dir.filePath("no-file.json"));
    page.loadHistory(old,clean);
    until([&]{return open->isEnabled();});
    assert(has("Auswahl unverändert") && !has("old.json") && !has("clean.json"));
    page.loadHistory(old,clean);
    until([&]{return open->isEnabled();});
    assert(has("old.json") && has("clean.json"));
    save("near-old.json",systemTest(52,67));
    load(Current,"near-old.json");
    assert(has("Kühlleistung prüfen · unverbindlicher Hinweis") && has("Keine statistische Aussage"));
    save("tie.json",systemTest(53,64));
    load(Current,"tie.json");
    assert(has("rein visueller Vergleich") && !has("Kühlleistung prüfen"));
    auto changed=systemTest(54,67);
    changed["profile"]="performance";
    save("profile.json",changed);
    load(Current,"profile.json");
    assert(has("Nur zur Ansicht") && !has("Kühlleistung prüfen"));
    changed=systemTest(55,67);
    auto p=changed["protocol"].toObject();
    p["load_s"]=3;
    changed["protocol"]=p;
    save("duration.json",changed);
    load(Current,"duration.json");
    assert(has("Nur zur Ansicht") && !has("Kühlleistung prüfen"));
    load(Current,"old.json");
    assert(has("Nur zur Ansicht") && !has("Kühlleistung prüfen"));
    const auto reference=[&](Slot slot,int id,int temp) {
        const auto filename=QString::number(id)+"ref.json";
        QStringList args{dir.filePath(filename),"Fixture"};
        for (int i=0;i<3;++i) args<<save(QString::number(id+i)+".json",measured(id+i,temp+i-1));
        assert(ktc::referenceCommand(args)["ok"]==true);
        load(slot,filename);
    };
    reference(Clean,1,60);
    reference(Degraded,4,68);
    save("single.json",measured(10,67));
    load(Current,"single.json");
    assert(has("Messung wiederholen") && !has("Kühlleistung prüfen"));
    reference(Current,7,66);
    assert(has("Kühlleistung prüfen") && has("Vor Reinigung"));
    assert(!page.grab().isNull());
    auto invalid=measured(20,65);
    invalid["simulation"]=true;
    save("sim.json",invalid);
    load(Clean,"sim.json");
    assert(has("Auswahl unverändert") && has("1ref.json"));
    auto incomplete=measured(21,65);
    incomplete["thermal_curve"]=QJsonObject{};
    save("missing.json",incomplete);
    load(Clean,"missing.json");
    assert(has("Auswahl unverändert") && has("1ref.json"));
    load(Clean,"single.json");
    assert(has("Nur zur Ansicht") && !has("Kühlleistung prüfen"));
    if (!ktc::GpuWork::built()) return;
    const int before=calls;
    record->click();
    auto *picker=qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
    assert(picker && !record->isEnabled() && !ui.start->isEnabled());
    picker->setDirectory(dir.path());
    picker->selectFile("cooling-run");
    static_cast<QDialog*>(picker)->accept();
    auto *consent=qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
    assert(consent && calls==before && consent->text().contains("CUDA"));
    ui.duplicateInputs();
    consent->button(QMessageBox::Yes)->click();
    await(entered);
    assert(calls==before+1 && received==QStringList({"--workload","combined","--output",
        dir.filePath("cooling-run"),"--apply"}));
    until([&]{return ui.header.isEnabled();});
    record->click();
    assert(!record->isEnabled());
    allowSeal.release();
    await(sealed);
    allowExit.release();
    until([&]{return record->isEnabled();});
    assert(calls==before+1 && !ui.view.running() && has("cooling-run"));
    assert(ui.view.findChild<QComboBox*>()->currentData()=="simulate");
}

void prompts() {
    Controls ui;
    auto *kind=ui.view.findChild<QComboBox*>();
    kind->setCurrentIndex(kind->findData("cpu"));
    const int before=calls;
    ui.start->click();
    auto *picker=qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
    assert(picker);
    ui.check(true,false);
    ui.duplicateInputs();
    assert(QApplication::activeModalWidget()==picker);
    static_cast<QDialog*>(picker)->reject();
    ui.check(false,false);
    ui.view.start("first");
    const auto first=ui.view.reservation();
    assert(first!=0);
    auto *declined=qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
    assert(declined);
    ui.duplicateInputs();
    assert(QApplication::activeModalWidget()==declined);
    declined->button(QMessageBox::Cancel)->click();
    ui.check(false,false);
    assert(!ui.view.reservation());
    ui.view.start("withdraw");
    ui.view.requestClose();
    ui.check(false,false);
    assert(calls==before && ui.cancellations==0);
    ui.view.start("confirmed");
    assert(ui.view.reservation()>first);
    auto *prompt=qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
    assert(prompt);
    ui.check(true,false);
    ui.duplicateInputs();
    assert(QApplication::activeModalWidget()==prompt);
    prompt->button(QMessageBox::Yes)->click();
    await(entered);
    assert(calls==before+1);
    assert(received==QStringList({"--workload","cpu","--output","confirmed","--apply"}));
    until([&]{return ui.header.isEnabled();});
    ui.check(true,true);
    ui.header.click();
    ui.duplicateInputs();
    ui.check(true,false);
    assert(ui.cancellations==1);
    allowSeal.release();
    await(sealed);
    assert(stopped);
    allowExit.release();
    until([&]{return !ui.view.running();});
    ui.check(false,false);
    assert(calls==before+1 && ui.activity==QList<bool>({true,false,true,false,true,false,true,false}));
}

void queued(bool withdraw) {
    auto *pool=QThreadPool::globalInstance();
    QSemaphore busy,resume;
    pool->start([&]{busy.release();await(resume);});
    await(busy);
    Controls ui;
    const int before=calls;
    ui.view.start("queue");
    ui.check(true,false);
    ui.duplicateInputs();
    assert(calls==before && ui.cancellations==0);
    if (withdraw) ui.view.requestClose();
    resume.release();
    if (!withdraw) {
        await(entered);
        assert(calls==before+1 && received.contains("queue") && !stopped);
        until([&]{return ui.header.isEnabled();});
        ui.check(true,true);
        ui.duplicateInputs();
        ui.check(true,false);
        assert(ui.cancellations==1);
        allowSeal.release();
        await(sealed);
        assert(stopped);
        allowExit.release();
    }
    until([&]{return !ui.view.running();});
    ui.check(false,false);
    assert(calls==before+!withdraw && ui.activity==QList<bool>({true,false}));
}

void late() {
    Controls ui;
    const int before=calls;
    ui.view.start("finalizing");
    await(entered);
    until([&]{return ui.header.isEnabled();});
    allowSeal.release();
    await(sealed);
    // Queued GUI signals have not yet run. The worker has already sealed.
    ui.duplicateInputs();
    ui.check(true,false);
    assert(ui.cancellations==0);
    allowExit.release();
    assert(QThreadPool::globalInstance()->waitForDone(int(timeout.count())));
    ui.duplicateInputs();
    assert(ui.cancellations==0 && !stopped && calls==before+1);
    until([&]{return !ui.view.running();});
    ui.check(false,false);
}

void destroy() {
    {
        auto view=std::make_unique<RunView>();
        view->start("destroy");
        await(entered);
    }
    // Progress and result arrive after the receiver has been destroyed.
    allowSeal.release();
    await(sealed);
    assert(stopped);
    allowExit.release();
    assert(QThreadPool::globalInstance()->waitForDone(int(timeout.count())));
    QApplication::processEvents();
}

void exitApplication(QApplication &app) {
    Controls ui;
    const int before=calls;
    ui.view.start("quit");
    await(entered);
    QObject::connect(&app,&QCoreApplication::aboutToQuit,&ui.view,[&]{
        ui.view.shutdown();
        ui.view.shutdown();
        // Qt may already have hidden top-level windows at this point.
        assert(ui.view.running() && !ui.start->isEnabled());
        assert(!ui.cancel->isEnabled() && !ui.header.isEnabled());
        allowSeal.release();
        await(sealed);
        assert(stopped && ui.cancellations==1);
        allowExit.release();
        ui.view.drainOnExit();
    });
    QTimer::singleShot(0,&app,&QCoreApplication::quit);
    app.exec();
    until([&]{return !ui.view.running();});
    ui.view.start("after quit");
    assert(!ui.start->isEnabled() && !ui.view.running() && calls==before+1);
}
} // namespace

bool ktc::runner::mainsOnline() {return false;}

// Link a deterministic worker in place of the hardware-capable implementation.
QJsonObject ktc::runner::runControlled(const QStringList &args,const std::atomic_bool &stop,
    const std::function<void(const QJsonObject &)> &progress,const std::function<void()> &seal,Samples *,const ktc::runner::Trial *) {
    ++calls;
    received=args;
    stopped=stop.load();
    entered.release();
    await(allowSeal);
    progress({{"phase","Measure"},{"message","worker"}});
    seal();
    stopped=stop.load();
    sealed.release();
    await(allowExit);
    assert(stopped==stop.load());
    if (args.contains("combined")) return {{"phase","Complete"},{"ok",true},
        {"bundle",args.at(args.indexOf("--output")+1)},{"assessment",measured(30,64)}};
    return {{"phase",stopped?"Aborted":"Complete"}};
}

int main(int argc,char **argv) {
    QTemporaryDir dir;
    assert(dir.isValid());
    qputenv("HOME",dir.path().toLocal8Bit());
    qputenv("XDG_CONFIG_HOME",dir.path().toLocal8Bit());
    qputenv("XDG_CACHE_HOME",dir.path().toLocal8Bit());
    qputenv("DBUS_SYSTEM_BUS_ADDRESS","unix:path="+dir.filePath("no-system-bus").toUtf8());
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc,argv);
    app.setQuitOnLastWindowClosed(false);
    QThreadPool::globalInstance()->setMaxThreadCount(1);
    englishUi();
    comparisonPreview();
    profileLock();
    cooling(dir);
    prompts();
    queued(false);
    queued(true);
    late();
    destroy();
    exitApplication(app);
    assert(QThreadPool::globalInstance()->waitForDone(int(timeout.count())));
}
