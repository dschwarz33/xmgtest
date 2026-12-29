#include "view_choices.hpp"
#include "coolingpage.hpp"
#include "benchmark.hpp"
#include "benchview.hpp"
#include "benchmarklimits.hpp"
#include "capture.hpp"
#include "gpuwork.hpp"
#include "language.hpp"
#include "reference.hpp"
#include "runner.hpp"
#include "runview.hpp"
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFrame>
#include <QGridLayout>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QSet>
#include <QtConcurrentRun>
#include <algorithm>
#include <cmath>
#include <numeric>

namespace ktc {
namespace {
using namespace cooling_page;
using namespace benchmark_limits;

// Line and legend colors, indexed by the same slot as the data.
const std::array<QColor,Count> colors{"#ffb566","#58e0c0","#84bfff"};

QLabel *label(const QString &caption,const QString &style="sub") {
    auto *result=new QLabel;
    result->setObjectName(style);
    result->setTextFormat(Qt::PlainText);
    result->setText(caption);
    result->setWordWrap(true);
    result->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    return result;
}

// This gate is for plotting only. Statistical decisions always go through
// compareRuns, including the cross-checks for provenance, controls and drift.
bool addCurve(Group &group,const QJsonObject &run) {
    const auto protocol=run["protocol"].toObject();
    if (!supportedBenchmarkSchema(run["benchmark_schema"].toInt()) || run["ok"]!=true ||
        run["phase"]!="Complete" || run["simulation"].toBool() || protocol["simulation"].toBool() ||
        protocol["runner_workload"]=="simulate" || protocol["workload"]=="Simulation" ||
        protocol["host"].toObject()["simulation"].toBool()) return false;
    const auto metrics=run["metrics"].toObject(),curve=run["thermal_curve"].toObject();
    const auto valid=[](const QJsonValue &v) {
        return v.isDouble() && v.toDouble()>=minTemperatureC && v.toDouble()<=maxTemperatureC;
    };
    for (size_t i=0;i<channels.size();++i) {
        const auto baseline=metrics[QString("baseline_")+channels[i]];
        const auto values=curve[channels[i]].toArray();
        if (!valid(baseline) || values.size()!=thermal::binCount) return false;
        for (int j=0;j<thermal::binCount;++j) {
            if (!valid(values.at(j))) return false;
            group.changeK[i][j]+=(values.at(j).toDouble()-baseline.toDouble())/group.runs.size();
        }
    }
    return true;
}

// Old system tests may lack intake readings. A visual match must never
// turn a rejected cooling protocol or multiple incompatible runs into a
// maintenance alert. Compare only the same verified combined test recipe.
bool sameExperiment(const QJsonObject &run,const QJsonObject &base) {
    const auto p=run["protocol"].toObject(),original=base["protocol"].toObject();
    const auto curve=run["thermal_curve"].toObject(),other=base["thermal_curve"].toObject();
    const auto sources=run["sources"].toObject(),expected=base["sources"].toObject();
    const auto same=[](const QJsonObject &a,const QJsonObject &b,const char *key) {
        return !a[key].toString().trimmed().isEmpty() && a[key]==b[key];
    };
    if (run["benchmark_schema"]!=benchmarkSchema || run["mode"]!="system" || p["mode"]!="system" ||
        p["runner_workload"]!="combined" || p["power_source"]!="AC0" || p["fan_mode"]!="mainboard" ||
        p["simulation"]!=false || curve["verified"]!=true || !same(run,base,"profile") ||
        !same(curve,other,"cpu_epp") || !curve["cpu_boost"].isBool() || curve["cpu_boost"]!=other["cpu_boost"])
        return false;
    for (const auto *key:{"workload","workload_version","load_point","throughput_unit","cpu_throughput_unit"})
        if (!same(p,original,key)) return false;
    for (const auto *key:{"cpu","gpu","sku","board","bios","ec"})
        if (!same(p["host"].toObject(),original["host"].toObject(),key)) return false;
    for (const auto *key:{"cpu_c","gpu_c","cpu_w","gpu_w","fan1_rpm","fan2_rpm","throughput","cpu_throughput"})
        if (!same(sources,expected,key) || sources[key]=="simulation") return false;
    for (const auto *key:{"cpu_w","gpu_w","fan1_rpm","fan2_rpm"}) {
        const auto values=curve[key].toArray();
        const auto maximum=QString(key).endsWith("_w")?maxPowerW:maxFanRpm;
        if (values.size()!=thermal::binCount) return false;
        for (const auto &v:values)
            if (!v.isDouble() || v.toDouble()<=0 || v.toDouble()>maximum) return false;
    }
    const auto phases=run["phases"].toArray();
    const QStringList order{"Prepare","Baseline","Load","Measure","Cooldown","Complete"};
    if (phases.size()!=order.size()) return false;
    qint64 offset=0;
    for (qsizetype i=0;i<order.size();++i) {
        const auto phase=phases.at(i).toObject();
        if (phase["phase"]!=order[i] || phase["offset_us"].toInteger(-1)!=offset) return false;
        if (i==0 || i+1==order.size()) continue;
        const auto key=order[i].toLower()+"_s";
        const auto seconds=p[key].toInt();
        if (seconds<=0 || seconds>maxSeconds || p[key]!=original[key]) return false;
        offset+=qint64(seconds)*microsecondsPerSecond;
    }
    return offset<=qint64(maxSeconds)*microsecondsPerSecond;
}

std::optional<ShapeMatch> legacyMatch(const std::array<Group,Count> &groups) {
    if (groups[Clean].runs.size()!=1) return {};
    const auto base=groups[Clean].runs.first().toObject();
    QSet<QString> sessions;
    QString setup;
    for (const auto &group:groups) {
        if (group.runs.size()!=1) return {};
        const auto run=group.runs.first().toObject();
        const auto id=run["session_id"].toString().trimmed();
        const auto context=run["protocol"].toObject()["setup"].toString().trimmed();
        if (id.isEmpty() || sessions.contains(id) || !sameExperiment(run,base)) return {};
        if (!context.isEmpty()) {
            if (!setup.isEmpty() && context!=setup) return {};
            setup=context;
        }
        sessions.insert(id);
    }
    const auto distance=[&](Slot slot) {
        double sum=0;
        for (size_t c=0;c<channels.size();++c) {
            for (int i=0;i<thermal::binCount;++i) {
                const auto delta=groups[Current].changeK[c][i]-groups[slot].changeK[c][i];
                sum+=delta*delta;
            }
        }
        return std::sqrt(sum/(channels.size()*thermal::binCount));
    };
    return ShapeMatch{distance(Clean),distance(Degraded)};
}

// One immutable request at a time. No worker holds pointers to widgets.
// readObject limits a file to 4 MiB. Never take reference members from the
// initial format probe. Only readReference's verified snapshot is accepted.
Snapshot evaluate(Snapshot data,Slot slot,const QString &path,QJsonObject measured,bool append) {
    Group replacement;
    if (!path.isEmpty()) {
        replacement.name=QFileInfo(path).fileName();
        if (measured.isEmpty()) measured=readObject(path);
        if (measured.contains("reference_schema") || measured.contains("reference")) {
            measured={};
            const auto checked=readReference(path);
            if (checked["ok"]!=true || checked["paired"]!=false) {
                data.error=checked["ok"]!=true?checked["message"].toString():
                    ui::tr("Für die Kühlprüfung unabhängige Messblöcke auswählen.","Choose independent blocks for the cooling check.");
                return data;
            }
            replacement.runs=checked["reference"].toArray();
        } else {
            replacement.runs=QJsonArray{measured};
        }
        const auto &prior=data.groups[slot];
        if (append && slot==Current && !prior.runs.isEmpty()) {
            if (prior.runs.size()>=maxGroupSize || replacement.runs.size()!=1) {
                data.error=ui::tr("Nur einzelne Läufe bis zur Gruppengrenze ergänzen.","Add individual runs up to the group limit.");
                return data;
            }
            replacement.runs=prior.runs;
            replacement.runs.append(measured);
        }
        for (const auto &item:replacement.runs) {
            if (!addCurve(replacement,item.toObject())) {
                data.error=ui::tr("Vollständige CPU- und GPU-Kurven mit Ruhewerten aus echten Messungen erforderlich.",
                                  "Requires complete CPU and GPU curves with idle readings from real measurements.");
                return data;
            }
        }
    }
    data.groups[slot]=std::move(replacement);
    data.comparison={};
    data.shape=legacyMatch(data.groups);
    const auto &clean=data.groups[Clean].runs,&now=data.groups[Current].runs,&old=data.groups[Degraded].runs;
    if (!now.isEmpty() && !clean.isEmpty()) {
        QJsonObject groups{{"reference",clean},{"current",now}};
        if (!old.isEmpty()) groups["degraded"]=old;
        data.comparison=compareRuns(groups);
    }
    return data;
}
} // namespace

class CoolingPage::Plot final : public QWidget {
public:
    explicit Plot(CoolingPage *page):QWidget(page),page_(page) {
        setMinimumHeight(142);
        setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);
    }
private:
    CoolingPage *page_;
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.fillRect(rect(),QColor("#101d27"));
        const auto &groups=page_->snapshot_.groups;
        const auto channel=size_t(page_->signal_->currentIndex());
        if (channel>=channels.size()) return;
        double low=0,high=0;
        bool available=false;
        for (const auto &group:groups) {
            if (group.runs.isEmpty()) continue;
            available=true;
            auto [bottom,top]=std::minmax_element(group.changeK[channel].begin(),group.changeK[channel].end());
            low=std::min(low,*bottom);
            high=std::max(high,*top);
        }
        if (!available) {
            p.setPen(QColor("#aac2cf"));
            p.drawText(rect(),Qt::AlignCenter|Qt::TextWordWrap,
                ui::tr("Referenz laden oder Kühlleistung aufnehmen","Load a reference or record cooling performance"));
            return;
        }
        low=std::floor(low/gridStepK)*gridStepK;
        high=std::max(low+gridStepK,std::ceil(high/gridStepK)*gridStepK);
        const auto margin=fontMetrics().height();
        const auto left=fontMetrics().horizontalAdvance("−190 K  ");
        const QRectF area=rect().adjusted(left,margin/2,-margin/2,-2*margin);
        if (!area.isValid()) return;
        const auto x=[&](double bin) {return area.left()+area.width()*bin/thermal::binCount;};
        const auto y=[&](double k) {return area.bottom()-area.height()*(k-low)/(high-low);};
        const std::array phases{ui::tr("Lastanlauf","Warm-up"),ui::tr("Messung","Measurement"),
                                ui::tr("Abkühlung","Cooldown")};
        for (size_t i=0;i<phases.size();++i) {
            const QRectF part(x(i*thermal::binsPerPhase),area.top(),area.width()/phases.size(),area.height());
            p.fillRect(part,i%2?QColor("#1c3442"):QColor("#142733"));
            p.setPen(QColor("#aac2cf"));
            p.drawText(QRectF(part.left(),part.bottom(),part.width(),2*margin),Qt::AlignCenter,phases[i]);
        }
        for (double k:{low,(high+low)/2,high}) {
            p.setPen(QColor("#355260"));
            p.drawLine(QPointF(area.left(),y(k)),QPointF(area.right(),y(k)));
            p.setPen(QColor("#aac2cf"));
            p.drawText(QRectF(0,y(k)-margin/2,left,margin),Qt::AlignVCenter|Qt::AlignLeft,
                       QLocale().toString(k)+" K");
        }
        p.setRenderHint(QPainter::Antialiasing);
        for (size_t i=0;i<groups.size();++i) {
            if (groups[i].runs.isEmpty()) continue;
            const auto &curve=groups[i].changeK[channel];
            QPolygonF points;
            points.reserve(thermal::binCount);
            for (size_t j=0;j<curve.size();++j) points<<QPointF(x(j+0.5),y(curve[j]));
            p.setPen(QPen(colors[i],2,i==Current?Qt::SolidLine:Qt::DashLine));
            p.drawPolyline(points);
            p.setBrush(colors[i]);
            for (const auto &pt:points) p.drawEllipse(pt,2,2);
        }
    }
};

