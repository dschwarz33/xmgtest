#include "profilecompare.hpp"
#include "appprofiles.hpp"
#include "energyobserver.hpp"
#include "energypolicy.hpp"
#include "energy_limits.h"
#include "gpuwork.hpp"
#include "quality.hpp"
#include "runner.hpp"
#include "sampleclock.hpp"
#include "telemetry.hpp"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QStandardPaths>
#include <QUuid>
#include <thread>

namespace ktc::comparison {
namespace {
QJsonObject failure(const QString &message) {
    return {{"ok",false},{"phase","Aborted"},{"message",message}};
}

QString fingerprint(const tuned::Snapshot &config) {
    QJsonObject inputs;
    for (const auto *side:{"performance","balanced"}) {
        const auto profile=config.ac.value(side);
        const auto options=config.effective.value(profile);
        QJsonObject effective;
        for (auto it=options.begin();it!=options.end();++it) effective[it.key()]=it.value();
        inputs[side]=QJsonObject{{"name",profile},{"options",effective},
            {"lineage",QJsonArray::fromStringList(config.lineage.value(profile))}};
    }
    return QString::fromLatin1(QCryptographicHash::hash(QJsonDocument(inputs).toJson(QJsonDocument::Compact),
                                                        QCryptographicHash::Sha256).toHex());
}

bool choices(const Plan &p) {
    return !p.a.isEmpty() && !p.b.isEmpty() && p.a!=p.b && p.owner.startsWith(':') && p.tunedOwner.startsWith(':');
}
bool current(const Plan &p,const QJsonObject &snapshot,bool a) {
    const auto e=snapshot["energy"].toObject();
    return e["owner"]==p.owner && e["tuned_owner"]==p.tunedOwner && e["active"]==(a?"performance":"balanced") &&
           e["expected_tuned"]==(a?p.a:p.b) && e["tuned"]==e["expected_tuned"] && (e["verification"]=="partial" || e["verification"]=="verified") &&
           e["holds"].isArray() && e["holds"].toArray().size()==int(a) &&
           snapshot["ac_online"]==true && usablePolicies(snapshot["cpu_policy"].toObject());
}

bool slept(qint64 offset) {
    using namespace std::chrono;
    const auto sinceBoot=sample_clock::bootMs();
    const auto mono=sample_clock::millis(monotonicUs());
    return sinceBoot<0 || mono<0 || std::abs(sinceBoot-mono-offset)>sleepTolerance.count();
}
}

Preview inspect() {
    Preview preview;
    const auto config=tuned::inspect();
    const auto snapshot=energy::captureBefore();
    auto &p=preview.plan;
    p.a=config.ac.value("performance");
    p.b=config.ac.value("balanced");
    p.config=fingerprint(config);
    p.owner=snapshot.value("energy").toObject()["owner"].toString();
    p.tunedOwner=snapshot.value("energy").toObject()["tuned_owner"].toString();
    preview.description=config.comparison;
    if (!choices(p) || !config.effective.contains(p.a) || !config.effective.contains(p.b))
        preview.error="Zwei verschiedene, lokal zugeordnete Profile und ein erreichbarer Dienst sind erforderlich.";
    else if (!current(p,snapshot,false))
        preview.error="Der Start erfordert Netzbetrieb, freie Profilsteuerung und bestätigtes Ausgeglichen unter Energie.";
    return preview;
}

QJsonObject sequence(const Plan &p,const Operations &op,const std::atomic_bool &stop,
                     const std::function<void()> &seal) {
    if (!choices(p) || (p.pairs!=standardPairs && p.pairs!=smokePairs)) {
        if (seal) seal();
        return failure("Ungültige oder identische Profile.");
    }
    QJsonArray attempts;
    QList<QJsonObject> runs;
    QString error;
    for (int index=0;index<p.pairs*sides && error.isEmpty() && !stop;++index) {
        const int pair=index/sides;
        const bool a=(index%sides)==(pair%sides);
        const auto before=op.read();
        const auto leg=QString::number(pair+1)+(a?"A":"B");
        QJsonObject record{{"leg",leg},{"before",before},{"target",a?p.a:p.b},
                           {"id",QUuid::createUuid().toString(QUuid::WithoutBraces)}};
        if (!current(p,before,false)) error="Ausgangszustand geändert oder nicht bestätigt.";
        if (error.isEmpty() && !stop) {
            // Even a failed or cancelled acquisition can have reached the
            // service. Never start the next leg until cleanup and readback.
            try {
                error=op.enter(a);
                if (error.isEmpty() && !stop) {
                    const auto confirmed=op.read();
                    record["confirmed"]=confirmed;
                    if (!current(p,confirmed,a)) error="Aktives Profil nicht bestätigt.";
                }
                if (error.isEmpty() && !stop) {
                    const auto result=op.trial(a,index);
                    record["run"]=result;
                    if (result["ok"]!=true || result["tuned"]!=(a?p.a:p.b))
                        error=result["message"].toString("Messung unvollständig oder Profil falsch.");
                    else runs.push_back(result);
                }
            } catch (...) {
                error="Interner Fehler beim Profilvergleich.";
            }
            const auto released=op.returnToBaseline();
            const auto after=op.read();
            record["after"]=after;
            const bool returned=released.isEmpty() && current(p,after,false);
            record["returned"]=returned;
            if (!returned)
                error=(error+" Rückgabe nicht bestätigt. "+released+" Aktueller Zustand siehe Energie.").trimmed();
        }
        attempts.append(record);
    }
    if (seal) seal();
    if (stop && error.isEmpty()) error="Profilvergleich abgebrochen.";
    auto report=error.isEmpty()?statistics(runs,p.a,p.b):failure(error);
    report["phase"]=report["ok"]==true?"Complete":"Aborted";
    report["attempts"]=attempts;
    report["complete_runs"]=runs.size();
    report["workload"]=p.workload;
    report["config_sha256"]=p.config;
    return report;
}

QJsonObject run(const Plan &p,const QString &folder,const std::atomic_bool &stop,
                const Progress &progress,const std::function<void()> &seal) {
    if (stop || !choices(p) || p.setup.trimmed().isEmpty() || p.setup.size()>setupChars ||
        (p.workload!="cpu" && p.workload!="gpu" && p.workload!="combined") ||
        (p.workload!="cpu" && !GpuWork::built()))
        return failure("Vergleichsauftrag fehlt oder wird nicht unterstützt.");
    const auto runtime=QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (runtime.isEmpty()) return failure("Sitzungsverzeichnis fehlt.");
    auto gate=std::make_shared<QLockFile>(runtime+"/ktc-cooling.lock");
    gate->setStaleLockTime(0);
    if (!gate->tryLock(0)) return failure("Messlauf oder Steuerung bereits aktiv.");
    if (folder.isEmpty() || !QDir().mkdir(folder,QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner))
        return failure("Einen neuen Ordner für die Profilpaare wählen.");
    const QDir target(folder);
    const auto series=QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto offset=sample_clock::bootMs()-sample_clock::millis(monotonicUs());
    std::shared_ptr<apps::Lease> lease;
    const auto verify=[&](bool a,bool cleanup) -> QString {
        const auto end=sample_clock::bootMs()+std::chrono::duration_cast<std::chrono::milliseconds>(energy::settleTime).count();
        bool matched=false;
        do {
            if ((!cleanup && stop) || slept(offset)) return "Vergleich unterbrochen.";
            const auto snapshot=energy::captureBefore();
            const auto provider=snapshot.value("energy").toObject();
            if (provider["owner"]!=p.owner || provider["tuned_owner"]!=p.tunedOwner || snapshot.value("ac_online")!=true)
                return "Dienst oder Netzversorgung gewechselt.";
            // TuneD may publish the new name before its worker finishes.
            // Require consecutive matching reads one settle step apart.
            const bool ready=current(p,snapshot,a) && (!a || apps::ownHold(provider,lease));
            if (ready && matched && sample_clock::bootMs()<end)
                return apps::checkComparison(p.owner,lease);
            matched=ready;
            std::this_thread::sleep_for(energy::settleStep);
        } while (sample_clock::bootMs()<end);
        return "Profil, TuneD oder Einstellungen nicht rechtzeitig bestätigt.";
    };
    Operations op;
    op.read=energy::captureBefore;
    op.enter=[&](bool a) -> QString {
        if (p.config!=fingerprint(tuned::inspect())) return "TuneD-Konfiguration wurde geändert.";
        if (stop || slept(offset) || !runner::mainsOnline()) return "Vergleich unterbrochen.";
        if (a) {
            auto hold=apps::acquireForComparison(p.owner,gate,stop);
            lease=std::move(hold.lease);
            if (!lease) return hold.error.isEmpty()?QString("Anforderung abgelehnt."):hold.error;
        }
        return verify(a,false);
    };
    op.trial=[&](bool a,int index) -> QJsonObject {
        const auto name=QString::number(index/sides+1)+(a?"A":"B");
        const auto location=target.filePath(name);
        const auto publish=[&](QJsonObject event) {
            if (!progress) return;
            event["leg"]=name+" · "+(a?p.a:p.b);
            progress(event);
        };
        const auto validate=[&](const QJsonObject &sample) -> QString {
            const auto provider=sample["energy"].toObject();
            if (sample["cpu_policy"].toObject()["state"]!="valid" || slept(offset) || !current(p,sample,a) || (a && !apps::ownHold(provider,lease)) ||
                sample["profile"]!=provider["active"] || !quality::usable(sample,"profile"))
                return "Profil, Netzbetrieb oder eigene Anforderung nicht mehr bestätigt.";
            const auto age=provider["age_ms"].toInteger(-1);
            if (age<0 || age>std::chrono::duration_cast<std::chrono::milliseconds>(maxProfileAge).count())
                return "Profilbestätigung veraltet.";
            for (const auto &event:sample["events"].toArray())
                if (event.toObject()["kind"]=="energy_changed" ||
                    (event.toObject()["kind"]=="overflow" && event.toObject()["source"]=="PowerProfiles"))
                    return "Profilwechsel während des Vergleichs.";
            if ((p.workload!="gpu" && sample["elapsed_ms"].toInteger()>0 && !quality::usable(sample,"cpu_w")) ||
                (p.workload!="cpu" && !quality::usable(sample,"gpu_w")))
                return "Pflichtwert für die Leistung fehlt.";
            return {};
        };
        const runner::Trial trial{gate,validate,p.setup,series};
        Samples rows;
        const auto result=runner::runControlled({"--output",location,"--workload",p.workload,"--apply"},
                                               stop,publish,[]{},&rows,&trial);
        if (result["ok"]!=true || result["phase"]!="Complete" || rows.empty()) return failure(result["message"].toString("Keine vollständige Aufnahme."));
        if (const auto problem=apps::checkComparison(p.owner,lease);!problem.isEmpty()) return failure(problem);
        return extract(rows,rows.front()["host"].toObject(),result["protocol"].toObject(),result["assessment"].toObject());
    };
    op.returnToBaseline=[&]() -> QString {
        if (lease) {
            const auto release=apps::release(std::move(lease));
            if (!release.error.isEmpty()) return release.error;
        }
        return verify(false,true);
    };
    auto report=sequence(p,op,stop,seal);
    report["comparison_id"]=series;
    report["folder"]=target.absolutePath();
    QFile summary(target.filePath("comparison.json"));
    const auto bytes=QJsonDocument(report).toJson(QJsonDocument::Indented);
    if (!summary.open(QIODevice::WriteOnly|QIODevice::NewOnly) || summary.write(bytes)!=bytes.size() || !summary.flush())
        report["message"]=report.value("message").toString()+" Ergebnisdatei konnte nicht vollständig geschrieben werden.";
    return report;
}
}
