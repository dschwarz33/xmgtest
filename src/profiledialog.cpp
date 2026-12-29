#include "view_choices.hpp"
#include "profiledialog.hpp"
#include "gpuwork.hpp"
#include "language.hpp"
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>
#include <QtConcurrentRun>

namespace ktc {
namespace {
QString pretty(const QJsonValue &v,int precision=2) {
    return v.isDouble()?QLocale().toString(v.toDouble(),'f',precision):ui::tr("k. A.","n/a");
}
QString unit(const QString &metric) {
    if (metric=="p99_ms") return "P99 (ms)";
    if (metric=="cpu_mib_s") return "CPU (MiB/s)";
    return "GPU (GFLOP/s)";
}
QString workloadName(const QString &workload) {
    if (workload=="combined") return ui::tr("Kombilast","Combined");
    if (workload=="cpu") return ui::tr("CPU Einzelthread","CPU single thread");
    if (workload=="gpu") return "CUDA";
    return ui::tr("Spiel","Game");
}

QString reportText(const QJsonObject &report) {
    QStringList lines{report["message"].toString(),report["folder"].toString()};
    if (report["ok"]!=true) {
        for (const auto &v:report["attempts"].toArray()) {
            const auto leg=v.toObject();
            const auto after=leg["after"].toObject()["energy"].toObject();
            lines<<QString("%1   %2   %3   %4").arg(leg["leg"].toString(),leg["target"].toString(),
                leg["returned"]==true?ui::tr("Rückgabe bestätigt","Return confirmed"):
                    ui::tr("Rückgabe offen","Return unconfirmed"),after["tuned"].toString());
        }
        return lines.join('\n');
    }
    lines<<QString("A   %1       B   %2").arg(report["profile_a"].toString(),report["profile_b"].toString());
    lines<<ui::tr("Positive Differenzen sprechen für A. Beim P99 ist eine niedrigere Bildzeit besser.",
                  "Positive differences favour A. Lower P99 frame times are better.");
    if (report["conflict"]==true)
        lines<<ui::tr("Zielkonflikt. Die Arbeitslasten bevorzugen unterschiedliche Profile.",
                      "Trade-off. The workloads favour different profiles.");
    for (const auto &v:report["channels"].toArray()) {
        const auto row=v.toObject();
        const auto pairs=row["pairs"].toArray();
        const auto winner=row["winner"].toString();
        lines<<""<<QString("%1  ·  %2  ·  %3  ·  %4")
            .arg(workloadName(row["workload"].toString()),unit(row["metric"].toString()),
                 ui::tr("%1 verwertbare Paare","%1 valid pairs").arg(pairs.size()),
                 winner=="open"?ui::tr("Vorteil offen","No clear advantage"):ui::tr("Vorteil für ","Advantage for ")+winner);
        int index=0;
        for (const auto &p:pairs) {
            const auto pair=p.toObject();
            lines<<QString("  %1  %2     A %3     B %4     Δ %5    (%6 %)").arg(++index)
                .arg(pair["order"].toString(),pretty(pair["a"]),pretty(pair["b"]),pretty(pair["gain"]),pretty(pair["gain_pct"]));
        }
        lines<<ui::tr("  Median Δ %1     Streuung Δ %2     Wiederholstreuung %3",
                      "  Median Δ %1     SD Δ %2     Repeat spread %3")
            .arg(pretty(row["median"]),pretty(row["spread"]),pretty(row["repeat"]));
    }
    lines<<""<<ui::tr("Einzelläufe und gemeldete Begrenzungen","Individual runs and reported limits");
    for (const auto &v:report["runs"].toArray()) {
        const auto row=v.toObject();
        lines<<QString("%1   %2   %3   %4").arg(row["start"].toString(),row["tuned"].toString(),
            workloadName(row["workload"].toString()),row["setup"].toString());
        if (row["workload"]=="game") {
            lines<<QString("  P99 %1 ms    %2 FPS    %3 frames").arg(pretty(row["p99_ms"]),pretty(row["fps"]),pretty(row["frames"],0));
            continue;
        }
        lines<<QString("  CPU %1 W    %2 MHz (CPPC)    %3 J/MiB    GPU %4 W    NVML enforced %5 W")
            .arg(pretty(row["cpu_w"]),pretty(row["cpu_mhz"],0),pretty(row["joule_mib"],4),pretty(row["gpu_w"]),pretty(row["gpu_enforced_limit_w"]));
        const auto flags=row["reported_limits"].toObject();
        QStringList limits;
        for (auto it=flags.begin();it!=flags.end();++it) limits<<it.key()+" × "+QString::number(it.value().toInt());
        lines<<ui::tr("  Startmittel CPU/GPU %1/%2 °C   Plattform %3   Meldungen %4",
                      "  Baseline CPU/GPU %1/%2 °C   Platform %3   Flags %4")
            .arg(pretty(row["baseline_cpu_c"]),pretty(row["baseline_gpu_c"]),
                 row["platform"].toString("?"),limits.isEmpty()?ui::tr("keine erfasst","none observed"):limits.join(", "));
        for (const auto *key:{"verification","degraded","inhibited"})
            if (!row[key].toString().isEmpty()) lines<<"  "+QString(key)+" · "+row[key].toString();
    }
    lines<<""<<ui::tr("Ein Kurzlauf zeigt nur die Funktion. Erst vier gleichgerichtete Paare außerhalb der Streuung erlauben einen Hinweis. CUDA misst keine Spielleistung.",
                      "Short runs check operation only. Four consistent pairs outside the repeat spread are required. CUDA does not measure game performance.");
    return lines.join('\n');
}
QLabel *label(const QString &text) {
    auto *value=new QLabel(text);
    value->setTextFormat(Qt::PlainText);
    value->setWordWrap(true);
    return value;
}
}

void showProfileReport(QWidget *parent,const QJsonObject &report) {
    auto *dialog=new QDialog(parent);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(ui::tr("Profilvergleich · Auswertung","Profile comparison · Results"));
    auto *layout=new QVBoxLayout(dialog);
    auto *body=new QPlainTextEdit;
    body->setReadOnly(true);
    body->setPlainText(reportText(report));
    layout->addWidget(body);
    auto *close=new QDialogButtonBox(QDialogButtonBox::Close);
    QObject::connect(close,&QDialogButtonBox::rejected,dialog,&QDialog::reject);
    layout->addWidget(close);
    dialog->resize(840,590);
    dialog->open();
}

ProfileDialog::ProfileDialog(QWidget *parent):QDialog(parent) {
    setWindowTitle(ui::tr("Profilvergleich","Profile comparison"));
    resize(790,520);
    auto *layout=new QVBoxLayout(this);
    layout->addWidget(question_=new QComboBox);
    question_->setObjectName("profileQuestion");
    question_->addItem(ui::tr("Fedora   ·   Leistung gegen Ausgeglichen","Fedora   ·   Performance vs Balanced"));
    question_->addItem(ui::tr("TuneD   ·   xmg-leistung gegen throughput-performance   ·   Nur Import",
                              "TuneD   ·   xmg-leistung vs throughput-performance   ·   Import only"));
    description_=new QPlainTextEdit;
    description_->setReadOnly(true);
    layout->addWidget(description_,1);
    auto *form=new QFormLayout;
    workload_=new QComboBox;
    workload_->addItem(ui::tr("CPU mit einem Thread","CPU single thread"),"cpu");
    if (GpuWork::built()) {
        workload_->addItem("GPU · CUDA","gpu");
        workload_->addItem(ui::tr("CPU + GPU kombiniert","CPU + GPU combined"),"combined");
    }
    form->addRow(ui::tr("Last","Workload"),workload_);
    setup_=new QLineEdit;
    setup_->setPlaceholderText(ui::tr("Gleiche Aufstellung, Umgebung und Hintergrundlast beschreiben","Describe identical setup, environment and background load"));
    setup_->setMaxLength(comparison::setupChars);
    form->addRow(ui::tr("Aufbau","Setup"),setup_);
    short_=new QCheckBox(ui::tr("Nur Funktionsprüfung mit einem Paar statt vier","Smoke test with one pair instead of four"));
    form->addRow(short_);
    ui::ViewChoice::remember(question_,"comparison-question");
    ui::ViewChoice::remember(workload_,"comparison-workload");
    ui::ViewChoice::remember(short_,"comparison-smoke");
    layout->addLayout(form);
    layout->addWidget(label(ui::tr("AB, BA, AB, BA. Starte mit Ausgeglichen am Netz bei unverändertem Aufbau. Leistung wird nur vorübergehend angefordert. Für das Elternprofil werden ausschließlich eindeutig zugeordnete Aufnahmen importiert.",
        "AB, BA, AB, BA. Start on AC with Balanced under stable conditions. Performance is held temporarily. The parent comparison uses only unambiguous imported captures.")));
    layout->addWidget(notice_=label({}));
    auto *buttons=new QHBoxLayout;
    buttons->addWidget(refresh_=new QPushButton(ui::tr("Neu prüfen","Refresh")));
    buttons->addWidget(import_=new QPushButton(ui::tr("Läufe importieren …","Import runs …")));
    buttons->addStretch();
    buttons->addWidget(start_=new QPushButton(ui::tr("Vergleich vorbereiten …","Prepare comparison …")));
    start_->setObjectName("prepareProfileComparison");
    auto *cancel=new QPushButton(ui::tr("Schließen","Close"));
    buttons->addWidget(cancel);
    layout->addLayout(buttons);
    for (auto *button:findChildren<QPushButton*>()) button->setAutoDefault(false);
    connect(question_,&QComboBox::currentIndexChanged,this,&ProfileDialog::enable);
    connect(setup_,&QLineEdit::textChanged,this,&ProfileDialog::enable);
    connect(cancel,&QPushButton::clicked,this,&QDialog::reject);
    connect(refresh_,&QPushButton::clicked,this,&ProfileDialog::refresh);
    connect(import_,&QPushButton::clicked,this,&ProfileDialog::readFolder);
    connect(start_,&QPushButton::clicked,this,[this] {
        if (start_->isEnabled()) accept();
    });
    refresh();
}

comparison::Plan ProfileDialog::plan() const {
    auto p=preview_.plan;
    p.workload=workload_->currentData().toString();
    p.setup=setup_->text().trimmed();
    p.pairs=short_->isChecked()?comparison::smokePairs:comparison::standardPairs;
    return p;
}

void ProfileDialog::busy(bool reading) {
    reading_=reading;
    refresh_->setEnabled(!reading);
    question_->setEnabled(!reading);
    enable();
}
void ProfileDialog::enable() {
    const bool parentOnly=question_->currentIndex()!=0;
    const auto &p=preview_.plan;
    const bool manual=!reading_ && !parentOnly;
    const auto names=parentOnly?QString("A   xmg-leistung     B   throughput-performance"):
                                "A   "+p.a+"     B   "+p.b;
    const auto description=names+"\n\n"+preview_.description;
    if (description_->toPlainText()!=description) description_->setPlainText(description);
    workload_->setEnabled(manual);
    setup_->setEnabled(manual);
    short_->setEnabled(manual);
    start_->setEnabled(manual && preview_.error.isEmpty() && !p.owner.isEmpty() && !setup_->text().trimmed().isEmpty());
    import_->setEnabled(!reading_ && (parentOnly || (!p.a.isEmpty() && !p.b.isEmpty() && p.a!=p.b)));
    notice_->setText(reading_?ui::tr("Prüfung läuft …","Checking …"):
        parentOnly?ui::tr("Ein direkter, reversibler Elternprofilwechsel ist nicht verfügbar.","A direct reversible switch to the parent profile is unavailable."):
        preview_.error);
}

void ProfileDialog::refresh() {
    if (reading_) return;
    busy(true);
    auto *job=new QFutureWatcher<comparison::Preview>(this);
    connect(job,&QFutureWatcher<comparison::Preview>::finished,this,[this,job]{
        job->deleteLater();
        preview_=job->result();
        busy(false);
    });
    job->setFuture(QtConcurrent::run(comparison::inspect));
}

void ProfileDialog::readFolder() {
    if (reading_ || !import_->isEnabled()) return;
    const bool parentOnly=question_->currentIndex()!=0;
    const QString a=parentOnly?"xmg-leistung":preview_.plan.a;
    const QString b=parentOnly?"throughput-performance":preview_.plan.b;
    busy(true);
    auto *picker=new QFileDialog(this,ui::tr("Ordner mit je einem Unterordner pro Messlauf","Folder containing one subfolder per run"));
    picker->setFileMode(QFileDialog::Directory);
    picker->setAttribute(Qt::WA_DeleteOnClose);
    connect(picker,&QDialog::finished,this,[this,picker,a,b](int code){
        if (code!=QDialog::Accepted) return busy(false);
        const auto path=picker->selectedFiles().value(0);
        auto *job=new QFutureWatcher<QJsonObject>(this);
        connect(job,&QFutureWatcher<QJsonObject>::finished,this,[this,job]{
            job->deleteLater();
            const auto report=job->result();
            busy(false);
            showProfileReport(this,report);
        });
        job->setFuture(QtConcurrent::run([path,a,b]{return comparison::importFolder(path,a,b);}));
    });
    picker->open();
}
}