CoolingPage::CoolingPage(RunView *benchmark,QWidget *parent):QWidget(parent),benchmark_(benchmark) {
    auto *layout=new QVBoxLayout(this);
    layout->setContentsMargins(0,10,0,0);
    layout->setSpacing(9);
    auto *row=new QHBoxLayout;
    row->addWidget(label(ui::tr("Temperaturänderung gegenüber der Ruhephase","Temperature change from idle"),"heading"),1);
    signal_=new QComboBox;
    signal_->addItems({"CPU","GPU"});
    ui::ViewChoice::remember(signal_,"cooling-display");
    row->addWidget(signal_);
    layout->addLayout(row);
    auto *cards=new QHBoxLayout;
    const std::array names{ui::tr("Schlechte Kühlleistung","Poor cooling"),ui::tr("Saubere Referenz","Clean reference"),
                           ui::tr("Aktuelle Messung","Current measurement")};
    for (size_t i=0;i<cards_.size();++i) {
        auto &card=cards_[i];
        auto *panel=new QFrame;
        panel->setObjectName("box");
        auto *grid=new QGridLayout(panel);
        auto *title=label(names[i],"heading");
        title->setStyleSheet("color:"+colors[i].name());
        grid->addWidget(title,0,0,1,2);
        grid->addWidget(card.name=label({}),1,0,1,2);
        grid->addWidget(card.choose=new QPushButton(ui::tr("Laden …","Load …")),2,0);
        grid->addWidget(card.clear=new QPushButton(ui::tr("Entfernen","Remove")),2,1);
        card.choose->setObjectName(QString("loadCooling%1").arg(i));
        card.clear->setObjectName(QString("clearCooling%1").arg(i));
        card.choose->setAccessibleName(names[i]+" "+card.choose->text());
        card.clear->setAccessibleName(names[i]+" "+card.clear->text());
        cards->addWidget(panel,1);
        connect(card.choose,&QPushButton::clicked,this,[this,i]{choose(Slot(i));});
        connect(card.clear,&QPushButton::clicked,this,[this,i]{
            if (phase_==Phase::Idle && benchmark_ && !benchmark_->running()) updateGroup(Slot(i));
        });
    }
    layout->addLayout(cards);
    layout->addWidget(plot_=new Plot(this),1);
    connect(signal_,&QComboBox::currentIndexChanged,plot_,[this]{plot_->update();});
    layout->addWidget(label(ui::tr("Je Phase vier Mittelwerte. Die Phasen sind gleich breit, auch bei unterschiedlicher Dauer.",
                                    "Four means per phase. Phases have equal width even when durations differ.")));
    layout->addWidget(outcome_=label({},"heading"));
    layout->addWidget(details_=label({}));
    options_=new QFrame;
    options_->setObjectName("box");
    auto *controls=new QGridLayout(options_);
    auto *protocol=new QPushButton(ui::tr("Protokoll …","Protocol …"));
    auto *reset=new QPushButton(ui::tr("Standard","Default"));
    controls->addWidget(protocol,0,0);
    controls->addWidget(reset,0,1);
    controls->addWidget(protocolName_=label({}),0,2);
    intakeKnown_=new QCheckBox(ui::tr("Ansaugluft gemessen","Intake measured"));
    intake_=new QDoubleSpinBox;
    intake_->setSuffix(" °C");
    intake_->setDecimals(1);
    intake_->setRange(0,runner::maxIntakeC);
    intake_->setEnabled(false);
    connect(intakeKnown_,&QCheckBox::toggled,intake_,&QWidget::setEnabled);
    controls->addWidget(intakeKnown_,1,0);
    controls->addWidget(intake_,1,1);
    controls->addWidget(append_=new QCheckBox(ui::tr("Neue Aufnahme zur aktuellen Gruppe hinzufügen",
                                                     "Add new recording to the current group")),1,2);
    controls->setColumnStretch(2,1);
    layout->addWidget(options_);
    connect(protocol,&QPushButton::clicked,this,[this]{choose();});
    connect(reset,&QPushButton::clicked,this,[this]{protocol_.clear();refresh();});
    auto *actions=new QHBoxLayout;
    actions->addWidget(start_=new QPushButton(ui::tr("Kühlleistung aufnehmen …","Record cooling performance …")));
    start_->setObjectName("record");
    actions->addWidget(stop_=new QPushButton(ui::tr("Abbrechen","Cancel")));
    stop_->setEnabled(false);
    actions->addWidget(status_=label({}),1);
    layout->addLayout(actions);
    connect(start_,&QPushButton::clicked,this,[this]{
        if (phase_!=Phase::Idle || !benchmark_ || benchmark_->running() || !start_->isEnabled()) return;
        appendToRun_=append_->isChecked();
        benchmark_->reserve({},true,RunView::CoolingRun{protocol_,
            intakeKnown_->isChecked()?std::optional{intake_->value()}:std::nullopt});
    });
    connect(stop_,&QPushButton::clicked,benchmark,&RunView::cancel);
    connect(benchmark,&RunView::cancellableChanged,stop_,&QWidget::setEnabled);
    connect(benchmark,&RunView::activityChanged,this,[this]{refresh();});
    connect(benchmark,&QObject::destroyed,this,[this]{benchmark_.clear();stop_->setEnabled(false);refresh();});
    connect(benchmark,&RunView::coolingFinished,this,[this](const QJsonObject &report){
        const auto result=report["assessment"].toObject();
        if (report["phase"]!="Complete" || report["ok"]!=true || result.isEmpty() ||
            report["bundle"].toString().isEmpty()) {
            outcome_->setStyleSheet({});
            outcome_->setText(ui::tr("Aufnahme abgebrochen. Auswahl unverändert.","Recording aborted. Selection unchanged."));
            details_->setText(benchmarkMessage(report["message"].toString()));
            return;
        }
        updateGroup(Current,report["bundle"].toString(),result);
    });
    connect(&worker_,&QFutureWatcher<Snapshot>::finished,this,[this]{
        const auto &result=worker_.result();
        if (result.error.isEmpty()) {
            snapshot_=result;
            present();
        } else {
            outcome_->setStyleSheet({});
            outcome_->setText(ui::tr("Auswahl unverändert","Selection unchanged"));
            details_->setText(benchmarkMessage(result.error));
        }
        phase_=Phase::Idle;
        refresh();
    });
    present();
    refresh();
}

