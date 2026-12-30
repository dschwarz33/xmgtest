#include "language.hpp"
#include "powermizer.hpp"
#include "powermizer_limits.h"

#include <QComboBox>
#include <QDeadlineTimer>
#include <QHBoxLayout>
#include <QLabel>
#include <QLockFile>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QStandardPaths>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>
#include <algorithm>
#include <optional>

namespace ktc {
namespace powermizer {
int parse(const QByteArray &output) {
    const auto value=output.trimmed();
    if (value.size()!=1) return unknown;
    const auto mode=value.front()-'0';
    return supported(mode)?mode:unknown;
}

namespace {
std::optional<QByteArray> request(const QString &program,const QStringList &args,
                                  const std::atomic<Phase> *cancellable=nullptr) {
    if (cancellable && cancellable->load()==Phase::Closing) return {};
    QProcess process;
    process.setStandardInputFile(QProcess::nullDevice());
    const QDeadlineTimer limit(commandTimeout);
    process.start(program,QStringList{"--no-config","-t"}+args);
    while (!limit.hasExpired() && (!cancellable || cancellable->load()!=Phase::Closing)) {
        const auto remaining=limit.remainingTime();
        const auto budget=cancellable ? std::min<qint64>(remaining,cancellationInterval.count()) : remaining;
        if (process.waitForFinished(int(budget))) {
            if (process.exitStatus()!=QProcess::NormalExit || process.exitCode()!=0) return {};
            return process.readAllStandardOutput();
        }
        if (process.error()!=QProcess::Timedout) break;
    }
    if (process.state()!=QProcess::NotRunning) {
        process.kill();
        process.waitForFinished(int(killTimeout.count()));
    }
    return {};
}

Result updateMode(const QString &program,const QString &runtime,int expected,int target,std::atomic<Phase> &phase) {
    if (phase.load()==Phase::Closing) return {};
    const QString attribute=QStringLiteral("[gpu:0]/GPUPowerMizerMode");
    bool committed=false;
    const auto query=[&] {
        const auto reply=request(program,{"-q",attribute},committed?nullptr:&phase);
        return reply ? parse(*reply) : unknown;
    };
    if (target==unknown) {
        const int mode=query();
        return {mode,supported(mode)?QString():ui::tr("Nicht verfügbar. NVIDIA-Treiber und NV-CONTROL-Zugriff prüfen.","Unavailable. Check the NVIDIA driver and NV-CONTROL access.")};
    }
    if (runtime.isEmpty()) return {unknown,ui::tr("Sitzungsverzeichnis fehlt. Keine Änderung.","Session directory missing. No change.")};
    QLockFile lock(runtime+"/ktc-cooling.lock");
    lock.setStaleLockTime(0);
    if (!lock.tryLock(0)) return {expected,ui::tr("Messlauf oder Steuerung aktiv. Keine Änderung.","Benchmark or fan control active. No change.")};
    return change(expected,target,query,[&](int mode){
        auto checking=Phase::Checking;
        if (!supported(mode) || !phase.compare_exchange_strong(checking,Phase::Committed)) return false;
        // Once committed, preserve the lock through the assignment and readback,
        // even if the UI has already gone away. Neither step touches a widget.
        committed=true;
        return request(program,{"-a",attribute+"="+QString::number(mode)}).has_value();
    });
}
}
Applied apply(int target,const std::shared_ptr<std::atomic<Phase>> &phase,const QString &program) {
    if (!phase || !supported(target)) return {unknown,unknown,ui::tr("Ungültiger GPU-Modus.","Invalid GPU mode.")};
    const auto runtime=QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    const auto start=updateMode(program,runtime,unknown,unknown,*phase);
    if (!supported(start.mode)) return {unknown,unknown,start.note.isEmpty()?ui::tr("Abgebrochen.","Cancelled."):start.note};
    if (start.mode==target) return {target,target,{}};
    const auto result=updateMode(program,runtime,start.mode,target,*phase);
    if (result.mode!=target || phase->load()!=Phase::Committed)
        return {unknown,unknown,result.note.isEmpty()?ui::tr("GPU-Wechsel abgebrochen.","GPU change cancelled."):result.note};
    return {start.mode,target,{}};
}
QString restore(const Applied &state,const QString &program) {
    if (!state.changed()) return {};
    std::atomic<Phase> phase=Phase::Checking;
    const auto runtime=QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    const auto result=updateMode(program,runtime,state.selected,state.previous,phase);
    return result.mode==state.previous ? QString{} : result.note;
}
}

PowerMizer::PowerMizer(QWidget *parent,const QString &program):QWidget(parent),
    program_(program.isEmpty()?QStringLiteral("/usr/bin/nvidia-settings"):program),
    phase_(std::make_shared<std::atomic<powermizer::Phase>>(powermizer::Phase::Checking)) {
    auto *layout=new QVBoxLayout(this);
    layout->setContentsMargins(0,0,0,0);
    layout->setSpacing(3);
    auto *line=new QHBoxLayout;
    auto *title=new QLabel("NVIDIA PowerMizer");
    line->addWidget(title);
    modes_=new QComboBox;
    modes_->setObjectName("nvidiaMode");
    modes_->setAccessibleName(ui::tr("NVIDIA-Leistungsmodus","NVIDIA power mode"));
    modes_->addItem(ui::tr("Adaptiv","Adaptive"),powermizer::adaptive);
    modes_->addItem(ui::tr("Maximale Leistung bevorzugen","Prefer maximum performance"),powermizer::performance);
    modes_->addItem(ui::tr("Automatisch","Automatic"),powermizer::automatic);
    modes_->setCurrentIndex(-1);
    modes_->setPlaceholderText(ui::tr("Nicht verfügbar","Unavailable"));
    modes_->setToolTip(ui::tr("Adaptiv folgt der Auslastung. Automatisch überlässt die Auswahl dem Treiber. Maximale Leistung kann den Verbrauch und die Temperatur erhöhen.","Adaptive tracks usage. Automatic lets the driver decide. Maximum performance can increase power and temperature."));
    line->addWidget(modes_,1);
    modes_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    modes_->setMinimumContentsLength(12);
    layout->addLayout(line);
    auto *buttons=new QHBoxLayout;
    buttons->addWidget(reload_=new QPushButton(ui::tr("Aktualisieren","Refresh")));
    buttons->addWidget(apply_=new QPushButton(ui::tr("Übernehmen …","Apply …")));
    layout->addLayout(buttons);
    note_=new QLabel(ui::tr("NVIDIA-Modus noch nicht gelesen.","NVIDIA mode not yet read."));
    note_->setObjectName("sub");
    note_->setTextFormat(Qt::PlainText);
    note_->setWordWrap(true);
    layout->addWidget(note_);
    connect(modes_,&QComboBox::currentIndexChanged,this,[this]{refresh();});
    connect(reload_,&QPushButton::clicked,this,[this]{run();});
    connect(apply_,&QPushButton::clicked,this,[this] {
        if (apply_->isEnabled()) run(modes_->currentData().toInt());
    });
    connect(&job_,&QFutureWatcher<powermizer::Result>::finished,this,[this] {
        if (phase_->load()==powermizer::Phase::Closing) return;
        const auto result=job_.result();
        current_=result.mode;
        modes_->setCurrentIndex(modes_->findData(current_));
        auto description=result.note;
        if (powermizer::supported(current_))
            description=ui::tr("Aktiv · ","Active · ")+modes_->currentText()+"     "+description;
        note_->setText(description);
        busy_=false;
        refresh();
    });
    refresh();
}

PowerMizer::~PowerMizer() {
    shutdown();
}

void PowerMizer::shutdown() {
    phase_->store(powermizer::Phase::Closing);
    refresh();
}

void PowerMizer::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    if (!shown_) {
        shown_=true;
        run();
    }
}

