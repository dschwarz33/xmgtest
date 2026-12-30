#include "app_update.hpp"
#include "center_art.hpp"
#include "language.hpp"
#include <QCheckBox>
#include <QDialog>
#include <QFile>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPointer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QVBoxLayout>
#include <QVersionNumber>
#include <utility>

namespace ktc::home {
namespace {
QSettings settings() {
    return QSettings(QSettings::IniFormat,QSettings::UserScope,"KeyTempControl","desktop");
}
QString stepText(const QString &key) {
    if (key=="checking") return ui::tr("Freigaben auf GitHub prüfen","Checking releases on GitHub");
    if (key=="download") return ui::tr("Quellcode herunterladen","Downloading source");
    if (key=="configure") return ui::tr("CMake und Abhängigkeiten prüfen","Checking CMake and dependencies");
    if (key=="building") return ui::tr("XMG Thermik kompilieren","Building XMG Thermik");
    if (key=="staging") return ui::tr("Programmdateien vorbereiten","Preparing application files");
    if (key=="verifying") return ui::tr("Programmversion prüfen","Verifying application version");
    if (key=="installing") return ui::tr("Programmdateien ersetzen","Replacing application files");
    return {};
}
QString errorText(const QString &key) {
    if (key=="empty") return ui::tr("Noch keine Version freigegeben.","No releases published yet.");
    if (key=="missing") return ui::tr("Python 3, Git und CMake müssen installiert sein.","Python 3, Git and CMake are required.");
    if (key=="timeout") return ui::tr("Zeitlimit überschritten. Bitte erneut prüfen.","Time limit exceeded. Check again.");
    if (key=="busy") return ui::tr("Ein weiteres Update läuft.","Another update is running.");
    if (key=="changed") return ui::tr("Die Freigabe hat sich geändert. Bitte erneut prüfen.","Release changed. Check again.");
    if (key=="mismatch") return ui::tr("Version der Freigabe oder der lokalen Installation stimmt nicht überein.",
                                       "Release or installed version does not match.");
    if (key=="rollback") return ui::tr("Wiederherstellung unvollständig. Bitte die App neu installieren.",
                                       "Rollback incomplete. Please reinstall the app.");
    if (key=="checking" || key=="download") return ui::tr("GitHub nicht erreichbar. Git und Internetverbindung prüfen.",
                                                           "Cannot reach GitHub. Check Git and internet access.");
    if (key=="building" || key=="configure") return ui::tr("Build fehlgeschlagen. Compiler, Ninja, Qt 6 und freien Speicher prüfen.",
                                                            "Build failed. Check compiler, Ninja, Qt 6 and free space.");
    if (key=="io" || key=="staging") return ui::tr("Dateizugriff fehlgeschlagen. Speicherplatz und Schreibrechte prüfen.",
                                                    "File access failed. Check space and permissions.");
    return ui::tr("Update fehlgeschlagen. Installation bitte prüfen.","Update failed. Check the installation.");
}
}

AppUpdate::AppUpdate(QVBoxLayout *panel,QByteArray worker):QObject(panel),worker_(std::move(worker)) {
    if (worker_.isEmpty()) {
        QFile resource(":/tools/app_update.py");
        if (resource.open(QIODevice::ReadOnly)) worker_=resource.readAll();
    }
    status_=center::label(ui::tr("Noch nicht geprüft","Not checked yet"),"medium");
    status_->setWordWrap(true);
    panel->addWidget(status_);
    timing_=center::label({},"sub");
    panel->addWidget(timing_);
    automatic_=new QCheckBox(ui::tr("Beim Start automatisch nach Updates suchen","Check for updates at startup"));
    automatic_->setObjectName("autoUpdate");
    automatic_->setChecked(settings().value("checkUpdates",false).toBool());
    panel->addWidget(automatic_);
    connect(automatic_,&QCheckBox::clicked,this,[this](bool on) {
        auto store=settings();
        store.setValue("checkUpdates",on);
        store.sync();
        if (store.status()!=QSettings::NoError) {
            automatic_->setChecked(!on);
            status_->setText(ui::tr("Vorgabe konnte nicht gespeichert werden.","Could not save setting."));
        }
    });
    auto *buttons=new QHBoxLayout;
    check_=new QPushButton(ui::tr("Jetzt prüfen","Check now"));
    check_->setObjectName("checkUpdate");
    apply_=new QPushButton;
    apply_->setObjectName("applyUpdate");
    cancel_=new QPushButton(ui::tr("Abbrechen","Cancel"));
    cancel_->setObjectName("cancelUpdate");
    for (auto *button:{check_,apply_,cancel_}) {
        button->setCursor(Qt::PointingHandCursor);
        buttons->addWidget(button);
    }
    buttons->addStretch();
    panel->addLayout(buttons);
    changesTitle_=center::label(ui::tr("Versionsverlauf","Version history"),"heading");
    panel->addSpacing(8);
    panel->addWidget(changesTitle_);
    changes_=new QPlainTextEdit;
    changes_->setObjectName("releaseNotes");
    changes_->setReadOnly(true);
    changes_->setMaximumBlockCount(update_limits::maxNotes);
    changes_->setMinimumHeight(110);
    changes_->setMaximumHeight(165);
    QFile history(":/CHANGELOG.md");
    if (history.open(QIODevice::ReadOnly)) {
        // Keep the newest lines. QPlainTextEdit otherwise trims the beginning
        // when an embedded history exceeds its maximum block count.
        QStringList lines;
        while (!history.atEnd() && lines.size()<update_limits::maxNotes) {
            auto line=QString::fromUtf8(history.readLine()).trimmed();
            if (line.startsWith("# ") || line.isEmpty()) continue;
            if (line.startsWith("## ")) line.remove(0,3);
            lines.append(line.remove("**").remove('`'));
        }
        localNotes_=lines.join("\n");
        changes_->setPlainText(localNotes_);
    }
    panel->addWidget(changes_);
    window_=new QDialog(apply_->window(),Qt::Window|Qt::WindowTitleHint|Qt::WindowMinimizeButtonHint);
    window_->setObjectName("updateWindow");
    window_->setWindowTitle("XMG Thermik · Updater");
    window_->setAttribute(Qt::WA_QuitOnClose,false);
    window_->setMinimumWidth(495);
    auto *layout=new QVBoxLayout(window_);
    layout->setContentsMargins(26,22,26,22);
    layout->setSpacing(15);
    layout->addWidget(center::label("XMG Thermik   /   Updater","heading"));
    layout->addWidget(step_=center::label({},"notice"));
    step_->setWordWrap(true);
    layout->addWidget(bar_=new QProgressBar);
    bar_->setTextVisible(false);
    bar_->setFixedHeight(10);
    bar_->setStyleSheet("QProgressBar{background:#29313d;border:0;border-radius:4px;}"
                        "QProgressBar::chunk{background:#63e4b5;border-radius:4px;}");
    layout->addWidget(time_=center::label({},"sub"));
    auto *bottom=new QHBoxLayout;
    bottom->addStretch();
    bottom->addWidget(retry_=new QPushButton(ui::tr("Erneut versuchen","Retry")));
    bottom->addWidget(stop_=new QPushButton(ui::tr("Abbrechen","Cancel")));
    layout->addLayout(bottom);
    connect(retry_,&QPushButton::clicked,this,&AppUpdate::requestInstall);
    connect(stop_,&QPushButton::clicked,this,&AppUpdate::cancel);
    connect(window_,&QDialog::rejected,this,[this]{
        if (armed_ || installing()) window_->show();
        else cancel();
    });
    connect(check_,&QPushButton::clicked,this,&AppUpdate::check);
    connect(apply_,&QPushButton::clicked,this,&AppUpdate::prepare);
    connect(cancel_,&QPushButton::clicked,this,&AppUpdate::cancel);
    connect(&process_,&QProcess::readyReadStandardOutput,this,&AppUpdate::read);
    connect(&process_,&QProcess::finished,this,[this](int code,QProcess::ExitStatus exit){
        read();
        finish(exit==QProcess::NormalExit && !code);
    });
    connect(&process_,&QProcess::errorOccurred,this,[this](QProcess::ProcessError error){
        if (error==QProcess::FailedToStart) {failure_="missing";finish(false);}
    });
    connect(&ticker_,&QTimer::timeout,this,[this]{
        if (phase_==Phase::Ready && waiting_) requestInstall();
        else progress();
    });
    refresh();
}
void AppUpdate::startup() {
    if (automatic_->isChecked()) check();
}
bool AppUpdate::busy() const {
    return phase_==Phase::Preparing || phase_==Phase::Confirming || phase_==Phase::Installing ||
           phase_==Phase::Cancelling;
}
void AppUpdate::refresh() {
    const bool ready=phase_==Phase::Ready;
    check_->setEnabled(!closing_ && phase_==Phase::Idle && !worker_.isEmpty());
    apply_->setVisible(ready || (phase_==Phase::Idle && !candidate_.isEmpty()));
    apply_->setEnabled(!closing_ && !armed_ && (ready || phase_==Phase::Idle));
    apply_->setText(ready?ui::tr("Installation fortsetzen","Resume installation"):
                            ui::tr("Update installieren","Install update"));
    retry_->setVisible(ready && !armed_ && !closing_ && !waiting_);
    stop_->setEnabled(!armed_ && !closing_ && (ready || phase_==Phase::Preparing));
    cancel_->setVisible(ready || phase_==Phase::Checking || phase_==Phase::Preparing);
    cancel_->setEnabled(!armed_ && !closing_);
    timing_->setVisible(ticker_.isActive());
    if (worker_.isEmpty()) status_->setText(ui::tr("Update-Modul fehlt.","Update module missing."));
}
void AppUpdate::check() {
    if (closing_ || phase_!=Phase::Idle || worker_.isEmpty()) return;
    phase_=Phase::Checking;
    candidate_.clear();
    sha_.clear();
    notes_.clear();
    changesTitle_->setText(ui::tr("Versionsverlauf","Version history"));
    changes_->setPlainText(localNotes_);
    start({"check",KTC_VERSION});
}
void AppUpdate::prepare() {
    if (closing_ || armed_) return;
    if (phase_==Phase::Ready) {requestInstall();return;}
    if (phase_!=Phase::Idle || candidate_.isEmpty()) return;
    phase_=Phase::Confirming;
    refresh();
    auto *box=new QMessageBox(QMessageBox::Question,ui::tr("Update installieren?","Install update?"),
        ui::tr("XMG Thermik %1 jetzt installieren und neu starten?",
               "Install XMG Thermik %1 and restart now?").arg(candidate_),
        QMessageBox::Ok|QMessageBox::Cancel,apply_->window());
    box->button(QMessageBox::Ok)->setText(ui::tr("Ja, installieren","Yes, install"));
    box->setInformativeText(ui::tr("Der Updater lädt den Quellcode von dschwarz33/xmgtest und kompiliert ihn mit deinen Benutzerrechten. "
        "Danach beendet er XMG Thermik, installiert das Update und öffnet die App wieder. Einstellungen und Treiber bleiben erhalten.",
        "The updater downloads and builds source from dschwarz33/xmgtest as your user, then closes XMG Thermik, installs the update "
        "and reopens the app. Settings and drivers are preserved."));
    box->setDetailedText("Commit "+sha_);
    box->setDefaultButton(QMessageBox::Cancel);
    box->setAttribute(Qt::WA_DeleteOnClose);
    connect(box,&QMessageBox::finished,this,[this](int result){
        if (closing_ || phase_!=Phase::Confirming) return;
        if (result!=QMessageBox::Ok) {phase_=Phase::Idle;refresh();return;}
        phase_=Phase::Preparing;
        showUpdater();
        start({"prepare",KTC_VERSION,candidate_,sha_});
    });
    box->open();
}
void AppUpdate::showUpdater() {
    window_->setWindowTitle("XMG Thermik "+candidate_+" · Updater");
    bar_->setRange(0,0);
    window_->show();
    window_->raise();
}
void AppUpdate::requestInstall() {
    if (closing_ || phase_!=Phase::Ready || armed_ || !requestQuit) return;
    // Poll only transient work such as an OASIS watch. After an explicit
    // cancelled quit, a new attempt must always be requested by the user.
    waiting_=pendingWork && pendingWork();
    if (waiting_) {
        stage_=ui::tr("Warte auf den laufenden Vorgang","Waiting for the current operation");
        refresh();
        progress();
        return;
    }
    armed_=true;
    stage_=ui::tr("XMG Thermik sicher beenden","Closing XMG Thermik safely");
    refresh();
    progress();
    const QPointer<AppUpdate> self(this);
    requestQuit();
    if (!self || closing_) return;
    // The user may have kept an unsaved recording or another operation is busy.
    armed_=false;
    stage_=ui::tr("Noch nicht beendet. Offene Vorgänge prüfen und erneut versuchen",
                  "App still running. Check pending work, then retry");
    progress();
    refresh();
}
void AppUpdate::failedShutdown() {
    if (phase_==Phase::Ready) {
        armed_=false;
        cancel();
    }
    window_->hide();
}
void AppUpdate::start(const QStringList &arguments) {
    failure_.clear();
    installed_=false;
    last_=0;
    elapsed_.start();
    ticker_.start(update_limits::progressTick);
    stage_=stepText("checking");
    progress();
    refresh();
    process_.start("/usr/bin/python3",QStringList{"-I","-B","-c",QString::fromUtf8(worker_)}+arguments);
}
void AppUpdate::progress() {
    const auto seconds=elapsed_.elapsed()/1000;
    status_->setText(stage_+" …");
    step_->setText(candidate_+"   ·   "+stage_+" …");
    timing_->setText(ui::tr("%1 s verstrichen   ·   letzte Meldung vor %2 s","%1 s elapsed   ·   last progress %2 s ago")
                     .arg(seconds).arg(seconds-last_));
    time_->setText(timing_->text());
}
void AppUpdate::read() {
    while (process_.canReadLine()) {
        const auto obj=QJsonDocument::fromJson(process_.readLine(update_limits::messageBytes)).object();
        const auto step=obj["step"].toString();
        last_=elapsed_.elapsed()/1000;
        if (step=="failed") failure_=obj["reason"].toString();
        else if (step=="candidate" && phase_==Phase::Checking) {
            const auto v=obj["version"].toString(),sha=obj["commit"].toString();
            if (QRegularExpression(R"(^[0-9]{1,6}(\.[0-9]{1,6}){2}$)").match(v).hasMatch() &&
                QRegularExpression("^[0-9a-f]{40}$").match(sha).hasMatch()) {
                candidate_=v;
                sha_=sha;
            }
        } else if (step=="note" && phase_==Phase::Checking && !sha_.isEmpty() && obj["commit"]==sha_ &&
                   notes_.size()<update_limits::maxNotes && obj["text"].isString()) {
            auto line=obj["text"].toString();
            if (line.startsWith("## ")) line.remove(0,3);
            notes_.append(line);
        } else if (step=="ready" && phase_==Phase::Preparing) {
            phase_=Phase::Ready;
            bar_->setRange(0,1);
            bar_->setValue(1);
            stage_=ui::tr("Installation bereit","Ready to install");
            refresh();
            // The confirmation and process read callbacks must finish first.
            QTimer::singleShot(0,this,&AppUpdate::requestInstall);
        } else if (step=="installed" && phase_==Phase::Installing && obj["version"]==candidate_) {
            installed_=true;
        } else if (ticker_.isActive() && !stepText(step).isEmpty()) {
            stage_=stepText(step);
            const int total=obj["total"].toInt(),done=obj["done"].toInt();
            if (total>0 && done>=0 && done<=total) {
                bar_->setRange(0,total);
                bar_->setValue(done);
                stage_+=QString("   ·   %1 / %2").arg(done).arg(total);
            } else bar_->setRange(0,0);
            progress();
        }
    }
}
void AppUpdate::finish(bool success) {
    ticker_.stop();
    waiting_=false;
    const auto previous=std::exchange(phase_,Phase::Idle);
    window_->hide();
    if (previous==Phase::Installing) {
        if (success && installed_) phase_=Phase::Installed;
        auto callback=std::move(finished_);
        callback(phase_==Phase::Installed?QString{}:errorText(failure_));
        return;
    }
    if (closing_) return;
    if (previous==Phase::Cancelling) status_->setText(ui::tr("Abgebrochen.","Cancelled."));
    else if (!success || previous!=Phase::Checking || candidate_.isEmpty()) status_->setText(errorText(failure_));
    else if (QVersionNumber::fromString(candidate_)>QVersionNumber::fromString(KTC_VERSION)) {
        const auto text=ui::tr("XMG Thermik %1 ist verfügbar.","XMG Thermik %1 is available.").arg(candidate_);
        status_->setText(text+"   ·   "+sha_.left(8));
        changesTitle_->setText(ui::tr("Neu in %1","New in %1").arg(candidate_));
        changes_->setPlainText(notes_.isEmpty()?ui::tr("Versionshinweise konnten nicht geladen werden.",
                                                       "Release notes unavailable."):notes_.join("\n"));
        refresh();
        if (notify) notify(text);
        return;
    } else status_->setText(ui::tr("Du verwendest die aktuelle Version.","You are up to date."));
    candidate_.clear();
    refresh();
}
void AppUpdate::cancel() {
    if (armed_ || (phase_!=Phase::Ready && phase_!=Phase::Preparing && phase_!=Phase::Checking)) return;
    const auto previous=std::exchange(phase_,Phase::Cancelling);
    ticker_.stop();
    status_->setText(ui::tr("Abbruch läuft …","Cancelling …"));
    step_->setText(status_->text());
    refresh();
    if (previous==Phase::Ready) process_.closeWriteChannel();
    else process_.terminate();
}
void AppUpdate::shutdown() {
    closing_=true;
    if (!armed_ || phase_!=Phase::Ready) cancel();
}
bool AppUpdate::commit(std::function<void(QString)> finished) {
    if (!closing_ || !armed_ || phase_!=Phase::Ready || !finished) return false;
    phase_=Phase::Installing;
    stage_=stepText("installing");
    bar_->setRange(0,0);
    progress();
    refresh();
    window_->show();
    finished_=std::move(finished);
    process_.write("install\n");
    process_.closeWriteChannel();
    return true;
}
void AppUpdate::drainOnExit() {
    if (process_.state()==QProcess::NotRunning) return;
    process_.closeWriteChannel();
    if (phase_==Phase::Installing) process_.waitForFinished();
    else if (!process_.waitForFinished(int(update_limits::cleanup.count()))) {
        process_.kill();
        process_.waitForFinished();
    }
}
}
