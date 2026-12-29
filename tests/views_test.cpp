#include "benchview.hpp"
#include "benchmark.hpp"
#include "thermalcurve.hpp"
#include "compareview.hpp"
#include "diagnosis.hpp"
#include "stutter.hpp"
#include "healthview.hpp"
#include "runview.hpp"
#include "runview_limits.h"
#include "runner.hpp"
#include "steps.hpp"
#include "gpuwork.hpp"
#include <QPushButton>
#include "capture.hpp"
#include <QApplication>
#include <QComboBox>
#include <QCheckBox>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QLabel>
#include <QFileDialog>
#include <QFile>
#include <QPlainTextEdit>
#include <QTableWidget>
#include <QTabWidget>
#include <QTextBrowser>
#include <QTemporaryDir>
#include <QThreadPool>
#include <QTimer>
#include <array>
#include <cassert>

namespace {
void process(int ms) {
    QEventLoop loop;
    QTimer::singleShot(ms,&loop,&QEventLoop::quit);
    loop.exec();
}
bool hasText(QWidget &widget,const QString &search) {
    for (const auto label:widget.findChildren<QLabel*>())
        if (label->text().contains(search)) return true;
    return false;
}
// Run this test executable as the detached player. Reusing the live
// process would keep its window and D-Bus services alive on close.
constexpr auto replayMarker="KTC_TEST_REPLAY_MARKER";
int player(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    if (app.arguments().size()!=3 || app.arguments().at(1)!="--replay") return 2;
    QFile marker(qEnvironmentVariable(replayMarker));
    const auto path=app.arguments().at(2).toUtf8();
    if (!marker.open(QIODevice::WriteOnly|QIODevice::NewOnly)) return 3;
    return marker.write(path)==path.size() && marker.flush() ? 0 : 4;
}
void separatePlayback(const ktc::Capture &capture,const QTemporaryDir &dir) {
    const auto source=dir.filePath("Meine Wiedergabe.jsonl");
    const auto marker=dir.filePath("replay.marker");
    QString error;
    assert(ktc::saveSamples(capture.rows,source,error));
    ktc::Diagnosis live;
    auto row=capture.rows.front();
    // Replay timestamps are historical. The live page requires a current row.
    row["mono_us"]=ktc::monotonicUs();
    row["diagnoses"]=QJsonArray{QJsonObject{{"message","Verborgene Probe"}}};
    live.push(row);
    assert(!hasText(live,"Verborgene Probe"));
    live.show();
    assert(hasText(live,"Verborgene Probe"));
    QPushButton *open=nullptr;
    for (auto *button:live.findChildren<QPushButton*>())
        if (button->text().startsWith("Wiedergabe")) open=button;
    assert(open);
    qputenv(replayMarker,marker.toLocal8Bit());
    QTimer::singleShot(0,[&] {
        auto *picker=qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
        assert(picker);
        picker->setDirectory(dir.path());
        picker->selectFile(source);
        static_cast<QDialog*>(picker)->accept();
    });
    open->click();
    qunsetenv(replayMarker);
    live.close();
    QFile signal(marker);
    QElapsedTimer wait;
    wait.start();
    while (signal.size()<source.toUtf8().size() && wait.elapsed()<5000) process(20);
    assert(signal.open(QIODevice::ReadOnly) && signal.readAll()==source.toUtf8());
    for (const auto *window:QApplication::topLevelWidgets())
        assert(!window->isVisible() || !window->windowTitle().contains("Wiedergabe"));
}
void saveBenchmark(ktc::BenchmarkDialog &view,const QTemporaryDir &dir) {
    auto *run=view.findChild<QPushButton*>("record");
    QPushButton *open=nullptr,*save=nullptr;
    for (auto *button:view.findChildren<QPushButton*>()) {
        if (button->text().startsWith("Aufnahme ")) open=button;
        if (button->text().startsWith("Ergebnis speichern")) save=button;
    }
    assert(run && open && save);
    QTimer::singleShot(0,[&]{
        auto *picker=qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
        assert(picker);
        picker->setDirectory(dir.filePath("simulated"));
        picker->selectFile("samples.jsonl");
        static_cast<QDialog*>(picker)->accept();
    });
    open->click();
    assert(run->isEnabled());
    run->click();
    const auto wait=[&] {
        QElapsedTimer timer;
        timer.start();
        while (!run->isEnabled() && timer.elapsed()<ktc::runview_test::timeout.count())
            process(int(ktc::runview_test::poll.count()));
        assert(run->isEnabled() && save->isEnabled());
    };
    wait();
    for (const bool accept:{false,true}) {
        save->click();
        auto *picker=qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
        assert(picker && !run->isEnabled() && !save->isEnabled());
        run->click();
        save->click();
        assert(QApplication::activeModalWidget()==picker);
        if (accept) {
            picker->setDirectory(dir.path());
            picker->selectFile("result.json");
            static_cast<QDialog*>(picker)->accept();
        } else static_cast<QDialog*>(picker)->reject();
        wait();
        assert(QFile::exists(dir.filePath("result.json"))==accept);
    }
}
void coolingReport() {
    const QJsonObject check{{"state","warning"},{"message","<b>Hinweis</b> & Prüfung"},
        {"distance_clean_k",4.25},{"distance_degraded_k",0.5},{"separation_k",4.75}};
    const QJsonObject comparison{{"ok",true},{"mode","cooling"},{"cooling_check",check},
        {"degraded_id","abc"},{"degraded_note","<img src='file:///test'>"}};
    QTextBrowser report;
    report.setHtml(ktc::benchmarkReport(comparison));
    const auto text=report.toPlainText();
    assert(text.startsWith("Kühlung prüfen") && text.contains("<b>Hinweis</b> & Prüfung"));
    assert(text.contains("4,25 K") && text.contains("0,50 K") && text.contains("4,75 K"));
    assert(text.contains("<img src='file:///test'>"));
    QJsonArray cpu;
    for (int i=0;i<ktc::thermal::binCount;++i) cpu.append(50+i);
    const QJsonObject run{{"benchmark_schema",ktc::benchmarkSchema},{"phase","Complete"},
                          {"metrics",QJsonObject{{"cpu_c",60}}},{"thermal_curve",QJsonObject{{"cpu_c",cpu}}}};
    report.setHtml(ktc::benchmarkReport(run));
    const auto trace=report.toPlainText();
    assert(trace.contains("Temperaturverlauf") && trace.contains("Abkühlung"));
    assert(trace.contains("50,0 · 51,0 · 52,0 · 53,0") && trace.contains("58,0 · 59,0 · 60,0 · 61,0"));
}
void coolingReference(ktc::BenchmarkDialog &view,const QTemporaryDir &dir) {
    auto *tabs=view.findChild<QTabWidget*>();
    auto *paired=view.findChild<QCheckBox*>();
    auto *run=view.findChild<QPushButton*>("record");
    auto *report=view.findChild<QTextBrowser*>();
    const auto button=[&](const QString &caption) -> QPushButton * {
        for (auto *b:view.findChildren<QPushButton*>())
            if (b->text().startsWith(caption)) return b;
        return nullptr;
    };
    auto *degraded=button("Vor Reinigung"),*clear=button("Entfernen"),*save=button("Ergebnis speichern");
    assert(tabs && paired && run && report && degraded && clear && save);
    assert(save->isEnabled() && run->isEnabled());
    // Delay the finished notification until after the user switches views.
    run->click();
    assert(!run->isEnabled() && !save->isEnabled());
    tabs->setCurrentIndex(1);
    const auto wait=[&] {
        QElapsedTimer timer;
        timer.start();
        while (!tabs->isEnabled() && timer.elapsed()<ktc::runview_test::timeout.count())
            process(int(ktc::runview_test::poll.count()));
        assert(tabs->isEnabled());
    };
    wait();
    assert(!save->isEnabled() && report->toPlainText().contains("Messblöcken"));
    assert(degraded->isEnabled() && !clear->isEnabled() && paired->isEnabled());
    paired->click();
    assert(paired->isChecked() && !degraded->isEnabled());
    paired->click();
    const auto choose=[&](QPushButton *open,bool accept) {
        assert(open && open->isEnabled());
        open->click();
        auto *picker=qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
        assert(picker && !open->isEnabled() && !run->isEnabled());
        open->click();
        assert(QApplication::activeModalWidget()==picker);
        if (accept) {
            picker->setDirectory(dir.path());
            picker->selectFile("result.json");
            static_cast<QDialog*>(picker)->accept();
        } else picker->reject();
        assert(tabs->isEnabled());
    };
    choose(degraded,false);
    assert(!clear->isEnabled() && paired->isEnabled());
    choose(degraded,true);
    assert(clear->isEnabled() && !paired->isEnabled());
    choose(degraded,false);
    assert(clear->isEnabled() && !paired->isEnabled());
    choose(button("Referenz …"),true);
    choose(button("Aktuell …"),true);
    // A benchmark result must never be treated as a stored, verified reference.
    assert(run->isEnabled());
    run->click();
    assert(!clear->isEnabled());
    wait();
    assert(hasText(view,"Vor Reinigung · ") && !save->isEnabled());
    clear->click();
    assert(!clear->isEnabled() && paired->isEnabled() && run->isEnabled());
    assert(!hasText(view,"Vor Reinigung · ") && QFile::exists(dir.filePath("result.json")));
}
void compareReplacement(ktc::CompareView &view,const ktc::Capture &capture,const QTemporaryDir &dir) {
    QPushButton *first=nullptr;
    for (auto *button:view.findChildren<QPushButton*>())
        if (button->text().startsWith("A öffnen")) first=button;
    assert(first && first->isEnabled());
    const auto open=[&](const QString &path) {
        bool selected=false;
        QTimer::singleShot(0,[&]{
            auto *picker=qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
            assert(picker);
            picker->setDirectory(dir.path());
            picker->selectFile(path);
            selected=true;
            static_cast<QDialog*>(picker)->accept();
        });
        first->click();
        assert(selected);
        QElapsedTimer timer;
        timer.start();
        while (!first->isEnabled() && timer.elapsed()<10000) process(20);
        assert(first->isEnabled());
    };
    const auto invalid=dir.filePath("truncated.jsonl");
    const auto valid=dir.filePath("shorter.jsonl");
    const ktc::Samples shorter(capture.rows.begin(),capture.rows.begin()+3);
    QString error;
    assert(ktc::saveSamples(shorter,valid,error));
    assert(QFile::copy(valid,invalid));
    QFile file(invalid);
    assert(file.open(QIODevice::Append));
    assert(file.write("{")>0);
    file.close();
    open(invalid);
    assert(hasText(view,"Ungültige Aufnahme") && hasText(view,"81 Punkte"));
    open(valid);
    assert(hasText(view,"3 Punkte") && !hasText(view,"81 Punkte"));
    assert(!view.grab().isNull());
}

void gameIncidents(const ktc::Capture &capture,const QString &path) {
    ktc::Diagnosis live;
    auto *clock=live.findChild<QCheckBox*>("autoClock");
    assert(clock && !clock->isChecked() && !live.findChild<QCheckBox*>("autoStutter"));
    assert(!clock->isEnabled());

    // Live tracing is application independent. Retain old replay metadata.
    constexpr size_t intervals=8;
    ktc::Samples game(capture.rows.begin(),capture.rows.begin()+intervals);
    const auto shift=ktc::monotonicUs()-game.back().value("mono_us").toInteger();
    for (size_t i=0;i<intervals;++i) {
        const bool drop=i+1==intervals;
        auto &row=game[i];
        const auto now=row.value("mono_us").toInteger()+shift;
        row["mono_us"]=now;
        row["begin_us"]=now;
        row["present"]="measured";
        row["fps"]=drop?46:100;
        row["worst_ms"]=drop?28:12;
        if (i+2>=intervals) row["cpu_mhz"]=603;
        auto quality=row.value("quality").toObject();
        for (const auto &key:quality.keys()) {
            auto field=quality.value(key).toObject();
            field["mono_us"]=now;
            quality[key]=field;
        }
        for (const auto *key:{"present","fps","worst_ms"})
            quality[key]=QJsonObject{{"source","XPresent"},{"unit",ktc::expectedUnit(key)},
                                     {"state","valid"},{"age_ms",0},{"mono_us",now}};
        row["quality"]=quality;
        live.push(row);
        if (!i) {
            clock->click();
            assert(clock->isChecked());
        }
        assert(live.unsaved()==drop);
    }
    const auto summary=ktc::gameplaySummary(game);
    assert(summary["incidents"]==1 && summary["with_low_clock"]==1);
    const auto message=summary["examples"].toArray().first().toObject()["message"].toString();
    assert(!message.isEmpty() && !live.findChild<QPushButton*>("record")->isEnabled());
    assert(live.unsaved());
    assert(ktc::saveBundle(game,capture.host,path).isEmpty());

    // A custom trace limit belongs to its incident, not to global 1 GHz statistics.
    ktc::IncidentRing trace;
    for (const auto &row:game) trace.push(row);
    const int thresholdMHz=700;
    assert(trace.mark(ktc::defaultBeforeS,0,game.back().value("mono_us").toInteger(),
                      ktc::MarkSource::LowClock,thresholdMHz));
    const auto tracePath=path+"-clock";
    assert(ktc::saveBundle(trace.rows(),capture.host,tracePath).isEmpty());
    const auto saved=ktc::replay(tracePath);
    assert(saved.error.isEmpty() && saved.rows.size()==game.size());
    const auto trigger=saved.rows.back().value("events").toArray().last().toObject();
    assert(trigger["threshold_mhz"]==thresholdMHz && trigger["kind"]=="marker");

    ktc::Diagnosis replay(true);
    assert(!replay.findChild<QCheckBox*>("autoStutter"));
    replay.load(path);
    QElapsedTimer timer;
    timer.start();
    const auto text=summary["message"].toString();
    while (!hasText(replay,text) && timer.elapsed()<10000) process(20);
    assert(!text.isEmpty() && hasText(replay,text));
    assert(replay.findChild<QPlainTextEdit*>()->toPlainText().count(message)==1);
}
}
int main(int argc,char **argv) {
    if (argc>1) return player(argc,argv);
    QTemporaryDir dir;
    assert(dir.isValid());
    qputenv("HOME",dir.path().toLocal8Bit());
    qputenv("XDG_CONFIG_HOME",dir.path().toLocal8Bit());
    qputenv("XDG_CACHE_HOME",dir.path().toLocal8Bit());
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc,argv);
    const auto name=dir.filePath("simulated");
    ktc::RunView runner;
    runner.show();
    auto *progressTimer=runner.findChild<QTimer*>("benchmarkProgressTimer");
    assert(progressTimer && !progressTimer->isActive());
    assert(runner.findChild<QComboBox*>()->currentData()=="simulate");
    auto *workload=runner.findChild<QComboBox*>();
    workload->setCurrentIndex(workload->findData("gpu"));
    assert(hasText(runner,"CUDA") || hasText(runner,"RTX 5090"));
    assert(hasText(runner,"6 s Messung"));
    const int combined=workload->findData("combined");
    assert(combined>=0);
    workload->setCurrentIndex(combined);
    assert(workload->currentText()=="CPU + GPU kombiniert");
    const auto timing=QString("10 s Ruhe, %1 s Last, %2 s Messung, 10 s Abkühlung")
        .arg(ktc::runner::combinedLoadSeconds).arg(ktc::runner::combinedMeasureSeconds);
    assert(hasText(runner,timing));
    auto *start=runner.findChild<QPushButton*>("record");
    assert(start && start->text().contains("Kombitest"));
    assert(start->isEnabled()==ktc::GpuWork::built());
    assert(hasText(runner,"CUDA"));
    if (ktc::GpuWork::built()) assert(hasText(runner,"SHA-256"));
    assert(!runner.running());
    auto *choose=runner.findChild<QPushButton*>("chooseProtocol");
    auto *restore=runner.findChild<QPushButton*>("restoreProtocol");
    assert(choose && restore && choose->isEnabled() && restore->isEnabled());
    const auto steps=workload->findData("steps");
    assert(steps>=0);
    workload->setCurrentIndex(steps);
    assert(!choose->isEnabled() && !restore->isEnabled());
    assert(hasText(runner,QString("%1 Stufen zu je %2 s").arg(ktc::steps::count).arg(ktc::steps::seconds)));
    assert(start->text().contains("Stufentest") && start->isEnabled()==ktc::GpuWork::built());
    if (ktc::GpuWork::built()) assert(hasText(runner,"CUDA-Einschaltdauer"));
    assert(!runner.running());
    workload->setCurrentIndex(combined);
    assert(choose->isEnabled() && restore->isEnabled() && hasText(runner,timing));
    // Never start a hardware workload from a UI test.
    workload->setCurrentIndex(workload->findData("simulate"));
    assert(workload->currentData()=="simulate" && start->isEnabled());
    runner.start(name);
    assert(progressTimer->isActive());
    QElapsedTimer timer;
    timer.start();
    while (runner.running() && timer.elapsed()<10000) process(20);
    assert(!runner.running() && hasText(runner,"Simulation") && hasText(runner,"abgeschlossen"));
    assert(!progressTimer->isActive());
    QWidget host;
    ktc::RunView tab(&host,ktc::RunView::Mode::Embedded);
    assert(!tab.isWindow() && !tab.running());
    assert(tab.findChild<QComboBox*>()->currentData()=="simulate");
    QList<bool> events;
    QObject::connect(&tab,&ktc::RunView::activityChanged,&tab,[&events](bool active){events.append(active);});
    int cancellations=0;
    QObject::connect(&tab,&ktc::RunView::progressChanged,&tab,[&](const QString &text) {
        if (text=="Abbruch läuft") ++cancellations;
    });
    tab.start(dir.filePath("embedded"));
    // Publication is complete, but the Qt completion event is deliberately pending.
    assert(QThreadPool::globalInstance()->waitForDone(int(ktc::runview_test::timeout.count())));
    assert(QFile::exists(dir.filePath("embedded/result.json")) && tab.running());
    tab.cancel();
    tab.start(dir.filePath("duplicate"));
    assert(!cancellations && !QFile::exists(dir.filePath("duplicate")));
    timer.restart();
    while (tab.running() && timer.elapsed()<10000) process(20);
    assert(!tab.running() && events==QList<bool>({true,false}));
    assert(hasText(tab,"abgeschlossen"));
    const auto capture=ktc::replay(name);
    assert(capture.error.isEmpty() && capture.rows.size()==81);
    separatePlayback(capture,dir);
    gameIncidents(capture,dir.filePath("game-simulation"));
    ktc::Diagnosis live;
    auto *clock=live.findChild<QCheckBox*>("autoClock");
    const auto now=ktc::monotonicUs();
    for (int i=0;i<3;++i) {
        auto point=capture.rows[i];
        // Rebase field timestamps with the row. A shifted header alone
        // must no longer make old clock readings count as new samples.
        const auto stamp=now-(2-i)*ktc::usPerSecond;
        point["mono_us"]=stamp;
        point["begin_us"]=stamp;
        auto fields=point.value("quality").toObject();
        for (const auto &key:fields.keys()) {
            auto field=fields.value(key).toObject();
            field["mono_us"]=stamp;
            fields[key]=field;
        }
        point["quality"]=fields;
        point["cpu_mhz"]=603;
        live.push(point);
        if (!i) {
            clock->setChecked(true);
            assert(clock->isChecked());
        }
        assert(live.unsaved()==(i==2));
    }
    assert(live.unsaved() && !clock->isChecked());
    ktc::Diagnosis replay(true);
    replay.load(name);
    replay.show();
    timer.restart();
    while (!hasText(replay,"81 Messpunkte") && timer.elapsed()<10000) process(20);
    assert(hasText(replay,"81 Messpunkte"));
    replay.load(dir.filePath("fehlt.jsonl"));
    timer.restart();
    while (!hasText(replay,"Aufnahme fehlt") && timer.elapsed()<10000) process(20);
    assert(hasText(replay,"Aufnahme fehlt") && hasText(replay,"81 Messpunkte"));
    ktc::HealthView detail(nullptr);
    detail.refresh(capture.host,capture.rows.back());
    detail.show();
    auto *table=detail.findChild<QTableWidget*>();
    assert(table && table->rowCount()>5);
    auto metrics=capture.rows.back();
    auto fields=metrics.value("quality").toObject();
    const auto at=metrics.value("mono_us").toInteger();
    for (const auto *key:{"core_mhz","core_pct","gpu_allocated_mib","gpu_reserved_mib","gpu_used_mib"})
        fields[key]=QJsonObject{{"state","valid"},{"unit",ktc::expectedUnit(key)},{"source","simulation"},
                                {"age_ms",0},{"mono_us",at}};
    metrics["quality"]=fields;
    metrics["core_mhz"]=QJsonArray{QJsonValue(),QJsonValue()};
    metrics["core_pct"]=QJsonArray{0,QJsonValue()};
    metrics["gpu_used_mib"]=1825;
    metrics["gpu_allocated_mib"]=1381;
    metrics["gpu_reserved_mib"]=444;
    detail.refresh(capture.host,metrics);
    for (const auto &label:{"0 von 2 auswertbar","1 von 2 auswertbar","VRAM inkl. Reserve",
                            "Belegter VRAM","Reservierter VRAM"})
        assert(table->findItems(label,Qt::MatchExactly).size()==1);
    const auto memory=ktc::summary({metrics});
    assert(memory["gpu_allocated_mib"]["mean"]==1381 && memory["gpu_reserved_mib"]["mean"]==444);
    ktc::BenchmarkDialog benchmark;
    benchmark.show();
    saveBenchmark(benchmark,dir);
    coolingReport();
    coolingReference(benchmark,dir);
    auto dual=capture.rows;
    for (size_t i=1;i<dual.size();++i) {
        auto &point=dual[i];
        auto quality=point.value("quality").toObject();
        const auto stamp=point.value("mono_us").toInteger();
        const auto delta=stamp-dual[i-1].value("mono_us").toInteger();
        const auto field=[&](const QString &unit,const QString &source) {
            return QJsonObject{{"state","valid"},{"mono_us",stamp},{"age_ms",0},
                               {"unit",unit},{"source",source},{"interval_us",delta}};
        };
        quality["throughput"]=field("GFLOP/s","CUDA FP32 FMA");
        quality["cpu_throughput"]=field("MiB/s","SHA-256");
        point["quality"]=quality;
        point["throughput"]=1234.;
        point["cpu_throughput"]=321.;
    }
    const auto synthetic=dir.filePath("dual-simulation");
    assert(ktc::saveBundle(dual,capture.host,synthetic).isEmpty());
    ktc::CompareView compare(nullptr,synthetic);
    compare.show();
    QComboBox *rates=nullptr;
    for (auto *box:compare.findChildren<QComboBox*>())
        if (box->findText("Durchsatz von CPU und GPU")>=0) rates=box;
    assert(rates);
    rates->setCurrentIndex(rates->findText("Durchsatz von CPU und GPU"));
    timer.restart();
    while (!hasText(compare,"81 Punkte") && timer.elapsed()<10000) process(20);
    assert(hasText(compare,"81 Punkte"));
    compareReplacement(compare,capture,dir);
    for (auto view:std::array<QWidget*,5>{&runner,&replay,&detail,&compare,&benchmark}) {
        const auto pixmap=view->grab();
        assert(!pixmap.isNull());
        view->close();
    }
    process(100);
}
