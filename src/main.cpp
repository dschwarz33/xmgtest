#include "helperprotocol.hpp"
#include "readchannel.hpp"
#include "sensors.hpp"
#include "autostart.hpp"
#include "session.hpp"
#include "console.hpp"
#include "net_feed.hpp"
#include "frames.hpp"
#include "stutter.hpp"
#include "runner.hpp"
#include "reference.hpp"
#include "oasis.hpp"
#include "fans.hpp"
#include "fanrun.hpp"
#include "profiles.hpp"
#include "records.hpp"
#include "present.hpp"
#include <QCoreApplication>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLockFile>
#include <QStandardPaths>
#include <QSet>
#include <QTextStream>
#include <atomic>
#include <chrono>
#include <csignal>
#include <optional>
#include <thread>
#include <utility>
#include <sys/stat.h>

namespace {
using namespace ktc;
using namespace std::chrono;
constexpr int exitFailure = 1;
constexpr int exitUsage = 2;
constexpr int defaultSeconds = 30;
constexpr int primingMs = 200;
constexpr auto maxSleep = 100ms;
std::atomic_bool stopped{false};
static_assert(std::atomic_bool::is_always_lock_free);
void requestStop(int) noexcept { stopped.store(true, std::memory_order_relaxed); }

const QString help=QStringLiteral(R"(XMG Thermik  |  ktc
  status
  measure [--seconds 30] [--interval-ms 500] [--output DATEI.csv|DATEI.jsonl] [--poe2]
  watch [--service|--output NEUER_ORDNER [--on-low-clock] [--on-stutter]] [--seconds 300] [--poe2] [--hud]
      --on-stutter benötigt --poe2 und --output
  console [help|status|read|watch SEKUNDEN [--stream]|shell]
  console health|self|selftest|limits|cooling|trace|history SEKUNDEN [--summary]|events [SEKUNDEN]
      Seiten, Aufnahmen und Vorfälle mit ktc console help
  session status|snapshot|retry
  frames AUFNAHME MANGOHUD.csv --offset-ms N [--output NEUER_ORDNER]
  run --workload simulate|observe|cpu|gpu|combined --output NEUER_ORDNER
      [--protocol DATEI.json] [--intake-c GRAD] [--poe2 nur bei observe] [--apply nur bei cpu, gpu oder combined]
  run --workload steps --apply --output NEUER_ORDNER [--intake-c GRAD]   fester Stufentest
  mark [VORLAUF_S NACHLAUF_S]          Vorfall im laufenden Empfänger
  replay AUFNAHME                      JSONL oder Vorfallordner
  benchmark AUFNAHME PROTOKOLL.json    nur auswerten
  compare VERGLEICH.json
  reference NEU.json BEGRÜNDUNG LAUF1.json LAUF2.json [...]
  compare --reference REFERENZ.json [--degraded VOR_REINIGUNG.json] LAUF.json [...]
  autostart status
  autostart on|off --apply            bei Anmeldung minimiert starten
  profile status
  profile set balanced|performance|power-saver [--from AUSGANGSPROFIL] --apply
  fans status
  fans control                         Sensoren und Rückmeldung prüfen
  fans test --apply                    5 s hohe Kühlung, dann Mainboard
  fans run --seconds 60 --apply        gespeicherte Kurve oder Gaming, dann Mainboard
  fans set cool --from balanced --apply   /   fans set balanced --from cool --apply
  oasis saved
  oasis scan [Sekunden]
  oasis remember TOKEN [--connect] --apply
  oasis connect saved:ID [--discover] --apply
  oasis status saved:ID
  oasis watch saved:ID
  oasis led saved:ID static|breathe|colorful|breathe-color|off R G B --dry-run|--apply
  oasis curve saved:ID LÜFTER_PROZENT PUMPE_PROZENT BOOTTIME_MS --apply
  oasis forget saved:ID --apply
  oasis set saved:ID LÜFTER_PROZENT PUMPE_PROZENT --dry-run|--apply
Alle Befehle liefern JSON. Im Dienstmodus speichert ktc mark in einem privaten Ordner. Strg+C beendet die Messung.
OASIS nur betriebsbereit und nach der Herstelleranleitung verwenden.)");

QJsonObject fail(const QString &reason) {return {{"ok",false},{"message",reason}};}
QJsonObject badArgs(const QString &reason) {
    return {{"ok",false},{"message",reason},{"reason","usage"}};
}

QJsonObject status() {
    Telemetry collector;
    collector.primeBoard();
    Sensors sensors;
    collector.primeResources();
    (void)sensors.read();
    auto fanState = fans({"status"});
    const auto profile=collector.readProfile(ProfileRead::Standard);
    std::this_thread::sleep_for(milliseconds(primingMs));
    const auto begin=monotonicUs();
    sensors.refreshPolicies();
    auto snapshot = makeSample(sensors.read(),profile,0);
    collector.complete(snapshot,begin);
    snapshot["host"]=hostInfo();
    return {{"ok",true},{"message","Sensoren abgefragt."},{"sample",snapshot},{"cooling",fanState}};
}
struct MeasureOptions {
    int seconds=defaultSeconds;
    int interval=defaultIntervalMs;
    QString path;
    bool poe=false;
};
std::optional<MeasureOptions> options(QStringList args) {
    MeasureOptions op;
    QSet<QString> seen;
    while (!args.isEmpty()) {
        const auto key=args.takeFirst();
        if (seen.contains(key)) return {};
        seen.insert(key);
        if (key=="--poe2") {op.poe=true;continue;}
        if (args.isEmpty()) return {};
        const auto value=args.takeFirst();
        if (key=="--seconds") op.seconds=value.toInt();
        else if (key=="--interval-ms") op.interval=value.toInt();
        else if (key=="--output") {
            const auto suffix=QFileInfo(value).suffix().toLower();
            if (suffix!="csv" && suffix!="jsonl") return {};
            op.path=value;
        } else return {};
    }
    if (op.seconds<1 || op.seconds>maxSeconds || op.interval<minIntervalMs ||
        op.interval>maxIntervalMs || op.interval>op.seconds*millisecondsPerSecond ||
        (op.seconds*millisecondsPerSecond)%op.interval!=0) return {};
    return op;
}

QJsonObject measure(const QStringList &args) {
    const auto opt=options(args);
    if (!opt) return badArgs("Messung: 1 bis 3600 s, Intervall 200 bis 5000 ms muss die Dauer restlos teilen. Siehe ktc help.");
    if (!opt->path.isEmpty() && (QFileInfo::exists(opt->path) || QFileInfo(opt->path).isSymLink()))
        return fail("Ziel existiert bereits. Andere Datei wählen.");
    std::signal(SIGINT, requestStop);
    std::signal(SIGTERM, requestStop);
    const auto period=milliseconds(opt->interval);
    // For sparse sampling, allow separate windows for RPM and CHECK.
    // Both fit inside the RPM freshness window even with the driver cache.
    constexpr auto rpmLead=milliseconds(Telemetry::leadMs);
    constexpr auto checkLead=milliseconds(Telemetry::leadMs);
    const auto boardLead=opt->interval>defaultIntervalMs ? rpmLead+checkLead : rpmLead;
    const auto duration=seconds(opt->seconds);
    netdiag::Feed network;
    PackedSamples output;
    SampleStatistics statistics;
    StutterDetector gameplay;
    QJsonObject last;
    int count=0;
    bool limited=false;
    Telemetry collector;
    collector.pollProfile();
    collector.primeBoard();
    Sensors sensors(period,Sensors::Mode::Observe);
    const auto meta=hostInfo();
    collector.primeResources();
    (void)sensors.read();
    std::optional<Present> present;
    if (opt->poe) {
        present.emplace();
        QJsonObject init;
        present->append(init);
    }
    using Clock=steady_clock;
    const auto start=Clock::now();
    const auto end=start+duration;
    int missed=0;
    int pendingSkips=0;
    for (auto next=start+period;next<=end && !stopped;next+=period) {
        bool prefetch=true;
        while (!stopped && Clock::now()<next) {
            const auto now=Clock::now();
            collector.pollPending();
            sensors.prefetch(duration_cast<milliseconds>(next-now));
            if (prefetch && next-now<=boardLead) {
                collector.prefetchBoard(duration_cast<microseconds>(next-now).count());
                prefetch=false;
            }
            std::this_thread::sleep_until(std::min(prefetch?next-boardLead:next,now+maxSleep));
        }
        if (stopped) break;
        const auto now=Clock::now();
        // Count elapsed deadlines before publishing the next row, including
        // delays during sleep. Never bridge the gap in frame or clock analysis.
        while (next+period<=end && next+period<=now) {
            next+=period;
            ++pendingSkips;
        }
        missed+=pendingSkips;
        collector.skippedIntervals(pendingSkips);
        pendingSkips=0;
        const auto begin=monotonicUs();
        const auto profile=collector.pollProfile();
        if (!count || next+period>end) sensors.refreshPolicies();
        auto values=makeSample(sensors.read(),profile,duration_cast<milliseconds>(now-start).count());
        collector.readBoard(values);
        if (present) present->append(values);
        collector.complete(values,begin);
        network.append(values);
        if (!count) values["host"]=meta;
        if (!opt->path.isEmpty() && !output.append(values)) {
            limited=true;
            break;
        }
        statistics.push(values);
        if (opt->poe) (void)gameplay.push(values);
        last=std::move(values);
        ++count;
        const auto done=Clock::now();
        while (next+period<=end && next+period<=done) {
            next+=period;
            ++pendingSkips;
        }
    }
    missed+=pendingSkips;
    if (!count) return fail(limited?"Messpunkt zu groß für die Aufnahme.":"Keine vollständige Messung.");
    const auto stats=std::move(statistics).finish();
    QJsonObject response{{"ok",!limited},{"message",limited ?
        "Aufnahmegrenze erreicht. Nur die bisherigen Messpunkte wurden erfasst." : "Messung beendet."},
        {"samples",count},{"elapsed_ms",last.value("elapsed_ms")},{"missed",missed},
        {"interrupted",limited || stopped.load()},{"summary",stats},{"last",last}};
    if (limited) response["recording_limited"]=true;
    if (opt->poe) response["gameplay"]=gameplay.summary();
    if (opt->poe && !stats.contains("fps"))
        response["notice"]="Keine XPresent-Bilddaten. PoE 2 muss über XWayland im Vordergrund laufen.";
    if (!opt->path.isEmpty()) {
        QString error;
        if (output.save(opt->path,error)) response["file"]=QFileInfo(opt->path).absoluteFilePath();
        else {response["ok"]=false;response["message"]=error;}
    }
    return response;
}
QJsonObject dispatch(const QString &command,const QStringList &args) {
    if (command=="console") return console::command(args,stopped);
    if (command=="status" && args.isEmpty()) return status();
    if (command=="measure") return measure(args);
    if (command=="mark") return markCommand(args);
    if (command=="reference") return referenceCommand(args);
    if (command=="session") return sessionCommand(args);
    if (command=="frames") {
        bool ok=false;
        const auto offset=args.value(3).toLongLong(&ok);
        if (!ok || args.value(2)!="--offset-ms" ||
            (args.size()!=4 && !(args.size()==6 && args[4]=="--output" && !args[5].isEmpty())))
            return badArgs("ktc frames AUFNAHME CSV --offset-ms N [--output NEUER_ORDNER]");
        return importFrames(args[0],args[1],offset,args.value(5));
    }
    if (command=="run" || command=="watch") {
        std::signal(SIGINT,requestStop);
        std::signal(SIGTERM,requestStop);
        if (command=="watch") return watchCommand(args,stopped);
        if (!args.contains("steps")) return runBenchmark(args,stopped);
        // Progress is separate from the single machine-readable result on stdout.
        int previous=-1;
        qint64 next=0;
        return runBenchmark(args,stopped,[&](const QJsonObject &update) {
            const auto sample=update["sample"].toObject();
            const int stage=sample["step"].toInt();
            const auto elapsed=update["elapsed_ms"].toInteger();
            constexpr qint64 reportMs=15*millisecondsPerSecond;
            if (stage==previous && elapsed<next) return;
            next=elapsed+reportMs;
            previous=stage;
            QJsonObject note{{"phase",update["phase"]},{"elapsed_ms",elapsed}};
            for (const auto *key:{"step","duty_pct","cpu_mhz","cpu_limit_mhz","cpu_c","cpu_w","gpu_c",
                                  "gpu_w","gpu_pct","amd_status","gpu_power_cap","fans"})
                if (sample.contains(key)) note[key]=sample[key];
            QTextStream(stderr)<<QJsonDocument(note).toJson(QJsonDocument::Compact)<<Qt::endl;
        });
    }
    if (command=="replay" || command=="benchmark" || command=="compare") return analyze(command,args);
    if (command=="autostart") {
        if (args==QStringList{"status"}) return autostart();
        if (args==QStringList{"on","--apply"}) return autostart(true);
        if (args==QStringList{"off","--apply"}) return autostart(false);
        return badArgs("ktc autostart status oder ktc autostart on|off --apply");
    }
    if (command=="oasis") return oasis(args);
    if (command=="profile" || command=="fans") {
        const bool run=command=="fans" && (args.value(0)=="run" || args.value(0)=="test");
        const bool write = run || args.value(0)=="set";
        QLockFile gate(QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation)+"/ktc-cooling.lock");
        gate.setStaleLockTime(0);
        if (write && !gate.tryLock(0)) return fail("Andere Profiländerung läuft oder Sperre nicht verfügbar.");
        if (run) {
            std::signal(SIGINT,requestStop);
            std::signal(SIGTERM,requestStop);
            return runFans(args,stopped);
        }
        return command=="profile" ? profiles(args) : fans(args);
    }
    if ((command=="help" || command=="--help" || command=="-h") && args.isEmpty())
        return {{"ok",true},{"message",help}};
    if (command=="--version" && args.isEmpty()) return {{"ok",true},{"message",KTC_VERSION}};
    return badArgs("Ungültiger Befehl. Siehe ktc help.");
}
}
int main(int argc,char **argv) {
    ::umask(S_IRWXG|S_IRWXO);
    if (argc==2 && QByteArrayView(argv[1])==ktc::detail::sensorWorkerArg) return ktc::detail::sensorWorker();
    if (argc==2 && QByteArrayView(argv[1])==ktc::presentWorkerArg) return ktc::presentWorker();
    QCoreApplication app(argc,argv);
    auto args=app.arguments().mid(1);
    const bool guarded=args.value(0)==ktc::helper::request;
    const bool accepted=!guarded || ktc::helper::compatible(args);
    if (guarded && accepted) args.remove(0,ktc::helper::prefixLength);
    const auto command=args.isEmpty()?QString("help"):args.takeFirst();
    if (accepted && command=="console") {
        struct sigaction action{};
        action.sa_handler=requestStop;
        ::sigemptyset(&action.sa_mask);
        if (::sigaction(SIGINT,&action,nullptr) || ::sigaction(SIGTERM,&action,nullptr))
            return exitFailure;
        if (args==QStringList{"shell"}) return ktc::console::shell(stopped);
    }
    auto out=accepted ? dispatch(command,args)
                      : badArgs("API oder Version stimmt nicht überein. Auftrag abgelehnt.");
    const int status=out.value("ok").toBool() ? 0 :
                     out.value("reason")=="usage" ? exitUsage : exitFailure;
    return ktc::console::sendLine(command,std::move(out)) ? status : exitFailure;
}
