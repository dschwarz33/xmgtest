#include "language.hpp"
#include "benchview.hpp"
#include "benchmark.hpp"
#include "reference.hpp"
#include "benchmarklimits.hpp"
#include "thermalcurve.hpp"
#include <QInputDialog>
#include "capture.hpp"
#include <QtConcurrent/QtConcurrentRun>
#include <QDateTime>
#include <QCheckBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QJsonDocument>
#include <QLabel>
#include <QLocale>
#include <QMap>
#include <QPushButton>
#include <QTabWidget>
#include <QTemporaryFile>
#include <QTextBrowser>
#include <QVBoxLayout>
#include <cerrno>
#include <unistd.h>

namespace ktc {
namespace {
constexpr qint64 maxCombinedBytes=16*1024*1024;
const QString jsonFilter="JSON (*.json)";
QString trial() { return ui::tr("Probelauf mit 9 s   ·   2 s Ruhe, 2 s Last, 3 s Messung, 2 s Abkühlung","9 s trial   ·   2 s idle, 2 s warm-up, 3 s measurement, 2 s cooldown"); }

QJsonObject error(const QString &message) {
    return {{"ok",false},{"message",message}};
}

QJsonObject evaluate(const QString &path,const QString &recipe) {
    QJsonObject p = recipe.isEmpty() ?
        QJsonObject{{"mode","system"},{"baseline_s",2},{"load_s",2},{"measure_s",3},{"cooldown_s",2}}
        : readObject(recipe);
    if (p.isEmpty()) return error(ui::tr("Protokoll fehlt, ist ungültig oder nicht lesbar.","Missing, invalid or unreadable protocol."));
    const auto data=replay(path);
    if (!data.error.isEmpty()) return error(data.error);
    p["host"]=data.host;
    return benchmark(p,data.rows);
}
QJsonObject compareFiles(const QStringList &before,const QStringList &after,bool paired,
                         const QString &degradedFile) {
    QJsonObject request{{"paired",paired}};
    qint64 remaining=maxCombinedBytes;
    QJsonObject stored, degraded;
    if (!degradedFile.isEmpty()) {
        if (paired) return error(ui::tr("Für die zusätzliche Referenz vor der Reinigung sind unabhängige Läufe erforderlich.","The additional pre-cleaning reference requires independent runs."));
        degraded=readReference(degradedFile);
        if (!degraded["ok"].toBool()) return error(ui::tr("Vor Reinigung · ","Before cleaning · ")+degraded["message"].toString());
        if (degraded["paired"].toBool()) return error(ui::tr("Für die Referenz vor der Reinigung sind unabhängige Messblöcke erforderlich.","The pre-cleaning reference requires independent measurement blocks."));
        request["degraded"]=degraded["reference"];
    }
    for (const auto *group:{&before,&after}) {
        if (group==&before && group->size()==1) {
            stored=readReference(group->first());
            if (!stored["ok"].toBool()) return stored;
            if (paired!=stored["paired"].toBool()) return error(ui::tr("Paarung und Referenzprotokoll stimmen nicht überein.","Pairing does not match the reference protocol."));
            request["reference"]=stored["reference"];
            continue;
        }
        if (group->size()>benchmark_limits::maxGroupSize) return error(ui::tr("Maximal 256 Ergebnisdateien pro Gruppe auswählen.","Select up to 256 result files per group."));
        QJsonArray runs;
        for (const auto &path:*group) {
            const QFileInfo info(path);
            if (info.size()>remaining) return error(ui::tr("Zusammen höchstens 16 MiB auswählen.","Select up to 16 MiB in total."));
            const auto entry=readObject(path);
            if (entry.isEmpty() || !entry.contains("benchmark_schema"))
                return error(ui::tr("Kein lesbares Laufergebnis in ","No readable run result in ")+info.fileName());
            remaining-=info.size();
            runs.append(entry);
        }
        request[group==&before?"reference":"current"]=runs;
    }
    auto result=compareRuns(request);
    if (!degraded.isEmpty()) {
        result["degraded_id"]=degraded.value("version_id");
        result["degraded_note"]=degraded.value("reason");
    }
    if (!stored.isEmpty()) {
        result["reference_id"]=stored.value("version_id");
        result["reference_note"]=stored.value("reason");
    }
    return result;
}

// Publish the fully written file in one step. No check-then-replace race.
QJsonObject publish(const QString &path,const QJsonObject &result) {
    const auto payload=QJsonDocument(result).toJson(QJsonDocument::Indented);
    QTemporaryFile file(QFileInfo(path).dir().absoluteFilePath(".ktc-benchmark-XXXXXX"));
    if (!file.open() || file.write(payload)!=payload.size() || !file.flush())
        return error(ui::tr("Schreiben fehlgeschlagen. Platz und Zugriffsrechte prüfen.","Write failed. Check available space and access permissions."));
    const auto from=QFile::encodeName(file.fileName()),to=QFile::encodeName(path);
    if (::link(from.constData(),to.constData())!=0)
        return error(errno==EEXIST ? ui::tr("Diese Datei existiert bereits. Einen neuen Namen wählen.","File already exists. Choose a new name.")
                                  : ui::tr("Veröffentlichen fehlgeschlagen. Zielordner und Dateisystem prüfen.","Saving failed. Check the target folder and filesystem."));
    return {{"ok",true},{"message",ui::tr("Gespeichert   ·   ","Saved   ·   ")+path}};
}

QString number(const QJsonValue &v,const QString &unit={},int precision=1) {
    if (!v.isDouble()) return ui::tr("k. A.","n/a");
    const auto value=QLocale(ui::english.load()?QLocale::English:QLocale::German).toString(v.toDouble(),'f',precision);
    return unit.isEmpty()?value:value+" "+unit;
}

QString throughput(const QJsonObject &values,const QJsonObject &protocol) {
    const auto primary=number(values["throughput"],protocol["throughput_unit"].toString());
    if (protocol["runner_workload"]!="combined" && !values.contains("cpu_throughput") &&
        protocol["cpu_throughput_unit"].toString().isEmpty()) return ui::tr("Durchsatz    ","Throughput    ")+primary;
    return ui::tr("CPU-Durchsatz    ","CPU throughput    ")+number(values["cpu_throughput"],protocol["cpu_throughput_unit"].toString())+
           ui::tr("     ·     GPU-Durchsatz    ","     ·     GPU throughput    ")+primary;
}

} // namespace

QString benchmarkMessage(const QString &message) {
    if (!ui::english.load(std::memory_order_relaxed) || message.isEmpty()) return message;
    static const QMap<QString,QString> known{
        {"Messung wird vorbereitet.","Preparing recording."},{"Messung läuft.","Recording."},
        {"Simulierte Messung","Simulated measurement"},
        {"Messung auf Wunsch abgebrochen.","Recording cancelled by user."},
        {"Messung abgebrochen.","Recording cancelled."},
        {"Messung wurde vorzeitig beendet.","Recording stopped early."},
        {"Systemtest vollständig. Vergleichbarkeit eingeschränkt.","System test complete. Comparability is limited."},
        {"Lauf vollständig. Vergleichsbedingungen prüfen.","Run complete. Check the comparison conditions."},
        {"Der Netzbetrieb ist nicht bestätigt.","AC power is unconfirmed."},
        {"Die Mainboardautomatik ist nicht bestätigt.","Mainboard fan control is unconfirmed."},
        {"Aktives Leistungsprofil unbekannt.","Unknown active power profile."},
        {"Beide Lüfter müssen eine aktuelle Drehzahl melden.","Both fans must report a current speed."},
        {"EC-Temperatur fehlt oder erreicht die Startgrenze.","Missing EC temperature or starting limit reached."},
        {"GPU-Schutzstatus fehlt oder eine Begrenzung ist aktiv.","GPU protection status missing or a limit is active."},
        {"Aktive CPU-Kerne sind unter 1 GHz gefallen.","Active CPU cores dropped below 1 GHz."},
        {"Aktuelle GPU-Leistung, Auslastung oder Takt fehlen.","Missing current GPU power, utilization or clock speed."},
        {"Die GPU ist bereits stark ausgelastet. Andere Last zuerst beenden.","GPU already busy. Stop other workloads first."},
        {"Der Schutzstatus des AMD-Prozessors ist nicht aktuell.","AMD CPU protection status is out of date."},
        {"Die CPU-Paketleistung fehlt oder ist veraltet.","CPU package power is missing or stale."},
        {"Die CPU-Auslastung ist nicht aktuell.","CPU utilization is stale."},
        {"Zu viel Hintergrundlast für den Kombitest.","Background load too high for the combined test."},
        {"CCD-Temperatur fehlt oder erreicht die Stoppgrenze.","Missing CCD temperature or stop threshold reached."},
        {"Der NVIDIA-Status zur Leistungsgrenze fehlt.","Missing NVIDIA power limit status."},
        {"Temperaturgrenze des Kombitests erreicht.","Combined test temperature limit reached."},
        {"Für den Kombitest zuerst abkühlen lassen.","Allow the laptop to cool before starting the combined test."},
        {"Messung unterbrochen oder Sensorantwort zu spät.","Measurement interrupted or late sensor response."},
        {"Leistungsprofil oder Lüfterzuständigkeit haben sich geändert.","Power profile or fan control changed."},
        {"Netzstatus hat sich geändert.","AC power state changed."},
        {"Takt des belasteten Kerns unter 1 GHz.","Loaded core dropped below 1 GHz."},
        {"Kein gültiger CPU-Takt unter Stufenlast.","No valid CPU frequency during the step test."},
        {"Ein Lauf ist unvollständig oder nicht vergleichbar.","A run is incomplete or incomparable."},
        {"Zwei bis 256 Referenzläufe und ein bis 256 neue Läufe erforderlich.","Requires 2 to 256 reference runs and 1 to 256 new runs."},
        {"Die zweite Referenz braucht mindestens zwei unabhängige Läufe ohne Paarung.","The second reference needs at least two independent, unpaired runs."},
        {"Protokolle, Quellen, Profile oder Modi weichen voneinander ab.","Protocols, sources, profiles or modes differ."},
        {"Die Kühlprüfung benötigt unabhängige Gruppen im Modus cooling.","Cooling checks require independent groups in cooling mode."},
        {"Vor dem Test eine technische Toleranz in Kelvin festlegen.","Set a technical tolerance in kelvin before testing."},
        {"Vollständige Kurven mit geprüfter Plateauphase, gleichem Energieprofil und passender Leistung und Drehzahl sind erforderlich.",
         "Requires complete curves, a verified plateau, the same power profile and matching power and fan speeds."},
        {"Die Messungen vor der Reinigung grenzen sich nicht eindeutig von der sauberen Referenz ab.",
         "The pre-cleaning measurements are not clearly distinct from the clean reference."},
        {"Einzellauf auffällig. Bitte bei gleichen Bedingungen unabhängig wiederholen.",
         "A single run was unusual. Repeat independently under the same conditions."},
        {"Eine Einzelmessung reicht für einen Wartungshinweis nicht aus.","A single measurement cannot establish a maintenance alert."},
        {"Die CPU-Erwärmung gegenüber der Ansaugluft liegt innerhalb der Toleranz oder niedriger.",
         "CPU temperature rise above intake is within tolerance or lower."},
        {"Eine erhöhte CPU-Erwärmung ist nicht ausreichend belegt.","Insufficient evidence of higher CPU heating."},
        {"Die erhöhte Erwärmung bestätigt sich nicht in allen Wiederholungen.","Increased heating was not seen in all repeats."},
        {"Die CPU ist wärmer, aber die Kurven liegen nicht durchgehend näher am Zustand vor der Reinigung.",
         "The CPU is warmer. Some curves are still closer to the clean reference."},
        {"Kühlung prüfen. Die CPU erwärmt sich wiederholt stärker als bei der Referenz. Luftzufuhr und Lüfter prüfen.",
         "The CPU repeatedly heats up more than in the reference runs. Check air intake and fans."},
        {"Kühlung prüfen. Die CPU erwärmt sich wiederholt stärker und die Kurven liegen näher am Zustand vor der Reinigung.",
         "The CPU repeatedly heats up more and the curves are closer to the pre-cleaning reference."},
        {"Die Lüfterzuständigkeit wurde nicht bestätigt.","Fan control was not confirmed."},
        {"Das Leistungsprofil fehlt.","Power profile missing."},
        {"Die Kennung des unabhängigen Messblocks fehlt.","Independent block identifier missing."},
        {"Profil oder Lüfterstatus nicht durchgehend bestätigt.","Profile or fan status not continuously confirmed."},
        {"Kein messbarer Durchsatz.","No measurable throughput."},
        {"Wechselnde Laststufen sind keine stationäre Kühlreferenz.","Changing loads cannot serve as a steady-state cooling reference."},
        {"Angabe fehlt für ","Missing value for "},{"Ausgangstemperatur schwankt bei ","Unstable initial temperature for "},
        {"Ausgangszustand unvollständig für ","Incomplete initial state for "},
        {"Unvollständiges Messfenster für ","Incomplete measurement window for "},
        {"Temperaturtrend außerhalb der Vorgabe für ","Temperature trend outside limits for "},
        {"Kein aktiver Betrieb für ","No activity for "},{"Kein stabiles Messfenster für ","No stable measurement window for "},
        {"Einzellauf mit 95-Prozent-Vorhersagebereich der Referenz.","Single run with 95% prediction interval."},
        {"Geplante Paare mit 95-Prozent-Intervall der mittleren Differenz.","Planned pairs with 95% interval for the mean difference."},
        {"Unabhängige Laufmittelwerte mit 95-Prozent-Intervall der Differenz.","Independent run means with 95% interval for the difference."},
        {"Streuung zu klein für ein belastbares Intervall oder eine Effektgröße.","Insufficient variation for a reliable interval or effect size."}
    };
    return known.value(message,message);
}

QString stepSummary(const QJsonObject &report) {
    const auto raw=report["message"].toString();
    if (!ui::english.load(std::memory_order_relaxed) || !report["valid_clocks"].isDouble()) return raw;
    const auto current=report["first_drop"].toObject()["current"].toObject();
    const auto core=report["worker"].toObject();
    QString result;
    if (current["worker_mhz"].toDouble(lowClockMHz)<lowClockMHz)
        result=QString("Test core %1 in stage %2 at %3 MHz. Cause unknown.")
            .arg(core["id"].toInt()).arg(current["step"].toInt()).arg(current["worker_mhz"].toDouble());
    else if (!report["valid_clocks"].toInt()) result="No valid clock readings under stepped load.";
    else if (!report["below_1ghz"].toInt()) result="No clock speed below 1 GHz recorded.";
    else if (current["cpu_mhz"].isDouble())
        result=QString("First reading below 1 GHz in stage %1 at %2 MHz. Cause unknown.")
            .arg(current["step"].toInt()).arg(current["cpu_mhz"].toDouble());
    else return raw;
    if (report["samples"].toInt()) result+=QString(" Valid clocks in %1 of %2 samples.")
        .arg(report["valid_clocks"].toInt()).arg(report["samples"].toInt());
    if (report["invalid_steps"].toInt()) result+=QString(" Invalid stage in %1 samples.").arg(report["invalid_steps"].toInt());
    return result;
}

QString benchmarkReport(const QJsonObject &out) {
    QString html;
    const auto title=[&](const QString &label){
        html+="<h3 style='color:#82e6d2'>"+label.toHtmlEscaped()+"</h3>";
    };
    const auto line=[&](const QString &label){
        html+="<div>"+label.toHtmlEscaped()+"</div>";
    };
    const auto mode=out["mode"]=="cooling" ? ui::tr("Kühlvergleich","Cooling comparison") : ui::tr("Systemtest","System test");
    const auto m=out["metrics"].toObject();
    if (out.contains("benchmark_schema")) {
        const auto p=out["protocol"].toObject();
        const auto kind=p["runner_workload"]=="steps" ? ui::tr("Stufentest   ·   ","Step test   ·   ") :
                        p["runner_workload"]=="combined" ? ui::tr("CPU + GPU kombiniert   ·   ","Combined CPU + GPU   ·   ") : QString();
        title(mode+"   ·   "+kind+(out["phase"]=="Complete" ? ui::tr("abgeschlossen","completed") : ui::tr("abgebrochen","aborted")));
        const QMap<QString,QString> phaseNames{{"Prepare",ui::tr("Prüfung","Preflight")},{"Baseline",ui::tr("Ruhe","Idle")},
            {"Load",ui::tr("Last","Warm-up")},{"Measure",ui::tr("Messung","Measurement")},{"Cooldown",ui::tr("Abkühlung","Cooldown")},
            {"Complete",ui::tr("Abschluss","Complete")},{"Aborted",ui::tr("Abbruch","Aborted")}};
        QStringList trace;
        for (const auto value:out["phases"].toArray()) {
            const auto phase=value.toObject();
            const auto offset=phase["offset_us"].toDouble()/microsecondsPerSecond;
            trace<<phaseNames.value(phase["phase"].toString())+" "+number(offset,"s");
        }
        line(trace.join("    ›    "));
        if (out["steps"].isObject()) {
            const auto report=out["steps"].toObject();
            title(ui::tr("Stufen mit gemeinsamer Last","Combined load stages"));
            line(stepSummary(report));
            const auto worker=report["worker"].toObject();
            if (!worker.isEmpty())
                line(ui::tr("Testkern %1 · Minimum %2 · %3 gültige Werte · %4 im Bereich 550 bis 650 MHz","Test core %1 · Minimum %2 · %3 valid readings · %4 between 550 and 650 MHz")
                    .arg(worker["id"].toInt()).arg(number(worker["min_mhz"],"MHz",0))
                    .arg(worker["valid_clocks"].toInt()).arg(worker["near_600mhz"].toInt()));
            line(ui::tr("Mittelwerte für Leistung und GPU-Auslastung, Höchstwerte für Temperaturen.","Mean power and GPU utilization, peak temperatures."));
            for (const auto value:report["stages"].toArray()) {
                const auto row=value.toObject();
                line(ui::tr("Stufe %1 · CUDA %2 · CPU min. %3 · CPU %4 bei max. %5 · GPU %6 bei max. %7 · Auslastung %8","Stage %1 · CUDA %2 · CPU min. %3 · CPU %4 at max. %5 · GPU %6 at max. %7 · Utilization %8")
                    .arg(row["step"].toInt()).arg(number(row["duty_pct"],"%",0),
                         number(row["min_cpu_mhz"],"MHz",0),number(row["avg_cpu_w"],"W"),
                         number(row["max_cpu_c"],"°C"),number(row["avg_gpu_w"],"W"),
                         number(row["max_gpu_c"],"°C"),number(row["avg_gpu_pct"],"%")));
            }
            const auto drop=report["first_drop"].toObject()["current"].toObject();
            if (!drop.isEmpty()) {
                line(ui::tr("Beim ersten Einbruch   ·   Testkern ","First clock drop   ·   Test core ")+number(drop["worker_mhz"],"MHz",0)
                     +ui::tr("   ·   CPU-Median ","   ·   CPU median ")+number(drop["cpu_mhz"],"MHz",0)
                     +ui::tr("   ·   Linux-Obergrenze ","   ·   Linux limit ")+number(drop["cpu_limit_mhz"],"MHz",0)
                     +"   ·   CPU "+number(drop["cpu_w"],"W")+"   ·   GPU "+number(drop["gpu_w"],"W"));
            }
        }
        if (m.isEmpty()) return html;
        title(ui::tr("Zeitgewichtete Mittelwerte","Time-weighted means"));
        const auto temperature=[&](const QString &id) {
            const auto delta=m["delta_"+id+"_k"];
            return id.toUpper()+"    "+number(m[id+"_c"],"°C")+ui::tr("     ·     Leistung ","     ·     Power ")+
                   number(m[id+"_w"],"W")+(delta.isDouble()?"     ·     "+number(delta,"K")+ui::tr(" über Ansaugluft"," above intake"):QString());
        };
        line(temperature("cpu"));
        line(temperature("gpu"));
        line(ui::tr("Ansaugluft    ","Intake air    ")+number(m["ambient_c"],"°C")+ui::tr("     ·     Lüfter 1    ","     ·     Fan 1    ")+
             number(m["fan1_rpm"],ui::tr("U/min","rpm"),0)+ui::tr("     ·     Lüfter 2    ","     ·     Fan 2    ")+number(m["fan2_rpm"],ui::tr("U/min","rpm"),0));
        const QMap<QString,QString> profiles{{"performance",ui::tr("Leistung","Performance")},{"balanced",ui::tr("Ausgeglichen","Balanced")},
                                              {"power-saver",ui::tr("Energiesparen","Power saver")}};
        const auto profile=out["profile"].toString();
        line(throughput(m,p)+
             ui::tr("     ·     Profil    ","     ·     Profile    ")+profiles.value(profile,profile.isEmpty()?ui::tr("unbekannt","unknown"):profile));
        const auto curve=out["thermal_curve"].toObject();
        const auto cpu=curve["cpu_c"].toArray(),gpu=curve["gpu_c"].toArray();
        if (cpu.size()==thermal::binCount || gpu.size()==thermal::binCount) {
            title(ui::tr("Temperaturverlauf in °C","Temperature curve in °C"));
            line(ui::tr("Pro Phase sind die Mittelwerte von vier gleich langen Abschnitten angegeben.","Each phase shows the means of four equal intervals."));
            html+="<table cellpadding='4'><tr><th>Phase</th><th>CPU</th><th>GPU</th></tr>";
            qsizetype offset=0;
            for (const auto &name:QStringList{ui::tr("Last","Warm-up"),ui::tr("Messung","Measurement"),ui::tr("Abkühlung","Cooldown")}) {
                html+="<tr><td>"+name+"</td>";
                for (const auto *readings:{&cpu,&gpu}) {
                    QStringList values;
                    if (readings->size()==thermal::binCount) {
                        for (qsizetype i=0;i<thermal::binsPerPhase;++i)
                            values<<number(readings->at(offset+i));
                    } else values<<ui::tr("k. A.","n/a");
                    html+="<td>"+values.join(" · ").toHtmlEscaped()+"</td>";
                }
                html+="</tr>";
                offset+=thermal::binsPerPhase;
            }
            html+="</table>";
        }
        const auto issues=out["issues"].toArray();
        if (!issues.isEmpty()) title(ui::tr("Einschränkungen","Limitations"));
        const QMap<QString,QString> captions{
            {"cpu_w",ui::tr("CPU-Leistung","CPU power")},{"gpu_w",ui::tr("GPU-Leistung","GPU power")},{"cpu_c",ui::tr("CPU-Temperatur","CPU temperature")},
            {"gpu_c",ui::tr("GPU-Temperatur","GPU temperature")},{"fan1_rpm",ui::tr("Drehzahl von Lüfter 1","Fan 1 speed")},
            {"fan2_rpm",ui::tr("Drehzahl von Lüfter 2","Fan 2 speed")},{"throughput",ui::tr("Durchsatz","Throughput")},
            {"cpu_throughput",ui::tr("CPU-Durchsatz","CPU throughput")},{"cpu_throughput_unit",ui::tr("Einheit des CPU-Durchsatzes","CPU throughput unit")},
            {"ambient_c",ui::tr("Ansaugluft","Intake air")},{"workload_version",ui::tr("Version der Anwendung","Application version")},
            {"workload",ui::tr("Arbeitslast","Workload")},{"load_point",ui::tr("Lastpunkt","Operating point")},{"setup",ui::tr("Aufstellung","Setup")},
            {"power_source",ui::tr("Stromversorgung","Power source")},{"machine",ui::tr("Gerätekennung","Device ID")},
            {"intake_source",ui::tr("Messmethode für die Ansaugluft","Intake measurement method")},{"throughput_unit",ui::tr("Durchsatzeinheit","Throughput unit")},
            {"fan_mode",ui::tr("Lüftermodus","Fan mode")},{"driver",ui::tr("Treiber","Driver")},{"kernel","Kernel"},{"firmware","Firmware"}};
        int missingLimits=0;
        for (const auto &issue:issues) {
            const auto description=issue.toString();
            if (description.startsWith("Toleranz fehlt für ")) { ++missingLimits; continue; }
            const auto key=description.section(' ',-1);
            line("•   "+(captions.contains(key) ? benchmarkMessage(description.chopped(key.size()))+captions.value(key)
                                                  : benchmarkMessage(description)));
        }
        if (missingLimits) line(ui::tr("•   %1 Toleranzen für Stabilität und Vergleich fehlen.","•   %1 stability and comparison tolerances missing.").arg(missingLimits));
    } else if (out["ok"]==true) {
        const auto check=out["cooling_check"].toObject();
        if (!check.isEmpty()) {
            if (check["state"]=="warning")
                html+=ui::tr("<h3 style='color:#ffb566'>Kühlung prüfen</h3>","<h3 style='color:#ffb566'>Check cooling</h3>");
            else title(ui::tr("Kühlleistung","Cooling performance"));
            line(benchmarkMessage(check["message"].toString()));
            if (check["distance_clean_k"].isDouble() && check["distance_degraded_k"].isDouble()) {
                line(ui::tr("Kurvenabstand zur sauberen Referenz    ","Curve distance to clean reference    ")+number(check["distance_clean_k"],"K",2)+
                     ui::tr("   ·   Vor Reinigung    ","   ·   Before cleaning    ")+number(check["distance_degraded_k"],"K",2));
                line(ui::tr("Ein kleinerer Wert bedeutet einen ähnlicheren Temperaturverlauf.","Smaller values indicate closer temperature curves."));
            }
            if (check["separation_k"].isDouble())
                line(ui::tr("Abstand zwischen den beiden Referenzkurven    ","Distance between reference curves    ")+number(check["separation_k"],"K",2));
        }
        title(mode+ui::tr("   ·   CPU über Ansaugluft","   ·   CPU above intake temperature"));
        if (out.contains("reference_id")) {
            line(ui::tr("Referenz ","Reference ")+out["reference_id"].toString().left(referenceIdPreviewLength)+"    ·    "+out["reference_note"].toString());
        }
        if (out.contains("degraded_id"))
            line(ui::tr("Vor Reinigung ","Before cleaning ")+out["degraded_id"].toString().left(referenceIdPreviewLength)+"    ·    "+out["degraded_note"].toString());
        line(ui::tr("Referenz    ","Reference    ")+number(out["mean_reference_k"],"K",2)+"   (n = "+
             number(out["reference_n"],{},0)+ui::tr(")     ·     Aktuell    ",")     ·     Current    ")+number(out["mean_current_k"],"K",2)+
             "   (n = "+number(out["current_n"],{},0)+")");
        line(ui::tr("Änderung    ","Change    ")+number(out["difference_k"],"K",2));
        const bool single=out["current_n"]==1;
        const auto bounds=out[single?"prediction_95_k":"difference_ci_95_k"].toArray();
        if (bounds.size()==2) {
            title(single?ui::tr("95-Prozent-Vorhersagebereich für einen Lauf","95% prediction interval for a single run"):
                         ui::tr("95-Prozent-Konfidenzintervall der Differenz","95% confidence interval for the difference"));
            line(number(bounds.first(),"K",2)+ui::tr(" bis "," to ")+number(bounds.last(),"K",2));
        }
        if (out["paired"].toBool()) line("Cohen’s dz    "+number(out["cohen_dz"],{},3));
        else if (!single)
            line("Cohen’s d    "+number(out["cohen_d"],{},3)+"     ·     Hedges’ g    "+number(out["hedges_g"],{},3));
        if (out.contains("technical_tolerance_k")) {
            const QMap<QString,QString> verdict{{"higher",ui::tr("Höhere Temperaturdifferenz","Higher temperature difference")},{"lower",ui::tr("Niedrigere Temperaturdifferenz","Lower temperature difference")},
                {"within_tolerance",ui::tr("Innerhalb der Toleranz","Within tolerance")},{"insufficient_data",ui::tr("Unsicherheit zu groß","Excessive uncertainty")}};
            line(verdict.value(out["verdict"].toString())+ui::tr("    ·    Toleranz ±","    ·    Tolerance ±")+number(out["technical_tolerance_k"],"K",2));
        }
        const auto changes=out["secondary_changes"].toObject();
        title(ui::tr("Weitere Änderungen gegenüber der Referenz","Other changes from reference"));
        line("CPU    "+number(changes["cpu_w"],"W")+"     ·     GPU    "+number(changes["gpu_w"],"W"));
        line(throughput(changes,out));
        line(ui::tr("Lüfter 1    ","Fan 1    ")+number(changes["fan1_rpm"],ui::tr("U/min","rpm"),0)+
             ui::tr("     ·     Lüfter 2    ","     ·     Fan 2    ")+number(changes["fan2_rpm"],ui::tr("U/min","rpm"),0));
    }
    return html;
}

namespace {
QLabel *label(const QString &value,const QString &style="sub") {
    auto *l=new QLabel(value);
    l->setObjectName(style);
    l->setTextFormat(Qt::PlainText);
    l->setWordWrap(true);
    l->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    return l;
}
QPushButton *button(const QString &caption) {
    auto *b=new QPushButton(caption);
    b->setAutoDefault(false);
    return b;
}
} // namespace

BenchmarkDialog::BenchmarkDialog(QWidget *parent):QDialog(parent) {
    setWindowTitle(ui::tr("Kühlbenchmark   ·   XMG Thermik","Cooling benchmark   ·   XMG Thermik"));
    resize(825,675);
    auto *layout=new QVBoxLayout(this);
    layout->setContentsMargins(20,18,20,18);
    layout->setSpacing(12);
    layout->addWidget(label(ui::tr("Kühlbenchmark","Cooling benchmark"),"title"));
    layout->addWidget(label(ui::tr("Offline-Auswertung gespeicherter Messungen. Die Hardware und die Lüftersteuerung bleiben unverändert.","Offline analysis of saved recordings. Hardware and fan settings remain unchanged.")));
    tabs=new QTabWidget;
    layout->addWidget(tabs);
    auto *single=new QWidget;
    auto *one=new QGridLayout(single);
    auto *file=button(ui::tr("Aufnahme …","Recording …")), *folder=button(ui::tr("Ordner …","Folder …")), *recipe=button(ui::tr("Protokoll …","Protocol …"));
    auto *reset=button(ui::tr("Probelauf","Trial"));
    auto *path=label(ui::tr("JSONL-Datei oder Aufnahmeordner auswählen.","Select a JSONL file or recording folder."));
    auto *selection=label(trial());
    one->addWidget(file,0,0);
    one->addWidget(folder,0,1);
    one->addWidget(path,0,2);
    one->addWidget(recipe,1,0);
    one->addWidget(reset,1,1);
    one->addWidget(selection,1,2);
    one->setColumnStretch(2,1);
    tabs->addTab(single,ui::tr("Lauf auswerten","Analyze run"));
    const auto selectCapture=[this,path,selection](const QString &entry) {
        if (entry.isEmpty()) return;
        capture=entry;
        const auto preset=QFileInfo(entry).isDir()?QDir(entry).filePath("protocol.json"):QString();
        protocol=!preset.isEmpty() && QFileInfo(preset).isFile()?preset:QString();
        selection->setText(protocol.isEmpty()?trial():ui::tr("Protokoll des gewählten Messlaufs","Selected run protocol"));
        selection->setToolTip(Qt::convertFromPlainText(protocol));
        path->setText(QFileInfo(entry).fileName());
        path->setToolTip(Qt::convertFromPlainText(entry));
        changed();
    };
    connect(file,&QPushButton::clicked,this,[this,selectCapture]{
        selectCapture(QFileDialog::getOpenFileName(this,ui::tr("Messung auswählen","Choose recording"),{},ui::tr("Aufnahmen (*.jsonl)","Recordings (*.jsonl)")));
    });
    connect(folder,&QPushButton::clicked,this,[this,selectCapture]{
        selectCapture(QFileDialog::getExistingDirectory(this,ui::tr("Ordner mit metadata.json und samples.jsonl auswählen","Choose a folder containing metadata.json and samples.jsonl")));
    });
    connect(recipe,&QPushButton::clicked,this,[this,selection]{
        const auto chosen=QFileDialog::getOpenFileName(this,ui::tr("Phasenprotokoll auswählen","Choose phase protocol"),{},jsonFilter);
        if (chosen.isEmpty()) return;
        protocol=chosen;
        selection->setText(QFileInfo(protocol).fileName());
        selection->setToolTip(Qt::convertFromPlainText(protocol));
        changed();
    });
    connect(reset,&QPushButton::clicked,this,[this,selection]{
        protocol.clear();
        selection->setText(trial());
        selection->setToolTip({});
        changed();
    });

    auto *groups=new QWidget;
    auto *two=new QGridLayout(groups);
    auto pick=[this,two](int index,const QString &caption,const QString &hint,QStringList *group) {
        auto *choose=button(caption);
        auto *info=label(hint);
        two->addWidget(choose,index,0);
        const bool third=group==&degraded;
        two->addWidget(info,index,1,1,third?1:2);
        if (third) {
            chooseDegraded=choose;
            clearDegraded=button(ui::tr("Entfernen","Remove"));
            clearDegraded->setToolTip(ui::tr("Nur die Auswahl vor der Reinigung aufheben. Die Datei bleibt erhalten.","Clear the pre-cleaning selection. The file is kept."));
            two->addWidget(clearDegraded,index,2);
            connect(clearDegraded,&QPushButton::clicked,this,[this,info,hint] {
                if (phase!=Phase::Ready) return;
                degraded.clear();
                info->setText(hint);
                info->setToolTip({});
                changed();
            });
        }
        connect(choose,&QPushButton::clicked,this,[this,info,group,third] {
            if (phase!=Phase::Ready || (third && paired->isChecked())) return;
            phase=Phase::Choosing;
            refresh();
            auto *picker=new QFileDialog(this,third?ui::tr("Referenz vor der Reinigung wählen","Select pre-cleaning reference"):ui::tr("Ausgewertete Läufe wählen","Select analyzed runs"),
                                         {},jsonFilter);
            picker->setFileMode(third?QFileDialog::ExistingFile:QFileDialog::ExistingFiles);
            picker->setAttribute(Qt::WA_DeleteOnClose);
            connect(picker,&QDialog::finished,this,[this,picker,info,group,third](int code) {
                const auto selected=picker->selectedFiles();
                if (code==QDialog::Accepted && !selected.isEmpty() &&
                    (!third || (selected.size()==1 && !paired->isChecked()))) {
                    *group=selected;
                    info->setText(ui::tr("%1 ausgewählt   ·   %2","%1 selected   ·   %2").arg(selected.size()).arg(QFileInfo(selected.first()).fileName()));
                    info->setToolTip(Qt::convertFromPlainText(selected.join('\n')));
                    changed();
                }
                phase=Phase::Ready;
                refresh();
            },Qt::SingleShotConnection);
            picker->open();
        });
    };
    pick(0,ui::tr("Referenz …","Reference …"),ui::tr("Sauberer Zustand. Referenzdatei oder mindestens zwei Ergebnisse wählen.","Clean state. Choose a reference file or at least two results."),&reference);
    pick(1,ui::tr("Aktuell …","Current …"),ui::tr("Einen oder mehrere neue Läufe als JSON auswählen.","Select one or more new runs in JSON format."),&current);
    pick(2,ui::tr("Vor Reinigung …","Before cleaning …"),ui::tr("Optional eine gespeicherte Referenz mit schlechterer Kühlung wählen.","Optionally select a stored reference with poorer cooling."),&degraded);
    paired=new QCheckBox(ui::tr("Geplante Paare mit gemeinsamem Messblock","Planned pairs with a shared measurement block"));
    two->addWidget(paired,3,0,1,3);
    freeze=button(ui::tr("Referenz sichern …","Save reference …"));
    two->addWidget(freeze,4,0);
    two->addWidget(label(ui::tr("Die ausgewählten Referenzläufe als eigene Version mit Begründung sichern.","Save selected reference runs as a separate version with a rationale.")),4,1,1,2);
    connect(freeze,&QPushButton::clicked,this,&BenchmarkDialog::saveReference);
    connect(paired,&QCheckBox::toggled,this,&BenchmarkDialog::changed);
    two->setColumnStretch(1,1);
    tabs->addTab(groups,ui::tr("Läufe vergleichen","Compare runs"));

    status=label({},"notice");
    layout->addWidget(status);
    report=new QTextBrowser;
    report->setOpenLinks(false);
    report->setStyleSheet("QTextBrowser {background:#182c39;border:1px solid #28434f;border-radius:10px;padding:12px;}");
    layout->addWidget(report,1);
    auto *actions=new QHBoxLayout;
    run=button(ui::tr("Auswerten","Analyze"));
    run->setObjectName("record");
    save=button(ui::tr("Ergebnis speichern …","Save result …"));
    auto *close=button(ui::tr("Schließen","Close"));
    actions->addWidget(run);
    actions->addWidget(save);
    actions->addStretch();
    actions->addWidget(close);
    layout->addLayout(actions);
    connect(run,&QPushButton::clicked,this,&BenchmarkDialog::launch);
    connect(save,&QPushButton::clicked,this,&BenchmarkDialog::saveJson);
    connect(close,&QPushButton::clicked,this,&QDialog::reject);
    connect(tabs,&QTabWidget::currentChanged,this,&BenchmarkDialog::changed);
    connect(&watcher,&QFutureWatcher<QJsonObject>::finished,this,&BenchmarkDialog::finish);
    changed();
}

void BenchmarkDialog::changed() {
    // Programmatic tab changes can arrive even when the controls are disabled.
    if (phase==Phase::Evaluating) phase=Phase::Superseded;
    result={};
    status->setText(tabs->currentIndex()==0?ui::tr("Ein Lauf pro Lastpunkt","One run per operating point"):ui::tr("Vergleich auf Laufebene","Comparison by run"));
    report->setPlainText(tabs->currentIndex()==0 ?
        ui::tr("Für einen Funktionstest die ersten neun Sekunden ab dem ersten Messpunkt auswerten. Für einen Referenzlauf ein zum tatsächlichen Lastverlauf passendes Protokoll laden.","For a trial, analyze the first nine seconds of readings. For a reference run, load a protocol matching the actual workload.") :
        ui::tr("Nur vollständige, vergleichbare Ergebnisse aus getrennten Sitzungen und Messblöcken verwenden. Ein Einzellauf erhält einen Vorhersagebereich, zwei Gruppen ein Intervall für die Differenz.","Use complete, comparable results from separate sessions and measurement blocks. A single run has a prediction interval. Two groups have an interval for the difference."));
    refresh();
}
void BenchmarkDialog::refresh() {
    const bool single=tabs->currentIndex()==0;
    const bool pending=phase!=Phase::Ready;
    tabs->setEnabled(!pending);
    paired->setEnabled(degraded.isEmpty());
    chooseDegraded->setEnabled(!paired->isChecked());
    clearDegraded->setEnabled(!degraded.isEmpty());
    run->setText(single?ui::tr("Auswerten","Analyze"):ui::tr("Vergleichen","Compare"));
    const bool comparable=!reference.isEmpty() && !current.isEmpty() && (degraded.isEmpty() || !paired->isChecked());
    run->setEnabled(!pending && (single?!capture.isEmpty():comparable));
    freeze->setEnabled(!pending && reference.size()>=benchmark_limits::minReferenceRuns);
    save->setEnabled(!pending && (result.value("ok")==true || result.contains("benchmark_schema")));
}
void BenchmarkDialog::launch() {
    if (phase!=Phase::Ready || !run->isEnabled()) return;
    phase=Phase::Evaluating;
    result={};
    const bool single=tabs->currentIndex()==0;
    const auto pairedRuns=paired->isChecked();
    refresh();
    status->setText(ui::tr("Auswertung läuft …","Analyzing …"));
    report->clear();
    if (single) watcher.setFuture(QtConcurrent::run(evaluate,capture,protocol));
    else watcher.setFuture(QtConcurrent::run(compareFiles,reference,current,pairedRuns,degraded.value(0)));
}
void BenchmarkDialog::saveReference() {
    if (phase!=Phase::Ready || !freeze->isEnabled()) return;
    phase=Phase::Saving;
    refresh();
    auto *dialog=new QInputDialog(this);
    dialog->setWindowTitle(ui::tr("Referenz dokumentieren","Document reference"));
    dialog->setLabelText(ui::tr("Aufbau und Grund für die Wahl dieser Läufe","Setup and rationale for selecting these runs"));
    dialog->setOption(QInputDialog::UsePlainTextEditForTextInput);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog,&QDialog::finished,this,[this,dialog](int code){
        const auto reason=dialog->textValue().trimmed();
        if (code==QDialog::Accepted && !reason.isEmpty()) return chooseDestination(reason);
        phase=Phase::Ready;
        refresh();
    },Qt::SingleShotConnection);
    dialog->open();
}
void BenchmarkDialog::saveJson() {
    if (phase!=Phase::Ready || !save->isEnabled()) return;
    phase=Phase::Saving;
    const auto snapshot=result;
    refresh();
    chooseDestination({},snapshot);
}
void BenchmarkDialog::chooseDestination(const QString &referenceReason, const QJsonObject &snapshot) {
    const bool isResult=referenceReason.isEmpty();
    const auto base=isResult ?
        QDir::homePath()+QDateTime::currentDateTime().toString("'/Kuehlung_'yyyyMMdd_HHmmss'.json'") : QString();
    auto *picker=new QFileDialog(this,isResult?ui::tr("Neue Ergebnisdatei anlegen","Create new result file"):ui::tr("Neue Referenzdatei","New reference file"),base,jsonFilter);
    picker->setAcceptMode(QFileDialog::AcceptSave);
    picker->setOption(QFileDialog::DontConfirmOverwrite);
    picker->setAttribute(Qt::WA_DeleteOnClose);
    connect(picker,&QDialog::finished,this,[this,picker,referenceReason,isResult,snapshot](int code){
        auto path=picker->selectedFiles().value(0);
        if (code!=QDialog::Accepted || path.isEmpty()) {
            phase=Phase::Ready;
            refresh();
            return;
        }
        if (!path.endsWith(".json",Qt::CaseInsensitive)) path+=".json";
        if (isResult) {
            status->setText(ui::tr("Ergebnis wird gespeichert …","Saving result …"));
            watcher.setFuture(QtConcurrent::run(publish,path,snapshot));
        } else {
            status->setText(ui::tr("Referenz wird geprüft …","Checking reference …"));
            watcher.setFuture(QtConcurrent::run(referenceCommand,QStringList{path,referenceReason}+reference));
        }
    },Qt::SingleShotConnection);
    picker->open();
}
void BenchmarkDialog::finish() {
    const auto output=watcher.result();
    if (phase==Phase::Evaluating) {
        result=output;
        report->setHtml(benchmarkReport(result));
    }
    if (phase!=Phase::Superseded) status->setText(benchmarkMessage(output["message"].toString()));
    phase=Phase::Ready;
    refresh();
}
void BenchmarkDialog::done(int code) {
    if (phase!=Phase::Ready) {
        status->setText(ui::tr("Bitte den laufenden Auftrag abwarten.","Wait for the current operation to finish."));
        return;
    }
    QDialog::done(code);
}
} // namespace ktc
