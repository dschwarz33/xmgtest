#include "view_choices.hpp"
#include "runview.hpp"
#include "profiledialog.hpp"
#include "benchview.hpp"
#include "runner.hpp"
#include "language.hpp"
#include "steps.hpp"
#include "gpuwork.hpp"
#include <algorithm>
#include "compareview.hpp"
#include "timeline.hpp"
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QGridLayout>
#include <QFrame>
#include <QLabel>
#include <QMessageBox>
#include <QPromise>
#include <QProgressBar>
#include <QPushButton>
#include <QTimer>
#include <QtConcurrentRun>
#include <mutex>
#include <utility>

namespace ktc {
struct RunView::Job {
    runner::RunControl control;
    QStringList args;
    QString kind;
    bool cooling=false;
    std::optional<comparison::Plan> comparison;
    std::mutex progressLock;
    QJsonObject pending;
    Samples published;
};

namespace {
using Phase=runner::RunControl::Phase;
using Request=runner::RunControl::Request;
bool paired(const QString &kind) {
    return kind=="combined" || kind=="steps";
}
QString value(const QJsonValue &v,const QString &unit) {
    return v.isDouble() ? QLocale().toString(v.toDouble(),'f',1)+" "+unit : ui::tr("k. A.","n/a");
}
QString rates(const QJsonObject &measured,const QJsonObject &units,bool combined) {
    const auto primary=value(measured["throughput"],units["throughput_unit"].toString());
    if (!combined) return primary;
    return "CPU   "+value(measured["cpu_throughput"],units["cpu_throughput_unit"].toString())+
           "   ·   GPU   "+primary;
}
QLabel *text(const QString &style="sub") {
    auto *label=new QLabel;
    label->setTextFormat(Qt::PlainText);
    label->setObjectName(style);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return label;
}
}
RunView::RunView(QWidget *parent,Mode mode):QDialog(parent),embedded_(mode==Mode::Embedded) {
    setWindowTitle(ui::tr("Messlauf   ·   XMG Thermik","Benchmark   ·   XMG Thermik"));
    if (embedded_) setWindowFlags(Qt::Widget);
    else {
        setWindowModality(Qt::WindowModal);
        resize(910,710);
    }
    auto *layout=new QVBoxLayout(this);
    if (embedded_) layout->setContentsMargins(0,14,0,0);
    else layout->setContentsMargins(20,16,20,16);
    layout->setSpacing(10);
    settings_=new QFrame;
    settings_->setObjectName("box");
    auto *controls=new QGridLayout(settings_);
    controls->setContentsMargins(14,12,14,12);
    if (embedded_) {
        auto *heading=new QHBoxLayout;
        auto *title=text("heading");
        title->setText(ui::tr("Benchmark vorbereiten","Prepare benchmark"));
        heading->addWidget(title,1);
        auto *compare=new QPushButton(ui::tr("Profilvergleich …","Profile comparison …"));
        compare->setObjectName("compareProfiles");
        connect(compare,&QPushButton::clicked,this,&RunView::prepareComparison);
        heading->addWidget(compare);
        auto *archive=new QPushButton(ui::tr("Aufnahmen vergleichen …","Compare recordings …"));
        connect(archive,&QPushButton::clicked,this,[this]{
            auto *dialog=new CompareView(this);
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            dialog->show();
        });
        heading->addWidget(archive);
        auto *analysis=new QPushButton(ui::tr("Referenzen und Statistik …","References and statistics …"));
        connect(analysis,&QPushButton::clicked,this,[this]{
            auto *dialog=new BenchmarkDialog(this);
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            dialog->show();
        });
        heading->addWidget(analysis);
        layout->addLayout(heading);
        connect(this,&RunView::activityChanged,title,[title,archive,analysis,compare](bool running) {
            compare->setEnabled(!running);
            title->setText(running?ui::tr("Messlauf","Benchmark"):ui::tr("Benchmark vorbereiten","Prepare benchmark"));
            archive->setEnabled(!running);
            analysis->setEnabled(!running);
        });
    }
    workload_=new QComboBox;
    workload_->addItem("Simulation","simulate");
    workload_->addItem(ui::tr("Nur beobachten","Monitor only"),"observe");
    workload_->addItem(ui::tr("CPU mit einem Thread","CPU single thread"),"cpu");
    workload_->addItem(ui::tr("GPU mit CUDA","GPU with CUDA"),"gpu");
    workload_->addItem(ui::tr("CPU + GPU kombiniert","CPU + GPU combined"),"combined");
    workload_->addItem(ui::tr("Stufentest mit CPU und GPU","CPU and GPU step test"),"steps");
    ui::ViewChoice::remember(workload_,"benchmark-workload");
    auto *choose=new QPushButton(ui::tr("Protokoll …","Protocol …"));
    auto *restore=new QPushButton(ui::tr("Standard","Default"));
    choose->setObjectName("chooseProtocol");
    restore->setObjectName("restoreProtocol");
    auto *recipe=text();
    const auto updateRecipe=[this,recipe,choose,restore]{
        const auto kind=workload_->currentData().toString();
        const bool fixed=kind=="steps";
        choose->setEnabled(!fixed);
        restore->setEnabled(!fixed);
        recipe->setToolTip({});
        if (fixed) {
            recipe->setText(ui::tr("Fester Ablauf   ·   10 s Ruhe, %1 Stufen zu je %2 s, 10 s Abkühlung","Fixed schedule   ·   10 s idle, %1 stages of %2 s each, 10 s cooldown")
                            .arg(steps::count).arg(steps::seconds));
            return;
        }
        if (!protocol_.isEmpty()) {
            recipe->setText(QFileInfo(protocol_).fileName());
            recipe->setToolTip(Qt::convertFromPlainText(protocol_));
            return;
        }
        const auto load=kind=="combined" ? runner::combinedLoadSeconds :
                        kind=="gpu" ? runner::gpuLoadSeconds : 5;
        const auto measure=kind=="combined" ? runner::combinedMeasureSeconds :
                           kind=="gpu" ? runner::gpuMeasureSeconds : 15;
        recipe->setText(ui::tr("Systemtest   ·   10 s Ruhe, %1 s Last, %2 s Messung, 10 s Abkühlung","System test   ·   10 s idle, %1 s warm-up, %2 s measurement, 10 s cooldown")
                        .arg(load).arg(measure));
    };
    connect(workload_,&QComboBox::currentIndexChanged,this,updateRecipe);
    updateRecipe();
    controls->addWidget(workload_,0,0);
    controls->addWidget(choose,0,1);
    controls->addWidget(restore,0,2);
    controls->addWidget(recipe,0,3);
    controls->setColumnStretch(3,1);
    intakeKnown_=new QCheckBox(ui::tr("Ansaugluft gemessen","Intake measured"));
    intake_=new QDoubleSpinBox;
    intake_->setSuffix(" °C");
    intake_->setDecimals(1);
    intake_->setRange(0,runner::maxIntakeC);
    intake_->setEnabled(false);

    controls->addWidget(intakeKnown_,1,0);
    controls->addWidget(intake_,1,1);
    auto *air=text();
    air->setText(ui::tr("Optional direkt am Lufteinlass messen. Ohne Messwert bleibt der Vergleich eingeschränkt.","Optionally measure air at the inlet. Without this reading comparisons are limited."));
    controls->addWidget(air,1,2,1,2);
    controls->addWidget(hint_=text(),2,0,1,4);
    layout->addWidget(settings_);
    auto *stepsRow=new QHBoxLayout;
    const std::array labels{ui::tr("01   Ruhe","01   Idle"),ui::tr("02   Lastanlauf","02   Warm-up"),
                            ui::tr("03   Messung","03   Measurement"),ui::tr("04   Abkühlung","04   Cooldown")};
    static_assert(labels.size()==std::tuple_size_v<decltype(stages_)>);
    for (size_t i=0;i<stages_.size();++i) {
        auto *stage=stages_[i]=text();
        stage->setAlignment(Qt::AlignCenter);
        stage->setText(labels[i]);
        stepsRow->addWidget(stage,1);
    }
    showStage("Prepare");
    layout->addLayout(stepsRow);
    layout->addWidget(phase_=text("heading"));
    phase_->setText(embedded_?ui::tr("Live-Vorschau   ·   Noch kein Messlauf gestartet","Live preview   ·   No benchmark started yet"):ui::tr("Bereit für die Eingangsprüfung","Ready for preflight"));
    progress_=new QProgressBar;
    progress_->setTextVisible(false);
    progress_->setFixedHeight(9);
    progress_->setStyleSheet("QProgressBar{background:#28434f;border:none} QProgressBar::chunk{background:#58e0c0}");
    progress_->setValue(0);
    layout->addWidget(progress_);
    layout->addWidget(graph_=new Timeline,1);
    layout->addWidget(result_=text("notice"));
    auto *row=new QHBoxLayout;
    row->addWidget(start_=new QPushButton);
    start_->setObjectName("record");
    row->addWidget(abort_=new QPushButton(ui::tr("Abbrechen","Cancel")));
    row->addStretch();
    row->addWidget(inspect_=new QPushButton(embedded_?ui::tr("Diesen Lauf auswerten …","Review this run …"):ui::tr("Kurven vergleichen …","Compare curves …")));
    if (!embedded_) {
        auto *close=new QPushButton(ui::tr("Schließen","Close"));
        row->addWidget(close);
        connect(close,&QPushButton::clicked,this,&QDialog::reject);
    }
    layout->addLayout(row);
    for (auto *button:findChildren<QPushButton*>()) button->setAutoDefault(false);
    connect(intakeKnown_,&QCheckBox::toggled,intake_,&QWidget::setEnabled);
    connect(workload_,&QComboBox::currentIndexChanged,this,&RunView::refresh);
    connect(choose,&QPushButton::clicked,this,[=,this] {
        auto file=QFileDialog::getOpenFileName(this,ui::tr("Protokoll auswählen","Choose protocol"),{},ui::tr("Protokoll (*.json)","Protocol (*.json)"));
        if (file.isEmpty()) return;
        protocol_=file;
        updateRecipe();
    });
    connect(restore,&QPushButton::clicked,this,[=,this] {
        protocol_.clear();
        updateRecipe();
    });
    connect(start_,&QPushButton::clicked,this,[this]{reserve({},true);});
    connect(abort_,&QPushButton::clicked,this,&RunView::cancel);
    connect(inspect_,&QPushButton::clicked,this,[this]{
        auto *view=new CompareView(this,bundle_);
        view->setAttribute(Qt::WA_DeleteOnClose);
        view->show();
    });
    connect(&job_,&QFutureWatcher<QJsonObject>::finished,this,&RunView::finish);
    // Progress signals only wake the UI. Always read the current job state,
    // even when a notification has spent time in the GUI event queue.
    connect(&job_,&QFutureWatcher<QJsonObject>::progressValueChanged,this,&RunView::syncCancel);
    auto *timer=new QTimer(this);
    timer->setObjectName("benchmarkProgressTimer");
    timer->setInterval(runner::progressPeriod);
    connect(this,&RunView::activityChanged,timer,[timer](bool active) {
        if (active) timer->start();
        else timer->stop();
    });
    connect(timer,&QTimer::timeout,this,[this]{
        const auto job=run_;
        if (!job) return;
        QJsonObject next;
        { std::lock_guard lock(job->progressLock); next=std::exchange(job->pending,{}); }
        if (!next.isEmpty() && job->control.phase()==Phase::Running) display(next);
    });
    refresh();
}
RunView::~RunView() {
    // The pool owns the complete job until return. No worker uses this view.
    if (run_) (void)run_->control.request(Request::Close);
}
void RunView::previewSample(const QJsonObject &sample) {
    // Never mix samples from the dashboard with a started or completed run.
    if (embedded_ && !started_) graph_->push(sample);
}
void RunView::refresh() {
    const auto kind=workload_->currentData().toString();
    const bool ready=!running() && !shuttingDown_;
    settings_->setEnabled(ready);

    const bool needsGpu=kind=="gpu" || paired(kind);
    start_->setText(kind=="steps"?ui::tr("Stufentest vorbereiten …","Prepare step test …"):kind=="combined"?ui::tr("Kombitest vorbereiten …","Prepare combined test …"):
                    kind=="gpu"?ui::tr("GPU-Test vorbereiten …","Prepare GPU test …"):kind=="cpu"?ui::tr("CPU-Test vorbereiten …","Prepare CPU test …"):
                    kind=="observe"?ui::tr("Messung starten …","Start recording …"):ui::tr("Simulation starten …","Start simulation …"));
    start_->setEnabled(ready && (!needsGpu || GpuWork::built()));
    syncCancel();
    inspect_->setEnabled(ready && !bundle_.isEmpty());
    hint_->setText(needsGpu && !GpuWork::built() ?
        ui::tr("CUDA-Unterstützung wurde nicht mitgebaut. Dieser Test steht hier nicht zur Verfügung.","This test requires a build with CUDA support."):
        kind=="steps"?
        ui::tr("Ein CPU-Thread rechnet gleichmäßig. Die CUDA-Einschaltdauer steigt pro Stufe. "
               "Die gemessene GPU-Auslastung kann davon abweichen. Netzbetrieb und Mainboardautomatik erforderlich.",
               "One CPU thread runs continuously. CUDA duty increases with each stage. GPU utilization may differ. Requires AC power and mainboard fan control."):
        kind=="combined"?
        ui::tr("Ein CPU-Thread mit SHA-256 und die GPU mit CUDA rechnen gleichzeitig in kurzen Blöcken mit Pausen. "
               "Beide Durchsätze werden getrennt gemessen. Netzbetrieb und Mainboardautomatik erforderlich.",
               "One SHA-256 CPU thread and CUDA run together in short batches with pauses. Throughput is measured separately. Requires AC power and mainboard fan control."):
        kind=="gpu"?
        ui::tr("RTX 5090 Laptop · FP32 in kurzen Blöcken mit Pausen. Nur bei Netzbetrieb und Mainboardautomatik. Gemessen wird der geprüfte Rechendurchsatz einschließlich Pausen.","RTX 5090 Laptop · Short FP32 batches with pauses. Requires AC power and mainboard fan control. Measures verified throughput including pauses."):
        kind=="cpu"?
        ui::tr("Eine begrenzte SHA-256-Last prüft den Durchsatz im RAM. Nur bei Netzbetrieb, bestätigter Mainboardautomatik und gültigen Sensoren.","A bounded SHA-256 workload tests in-memory throughput. Requires AC power, confirmed mainboard fan control and valid sensors."):
        kind=="observe"?
        ui::tr("Sensoren unter eigener Last aufzeichnen. Starte und beende die Anwendung selbst.","Record sensor data under your own load. Start and stop the application yourself."):
        ui::tr("Die Simulation erzeugt Beispielwerte ohne Hardwarezugriff. Für echte Messungen oben eine Last auswählen.","Simulation generates sample data without hardware access. Select a workload above for real measurements."));
}
void RunView::start(const QString &path) {
    if (!path.isEmpty()) reserve(path,false);
}
void RunView::showStage(const QString &stage) {
    if (activeStage_==stage) return;
    activeStage_=stage;
    static const std::array<QString,std::tuple_size_v<decltype(stages_)>> names{
        "Baseline","Load","Measure","Cooldown"};
    for (size_t i=0;i<stages_.size();++i)
        stages_[i]->setStyleSheet(stage==names[i]
            ? "background:#1d534f;color:#9af5df;padding:6px;border-radius:6px"
            : "background:#182c39;color:#acc3d0;padding:6px;border-radius:6px");
}
void RunView::prepareComparison() {
    if (running() || shuttingDown_ || comparisonSetup_) return;
    auto *dialog=new ProfileDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    comparisonSetup_=dialog;
    connect(dialog,&QDialog::finished,this,[this,dialog](int code){
        if (comparisonSetup_!=dialog) return;
        comparisonSetup_.clear();
        if (code==QDialog::Accepted) reserve({},true,std::nullopt,dialog->plan());
    },Qt::SingleShotConnection);
    dialog->open();
}
void RunView::reserve(QString path,bool chooseOutput,std::optional<CoolingRun> cooling,
                      std::optional<comparison::Plan> comparison) {
    if (running() || shuttingDown_ || comparisonSetup_) return;
    const auto kind=comparison?comparison->workload:cooling?QString("combined"):workload_->currentData().toString();
    if ((kind=="gpu" || paired(kind)) && !GpuWork::built()) return;
    run_=std::make_shared<Job>();
    ++reservation_;
    run_->kind=kind;
    run_->cooling=cooling.has_value();
    run_->comparison=std::move(comparison);
    auto &args=run_->args;
    args={"--workload",kind};
    const auto &protocol=cooling?cooling->protocol:protocol_;
    if (!run_->comparison && kind!="steps" && !protocol.isEmpty()) args<<"--protocol"<<protocol;
    const auto intake=cooling?cooling->intakeC:
        intakeKnown_->isChecked()?std::optional{intake_->value()}:std::nullopt;
    if (intake && !run_->comparison) args<<"--intake-c"<<QString::number(*intake);
    const QPointer<RunView> guard(this);
    refresh();
    emit activityChanged(true);
    if (!guard) return;
    emit progressChanged(ui::tr("Startet","Starting"));
    if (!guard || !mayProceed()) return;
    if (!chooseOutput) return confirm(std::move(path));
    const auto name=QDir::homePath()+QDateTime::currentDateTime().toString("'/XMG_'yyyyMMdd_HHmmss");
    auto *picker=new QFileDialog(this,ui::tr("Neuen Messordner anlegen","Create recording folder"),name);
    picker->setAcceptMode(QFileDialog::AcceptSave);
    picker->setOption(QFileDialog::DontConfirmOverwrite);
    picker->setAttribute(Qt::WA_DeleteOnClose);
    prompt_=picker;
    connect(picker,&QDialog::finished,this,[this,picker](int code){
        if (prompt_!=picker) return;
        prompt_.clear();
        if (code!=QDialog::Accepted || run_->control.phase()!=Phase::Starting) return release();
        confirm(picker->selectedFiles().value(0));
    });
    picker->open();
}
bool RunView::mayProceed() {
    const auto job=run_;
    QPointer<RunView> guard(this);
    const auto check=ruleActive;
    const bool blocked=check && check();
    if (!guard || job!=run_) return false;
    if (job->control.phase()!=Phase::Starting) {
        release();
        return false;
    }
    if (!blocked) return true;
    const auto reason=ui::tr("Beende das aktive Anwendungsprofil, bevor du den Benchmark startest.",
                             "End the active application profile before starting the benchmark.");
    auto *notice=new QMessageBox(QMessageBox::Information,ui::tr("Anwendungsprofil aktiv","Application profile active"),
                                  reason,QMessageBox::Ok,this);
    notice->setAttribute(Qt::WA_DeleteOnClose);
    prompt_=notice;
    connect(notice,&QDialog::finished,this,[this,notice]{
        if (prompt_!=notice) return;
        prompt_.clear();
        release();
    },Qt::SingleShotConnection);
    notice->open();
    return false;
}
void RunView::confirm(QString path) {
    if (path.isEmpty()) return release();
    run_->args<<"--output"<<path;
    const auto &kind=run_->kind;
    if (kind=="cpu" || kind=="gpu" || paired(kind)) {
        const auto prompt=kind=="steps"
            ? ui::tr("Der Stufentest belastet CPU und GPU gleichzeitig für höchstens %1 Sekunden. Ein CPU-Thread rechnet gleichmäßig. Die CUDA-Einschaltdauer steigt in %2 Stufen von %3 % auf %4 %. Die Messgrenzen für den Abbruch liegen bei %5 °C CPU, %6 °C GPU und %7 °C je CPU-Chiplet. ","The step test loads CPU and GPU simultaneously for up to %1 seconds. One CPU thread runs continuously. CUDA duty rises in %2 steps from %3 % to %4 %. The test stops at %5 °C CPU, %6 °C GPU or %7 °C per CPU chiplet. ")
                .arg(steps::totalSeconds).arg(steps::count).arg(steps::dutyPct.front()).arg(steps::dutyPct.back())
                .arg(steps::stopCpuC).arg(steps::stopGpuC).arg(steps::stopCcdC)
            : kind=="combined"
            ? ui::tr("Ein CPU-Thread mit SHA-256 und die GPU mit CUDA laufen gleichzeitig mit Pausen für höchstens %1 Sekunden. ","One SHA-256 CPU thread and CUDA run together with pauses for up to %1 seconds. ")
                .arg(runner::maxCombinedSeconds)
            : kind=="gpu" ? ui::tr("Der CUDA-Test belastet die GPU bis zu %1 Sekunden. ","The CUDA test loads the GPU for up to %1 seconds. ").arg(gpu_detail::maxDurationUs/microsecondsPerSecond)
            : ui::tr("Ein Rechenthread belastet die CPU bis zu 60 Sekunden. ","One thread loads the CPU for up to 60 seconds. ");
        const auto title=kind=="steps"?ui::tr("Stufentest starten","Start step test"):kind=="combined"?ui::tr("CPU und GPU gemeinsam testen","Test CPU and GPU together"):
                         kind=="gpu"?ui::tr("GPU-Test starten","Start GPU test"):ui::tr("CPU-Test starten","Start CPU test");
        QString action;
        if (run_->comparison) {
            const auto &p=*run_->comparison;
            action=ui::tr("Je Lauf gilt die Standardlast. %1 Läufe bei gleichem Aufbau „%2“. A (%3) wird temporär angefordert. B (%4) ist das Ausgangsprofil. Temperaturen und Drehzahlen können steigen. Jetzt starten?",
                          "Each run uses the standard schedule. %1 runs under identical conditions “%2”. A (%3) is held temporarily. B (%4) is the baseline. Temperatures and fan speeds may rise. Start now?")
                       .arg(p.pairs*comparison::sides).arg(p.setup,p.a,p.b);
        } else action=ui::tr("Temperaturen und Lüfterdrehzahlen können steigen. Der Test ändert keine Lüfter- oder Leistungseinstellungen. Jetzt starten?","Temperatures and fan speeds may rise. Fan and power settings remain unchanged. Start now?");
        auto *consent=new QMessageBox(QMessageBox::Question,title,prompt+action,
            QMessageBox::Yes|QMessageBox::Cancel,this);
        consent->setTextFormat(Qt::PlainText);
        consent->setDefaultButton(QMessageBox::Cancel);
        consent->setAttribute(Qt::WA_DeleteOnClose);
        prompt_=consent;
        connect(consent,&QDialog::finished,this,[this,consent](int code){
            if (prompt_!=consent) return;
            prompt_.clear();
            if (code!=QMessageBox::Yes || run_->control.phase()!=Phase::Starting) return release();
            run_->args<<"--apply";
            launch();
        });
        consent->open();
        return;
    }
    launch();
}
void RunView::launch() {
    const QPointer<RunView> guard(this);
    emit progressChanged(ui::tr("Eingangsprüfung","Preflight"));
    if (!guard || !mayProceed()) return;
    started_=true;
    graph_->clear();
    bundle_.clear();
    result_->clear();
    showStage("Prepare");
    phase_->setText(run_->cooling ? ui::tr("Kühlleistung   ·   Eingangsprüfung für CPU und GPU","Cooling   ·   CPU and GPU preflight") :
                    ui::tr("Voraussetzungen werden geprüft …","Checking prerequisites …"));
    progress_->setValue(0);
    if (run_->control.phase()!=Phase::Starting) return release();
    job_.setFuture(QtConcurrent::run([job=run_](QPromise<QJsonObject> &promise){
        if (!job->control.begin()) {
            promise.addResult(QJsonObject{{"phase","Aborted"},{"message",ui::tr("Start zurückgezogen.","Start withdrawn.")}});
            return;
        }
        promise.setProgressRange(int(Phase::Starting),int(Phase::Finishing));
        promise.setProgressValue(int(Phase::Running));
        const auto seal=[&]{
            if (job->control.seal()) promise.setProgressValue(int(Phase::Finishing));
        };
        QJsonObject report;
        try {
            const auto publish=[&](const QJsonObject &update){
                // One pending display update. The runner retains all source rows.
                std::lock_guard lock(job->progressLock);
                job->pending=update;
            };
            if (job->comparison)
                report=comparison::run(*job->comparison,job->args.value(job->args.indexOf("--output")+1),
                                       job->control.stop(),publish,seal);
            else report=runner::runControlled(job->args,job->control.stop(),publish,seal,&job->published);
        } catch (...) {
            report={{"phase","Aborted"},{"message",ui::tr("Messlauf durch internen Fehler beendet.","An internal error stopped the benchmark.")}};
        }
        seal();
        promise.addResult(std::move(report));
    }));
}
void RunView::display(const QJsonObject &update) {
    const QPointer<RunView> guard(this);
    const auto job=run_;
    const auto sample=update["sample"].toObject();
    if (!sample.isEmpty()) graph_->push(sample);
    const auto total=update["total_ms"].toInt();
    const auto elapsed=update["elapsed_ms"].toInt();
    if (total>0) {
        progress_->setRange(0,total);
        progress_->setValue(std::clamp(elapsed,0,total));
    }
    static const QMap<QString,QString> phases{{"Prepare",ui::tr("Prüfung","Preflight")},{"Baseline",ui::tr("Ruhe","Idle")},{"Load",ui::tr("Last","Warm-up")},
        {"Measure",ui::tr("Messung","Measurement")},{"Cooldown",ui::tr("Abkühlung","Cooldown")},{"Complete",ui::tr("Abschluss","Complete")},{"Aborted",ui::tr("Abbruch","Aborted")}};
    // A direct valueChanged connection can close or cancel the current run.
    if (!guard || run_!=job || job->control.phase()!=Phase::Running) return;
    const auto &kind=job->kind;
    showStage(update["phase"].toString());
    auto phase=phases.value(activeStage_,ui::tr("Prüfung","Preflight"));
    if (job->comparison) phase=update["leg"].toString()+"   ·   "+phase;
    auto status=benchmarkMessage(update["message"].toString());
    const int step=sample["step"].toInt();
    if (kind=="steps" && step>0 && step<=int(steps::count)) {
        phase=ui::tr("Stufe %1/%2","Stage %1/%2").arg(step).arg(steps::count);
        const auto frequency=sample["quality"].toObject()["cpu_mhz"].toObject()["state"]=="valid"
            ? value(sample["cpu_mhz"],"MHz") : ui::tr("k. A.","n/a");
        status=ui::tr("CPU %1 · %2   ·   GPU %3 · %4   ·   CUDA-Einschaltdauer %5","CPU %1 · %2   ·   GPU %3 · %4   ·   CUDA duty %5")
            .arg(frequency,value(sample["cpu_w"],"W"),value(sample["gpu_w"],"W"),
                 value(sample["gpu_pct"],"%"),value(sample["duty_pct"],"%"));
    }
    phase_->setText(QString("%1   ·   %2 / %3 s   ·   CPU %4   ·   GPU %5")
       .arg(phase).arg(elapsed/millisecondsPerSecond)
       .arg(total/millisecondsPerSecond).arg(value(update["cpu_c"],"°C"),value(update["gpu_c"],"°C")));
    const bool gotRate=update["throughput"].isDouble() || update["cpu_throughput"].isDouble();
    if (gotRate) status+=(kind=="steps" ? "\n" : "    ")+rates(update,update,paired(kind));
    result_->setText(status);
    emit progressChanged(total>0 ? QString("%1 · %2/%3 s").arg(phase)
        .arg(elapsed/millisecondsPerSecond).arg(total/millisecondsPerSecond) : phase);
    if (guard && run_==job && job->control.phase()==Phase::Running && kind!="simulate" &&
        !sample.isEmpty() && sample["simulation"]!=true && sample["mono_us"].toInteger()>0)
        emit energySample(sample);
}
void RunView::cancel() {
    requestStop(Request::Cancel);
}
void RunView::requestClose() {
    requestStop(Request::Close);
}
void RunView::shutdown() {
    shuttingDown_=true;
    requestClose();
    refresh();
}
void RunView::drainOnExit() {
    if (shuttingDown_) job_.waitForFinished();
}
void RunView::requestStop(Request action) {
    if (action==Request::Cancel && !cancellable_) return;
    const auto job=run_;
    if (!job || !job->control.request(action)) {
        syncCancel();
        return;
    }
    if (prompt_) return prompt_->reject();
    syncCancel();
    if (run_!=job) return;
    if (!job->control.stop()) {
        emit progressChanged(ui::tr("Start zurückgezogen","Start withdrawn"));
        return;
    }
    result_->setText(ui::tr("Abbruch angefordert. Warte auf den Abschluss der Messung.","Cancellation requested. Waiting for the recording to finish."));
    emit progressChanged(ui::tr("Abbruch läuft","Cancelling"));
}
void RunView::syncCancel() {
    const bool enabled=run_ && run_->control.phase()==Phase::Running;
    abort_->setEnabled(enabled);
    if (std::exchange(cancellable_,enabled)!=enabled) emit cancellableChanged(enabled);
}
void RunView::release() {
    run_.reset();
    refresh();
    emit activityChanged(false);
}
void RunView::finish() {
    syncCancel();
    const auto report=job_.result();
    bundle_=report["bundle"].toString();
    const auto assessment=report["assessment"].toObject();
    const bool complete=report["phase"]=="Complete";
    showStage(report["phase"].toString());
    phase_->setText((report["simulation"].toBool()?QString("Simulation   ·   "):QString())+
                    (complete?ui::tr("Messlauf abgeschlossen","Run completed"):ui::tr("Messlauf abgebrochen","Run aborted")));
    if (complete) progress_->setValue(progress_->maximum());
    auto info=benchmarkMessage(report["message"].toString());
    const auto assessmentText=benchmarkMessage(assessment["message"].toString());
    if (!assessmentText.isEmpty() && !info.contains(assessmentText)) info+="   "+assessmentText;
    const auto summary=stepSummary(assessment["steps"].toObject());
    if (!summary.isEmpty() && !info.contains(summary)) info+="\n"+summary;
    const auto core=assessment["steps"].toObject()["worker"].toObject();
    if (core["min_mhz"].isDouble())
        info+=ui::tr("\nTestkern %1 · min. %2 MHz · %3 Werte im Bereich 550 bis 650 MHz","\nTest core %1 · min. %2 MHz · %3 samples from 550 to 650 MHz")
            .arg(core["id"].toInt()).arg(core["min_mhz"].toDouble()).arg(core["near_600mhz"].toInt());
    const auto metrics=assessment["metrics"].toObject();
    if (complete && (metrics["throughput"].isDouble() || metrics["cpu_throughput"].isDouble())) {
        const auto protocol=assessment["protocol"].toObject();
        const bool combined=paired(protocol["runner_workload"].toString()) || paired(run_->kind);
        info+=ui::tr("\nDurchsatz   ·   ","\nThroughput   ·   ")+rates(metrics,protocol,combined);
        info+=ui::tr("\nLeistung   ·   CPU ","\nPower   ·   CPU ")+value(metrics["cpu_w"],"W")+"   ·   GPU "+value(metrics["gpu_w"],"W");
    }
    if (!bundle_.isEmpty()) info+="\n"+bundle_;
    if (run_->comparison) info+="\n"+report["folder"].toString();
    result_->setText(info);
    if (!bundle_.isEmpty()) graph_->setData(run_->published);
    const QPointer<RunView> guard(this);
    if (run_->comparison && !shuttingDown_ && !run_->control.stop()) showProfileReport(this,report);
    else if (run_->cooling) emit coolingFinished(report);
    if (guard) release();
}
void RunView::done(int code) {
    if (running()) {cancel();return;}
    if (!embedded_) QDialog::done(code);
}
}