void CoolingPage::loadHistory(const QString &degradedPath,const QString &cleanPath) {
    if (phase_!=Phase::Idle || !benchmark_ || benchmark_->running() || degradedPath.isEmpty() ||
        cleanPath.isEmpty() || !snapshot_.groups[Degraded].runs.isEmpty() || !snapshot_.groups[Clean].runs.isEmpty())
        return;
    phase_=Phase::Reading;
    refresh();
    worker_.setFuture(QtConcurrent::run([data=snapshot_,degradedPath,cleanPath] {
        auto first=evaluate(data,Degraded,degradedPath,{},false);
        if (!first.error.isEmpty()) return first;
        return evaluate(std::move(first),Clean,cleanPath,{},false);
    }));
}

void CoolingPage::choose(std::optional<Slot> slot) {
    if (phase_!=Phase::Idle || !benchmark_ || benchmark_->running()) return;
    phase_=Phase::Choosing;
    refresh();
    const auto title=!slot?ui::tr("Kühlprotokoll auswählen","Select cooling protocol"):
        ui::tr("Gesicherte Referenz oder ausgewerteten Lauf laden","Load a stored reference or run result");
    auto *picker=new QFileDialog(this,title,{},"JSON (*.json)");
    picker->setFileMode(QFileDialog::ExistingFile);
    picker->setAttribute(Qt::WA_DeleteOnClose);
    connect(picker,&QDialog::finished,this,[this,picker,slot](int code) {
        const auto path=picker->selectedFiles().value(0);
        if (code==QDialog::Accepted && !path.isEmpty()) {
            if (slot) return updateGroup(*slot,path);
            protocol_=path;
        }
        phase_=Phase::Idle;
        refresh();
    },Qt::SingleShotConnection);
    picker->open();
}