void PowerMizer::refresh() {
    const bool free=!busy_ && phase_->load()!=powermizer::Phase::Closing;
    const bool ready=free && powermizer::supported(current_);
    modes_->setEnabled(ready);
    reload_->setEnabled(free);
    apply_->setEnabled(ready && modes_->currentIndex()>=0 && current_!=modes_->currentData().toInt());
}

void PowerMizer::run(int target) {
    using powermizer::Phase;
    if (busy_ || !isVisible() || phase_->load()==Phase::Closing) return;
    const bool writing=target!=powermizer::unknown;
    if (writing && (!apply_->isEnabled() || !powermizer::supported(target) || target==current_)) return;
    const auto expected=current_;
    busy_=true;
    refresh();
    if (writing) {
        const auto prompt=QString(ui::tr("NVIDIA-Modus für GPU 0 von „%1“ auf „%2“ ändern? Das kann Leistungsaufnahme, Temperatur und Lüfterdrehzahl verändern. Es wird keine Konfigurationsdatei gespeichert.","Change NVIDIA mode for GPU 0 from “%1” to “%2”? This can change power, temperature and fan speeds. No configuration file is saved."))
            .arg(modes_->itemText(modes_->findData(expected)),modes_->itemText(modes_->findData(target)));
        const auto answer=QMessageBox::question(this,ui::tr("PowerMizer ändern","Change PowerMizer"),prompt,
                                                QMessageBox::Yes|QMessageBox::Cancel,QMessageBox::Cancel);
        if (answer!=QMessageBox::Yes || !isVisible() || current_!=expected ||
            modes_->currentIndex()<0 || modes_->currentData().toInt()!=target || phase_->load()==Phase::Closing) {
            modes_->setCurrentIndex(modes_->findData(current_));
            busy_=false;
            refresh();
            return;
        }
    }
    note_->setText(target==powermizer::unknown?ui::tr("NVIDIA-Modus wird gelesen …","Reading NVIDIA mode …"):ui::tr("Modus wird geprüft und übernommen …","Checking and applying mode …"));
    const auto runtime=writing ? QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation) : QString{};
    if (phase_->load()==Phase::Closing) return;
    phase_->store(Phase::Checking);
    job_.setFuture(QtConcurrent::run([program=program_,runtime,expected,target,phase=phase_] {
        return powermizer::updateMode(program,runtime,expected,target,*phase);
    }));
}
}