void CoolingPage::updateGroup(Slot slot,QString path,QJsonObject run) {
    phase_=Phase::Reading;
    refresh();
    const bool append=!run.isEmpty() && appendToRun_;
    worker_.setFuture(QtConcurrent::run(evaluate,snapshot_,slot,std::move(path),std::move(run),append));
}

void CoolingPage::refresh() {
    const bool idle=phase_==Phase::Idle && benchmark_ && !benchmark_->running();
    for (size_t i=0;i<cards_.size();++i) {
        cards_[i].choose->setEnabled(idle);
        cards_[i].clear->setEnabled(idle && !snapshot_.groups[i].runs.isEmpty());
    }
    options_->setEnabled(idle);
    if (snapshot_.groups[Current].runs.isEmpty()) append_->setChecked(false);
    append_->setEnabled(!snapshot_.groups[Current].runs.isEmpty());
    start_->setEnabled(idle && GpuWork::built());
    protocolName_->setText(protocol_.isEmpty()
        ?ui::tr("CPU + GPU im Standardtest. Einzelläufe erlauben nur einen visuellen Vergleich.",
                "Default CPU and GPU system test. Single runs allow only a visual comparison.")
        :QFileInfo(protocol_).fileName());
    protocolName_->setToolTip(Qt::convertFromPlainText(protocol_));
    status_->setText(phase_==Phase::Reading ? ui::tr("Auswertung läuft …","Evaluating …"):
        benchmark_ && benchmark_->running()?ui::tr("Benchmark aktiv. Fortschritt oben im Fenster.","Benchmark active. See progress above."):
        GpuWork::built()?ui::tr("CPU + GPU mit CUDA. Netzbetrieb und Mainboardautomatik erforderlich.",
                                "CPU + GPU with CUDA. Requires AC power and mainboard fan control."):
                         ui::tr("Für die Aufnahme fehlt CUDA.","Recording requires CUDA support."));
}

void CoolingPage::present() {
    for (size_t i=0;i<cards_.size();++i) {
        const auto &group=snapshot_.groups[i];
        const auto n=group.runs.size();
        if (!n) {
            cards_[i].name->setText(ui::tr("Keine Auswahl","No selection"));
            cards_[i].name->setToolTip({});
            continue;
        }
        const auto mean=[](const Series &curve) {
            const auto start=curve.cbegin()+thermal::measureBegin;
            const auto end=curve.cbegin()+thermal::measureEnd;
            const auto delta=std::accumulate(start,end,0.)/(end-start);
            return QLocale().toString(delta,'f',1)+" K";
        };
        const auto title=n==1?ui::tr("Einzellauf","Single run"):ui::tr("%1 Läufe","%1 runs").arg(n);
        cards_[i].name->setText(title+"   ·   "+group.name+"\nΔ CPU "+mean(group.changeK.front())+
                               "   ·   Δ GPU "+mean(group.changeK.back()));
        const auto first=group.runs.first().toObject();
        cards_[i].name->setToolTip(Qt::convertFromPlainText(
            ui::tr("Mittlere Änderung in der Messphase gegenüber der Ruhephase.",
                   "Mean change during measurement relative to idle.")+"\n"+
            first["profile"].toString()+"   ·   "+first["thermal_curve"].toObject()["cpu_epp"].toString()));
    }
    plot_->update();
    if (snapshot_.shape) {
        const auto [clean,old]=*snapshot_.shape;
        const bool closer=old+thermal::roundoff<clean;
        outcome_->setStyleSheet(closer?"color:#ffb566":"");
        outcome_->setText(closer
            ?ui::tr("Kühlleistung prüfen · unverbindlicher Hinweis","Check cooling performance · preliminary indication")
            :ui::tr("Einzelläufe · rein visueller Vergleich","Single runs · visual comparison only"));
        details_->setText(ui::tr(
            "Kurvenabstand von CPU und GPU zur sauberen Referenz %1 K, vor Reinigung %2 K. "
            "Ein kleinerer Abstand bedeutet einen ähnlicheren Verlauf. Keine statistische Aussage. "
            "Aufstellung, Ansaugluft, Leistung und Drehzahlen prüfen und unabhängig wiederholen.",
            "CPU and GPU curve distance to clean reference %1 K, before cleaning %2 K. "
            "Smaller distances indicate closer curves. No statistical conclusion. "
            "Check setup, intake, power and fan speeds and repeat independently.")
            .arg(QLocale().toString(clean,'f',2),QLocale().toString(old,'f',2)));
        return;
    }
    const auto &comparison=snapshot_.comparison;
    const auto check=comparison["cooling_check"].toObject();
    const auto state=check["state"].toString();
    const bool warning=state=="warning";
    outcome_->setStyleSheet(warning?"color:#ffb566":"");
    if (comparison.isEmpty() && snapshot_.groups[Clean].runs.size()==1 &&
        snapshot_.groups[Degraded].runs.size()==1 && snapshot_.groups[Current].runs.isEmpty()) {
        const auto base=snapshot_.groups[Clean].runs.first().toObject();
        const auto old=snapshot_.groups[Degraded].runs.first().toObject();
        if (sameExperiment(base,base) && sameExperiment(old,base)) {
            outcome_->setText(ui::tr("Historische Einzelläufe · nur Kurvenvergleich",
                                     "Historical single runs · visual comparison only"));
            details_->setText(ui::tr(
                "Für eine neue Aufnahme Aufbau, Profil und Last beibehalten. Referenzprofil %1, EPP %2. "
                "Eine ähnliche Kurvenform ist nur ein Anlass zur Wiederholung.",
                "Repeat with the same setup, profile and workload. Reference profile %1, EPP %2. "
                "A similar curve only suggests repeating the test.")
                .arg(base["profile"].toString(),base["thermal_curve"].toObject()["cpu_epp"].toString()));
            return;
        }
    }
    if (comparison.isEmpty()) {
        outcome_->setText(ui::tr("So wird die Kühlleistung geprüft","How cooling is evaluated"));
        details_->setText(ui::tr(
            "Saubere Referenz und aktuelle Messung laden. Optional den Verlauf vor der Reinigung ergänzen. "
            "Eine Warnung erfordert je Gruppe mindestens zwei unabhängige Läufe mit Kühlprotokoll, gemessener Ansaugluft und gleicher Last.",
            "Load a clean reference and current measurement. Optionally add the pre-cleaning curve. "
            "An alert requires at least two independent runs per group with a cooling protocol, measured intake and matching load."));
        return;
    }
    if (comparison["ok"]!=true || state.isEmpty() || state=="unavailable") {
        outcome_->setText(ui::tr("Nur zur Ansicht. Kein belastbarer Vergleich.","Plot only. No reliable comparison."));
        if (snapshot_.groups[Clean].runs.size()==1 && snapshot_.groups[Degraded].runs.size()==1 &&
            snapshot_.groups[Current].runs.size()==1) {
            details_->setText(ui::tr("Für den visuellen Vergleich sind drei getrennte Kombitests mit gleichen Phasen, gleichem Gerät, Profil, EPP und geprüften Kurven erforderlich.",
                                     "The visual comparison requires three separate combined tests with matching phases, device, profile, EPP and verified curves."));
        } else details_->setText(benchmarkMessage(comparison["ok"]!=true?comparison["message"].toString():check["message"].toString()));
        return;
    }
    outcome_->setText(warning?ui::tr("Kühlleistung prüfen","Check cooling performance"):
                      state=="repeat"?ui::tr("Messung wiederholen","Repeat the measurement"):
                      state=="clear"?ui::tr("Im Toleranzbereich oder kühler","Within tolerance or cooler"):
                      ui::tr("Ergebnis nicht eindeutig","Inconclusive"));
    auto message=benchmarkMessage(check["message"].toString());
    const auto distance=[](const QJsonValue &v){return QLocale().toString(v.toDouble(),'f',2)+" K";};
    if (check["distance_clean_k"].isDouble()) {
        message+=ui::tr("\nAbstand zur sauberen Referenz   %1","\nDistance to clean reference   %1")
            .arg(distance(check["distance_clean_k"]));
        if (check["distance_degraded_k"].isDouble())
            message+=ui::tr("   ·   Vor Reinigung   %1","   ·   Before cleaning   %1")
                .arg(distance(check["distance_degraded_k"]));
    }
    details_->setText(message);
}
} // namespace ktc
