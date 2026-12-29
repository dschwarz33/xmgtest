#include "telemetry.hpp"
#include "boardprobe.hpp"
#include "quality.hpp"
#include "../driver/xne16a25.h"
#include "profiles.hpp"
#include "energyobserver.hpp"
#include "energypolicy.hpp"
#include "journal.hpp"
#include "limits.hpp"
#include "resources.hpp"
#include "sampleclock.hpp"
#include "sensorlimits.h"
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QSysInfo>
#include <QUuid>
#include <time.h>
#include <algorithm>
#include <utility>

namespace ktc {
namespace {
constexpr auto normalProbeUs=2*usPerSecond;
constexpr auto backgroundProbeUs=5*usPerSecond;

constexpr double warmCpuC=90.0; // Informational thresholds, never used by the controller.
constexpr double warmGpuC=85.0;
qint64 micros(clockid_t id) {
    timespec t{};
    if (::clock_gettime(id,&t)!=0) return 0;
    return t.tv_sec*usPerSecond+t.tv_nsec/usPerMs;
}
QString fileText(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.read(4096)).trimmed() : QString{};
}
QString keyLine(const QString &path,const QString &field) {
    const auto lines=fileText(path).split('\n');
    for (const auto &line:lines)
        if (line.startsWith(field)) return line.section(':',1).trimmed();
    return {};
}
QString source(const QString &key) {
    if (key.startsWith("gpu_")) return "NVML";
    if (key.startsWith("psi_")) return "proc/pressure/some/avg10";
    if (key=="cpu_pct" || key=="core_pct") return "proc/stat";
    if (key.endsWith("_mib")) return "proc/meminfo";
    if (key.startsWith("battery_") || key=="ac_online" || key=="charge_limit_pct") return "power_supply";
    if (key.startsWith("fans.") || key.startsWith("extra.")) return "hwmon/"+key.section('.',1);
    if (key.startsWith("fan_")) return "ktc_xmg/ABI1";
    if (key=="cpu_mhz") return "CPPC/L3";
    if (key=="core_mhz") return "CPPC";
    if (key=="cpu_c" || key=="ccd1_c" || key=="ccd2_c") return "hwmon/CPU";
    if (key=="cpu_boost" || key=="cpu_epp" || key=="cpu_limit_mhz") return "cpufreq";
    if (key=="profile") return "PowerProfiles";
    return "XPresent";
}
bool valid(const QJsonObject &row,const QString &field) {
    return quality::usable(row,field);
}
}
qint64 monotonicUs() {return micros(CLOCK_MONOTONIC);}
QJsonObject hostInfo() {
    const QString dmi="/sys/class/dmi/id/";
    QString gpu;
    const QDir cards("/proc/driver/nvidia/gpus");
    for (const auto &card:cards.entryList(QDir::Dirs|QDir::NoDotAndDotDot)) {
        gpu=keyLine(cards.filePath(card+"/information"),"Model:");
        if (!gpu.isEmpty()) break;
    }
    return {{"software",KTC_VERSION},{"kernel",QSysInfo::kernelVersion()},
            {"cpu",keyLine("/proc/cpuinfo","model name")},{"gpu",gpu},
            {"nvidia",fileText("/sys/module/nvidia/version")},{"board",fileText(dmi+"board_name")},
            {"sku",fileText(dmi+"product_sku")},{"bios",fileText(dmi+"bios_version")},
            {"ec",fileText(dmi+"ec_firmware_release")},{"fan_driver",fileText("/sys/module/ktc_xmg/version")}};
}

QString expectedUnit(const QString &key) {
    if (key.startsWith("fans.")) return "rpm";
    if (key.startsWith("extra.") || key.endsWith("_c")) return "°C";
    if (key.endsWith("_w")) return "W";
    if (key.endsWith("_mhz")) return "MHz";
    if (key.endsWith("_pct")) return "%";
    if (key=="gpu_thermal" || key=="gpu_power_cap" || key=="gpu_power_brake" || key=="cpu_boost") return "bool";
    if (key=="mango_count") return "count";
    if (key=="mango_peak_ms" || key=="mango_mean_ms") return "ms";
    if (key.endsWith("_mib")) return "MiB";
    if (key=="ac_online") return "bool";
    if (key=="amd_status") return "bitmask";
    if (key=="fps") return "fps";
    if (key=="worst_ms" || key=="no_event_ms") return "ms";
    if (key=="frames" || key=="skipped" || key=="no_event_intervals" || key=="fan_errno") return "count";
    return "text";
}
QJsonObject eventAt(const QJsonObject &s,const QString &kind,const QString &src,const QString &text) {
    return {{"boot_id",s.value("boot_id")},{"mono_us",s.value("mono_us")},{"source",src},
            {"kind",kind},{"message",text}};
}

QJsonArray evidence(const QJsonObject &s) {
    QJsonArray out;
    auto note=[&](QString kind,QString key,QString text) {
        auto evt=eventAt(s,kind,s.value("quality").toObject().value(key).toObject().value("source").toString(),text);
        evt["field"]=key;
        evt["value"]=s.value(key);
        out.append(evt);
    };
    if (valid(s,"gpu_thermal") && s.value("gpu_thermal").toBool())
        note("thermal","gpu_thermal","NVML meldet thermische GPU-Drosselung.");
    if (valid(s,"gpu_power_brake") && s.value("gpu_power_brake").toBool())
        note("external","gpu_power_brake","NVIDIA meldet ein externes Bremssignal. Auslöser offen.");
    if (valid(s,"gpu_power_cap") && s.value("gpu_power_cap").toBool())
        note("power","gpu_power_cap","Die GPU meldet eine aktive Leistungsgrenze.");
    if (valid(s,"amd_status")) {
        const auto flags=amdFlags(static_cast<quint32>(s.value("amd_status").toInteger()));
        for (const auto &flag:flags) {
            if (flag.startsWith("PROCHOT")) note("signal","amd_status","AMD meldet "+flag+". Auslöser offen.");
            else if (flag.startsWith("THM_")) note("thermal","amd_status","AMD meldet eine Temperaturgrenze ("+flag+").");
            else if (flag.startsWith("EDC") || flag.startsWith("TDC")) note("current","amd_status","AMD meldet eine Stromgrenze ("+flag+").");
            else note("power","amd_status","AMD meldet eine Leistungsgrenze ("+flag+").");
        }
    }
    if (valid(s,"cpu_mhz") && s.value("cpu_mhz").toDouble()>0 && s.value("cpu_mhz").toDouble()<lowClockMHz)
        note("low_clock","cpu_mhz","Aktive Kerne unter 1 GHz. Ursache offen.");
    if (valid(s,"cpu_c") && s.value("cpu_c").toDouble()>=warmCpuC)
        note("warm","cpu_c","Hohe CPU-Temperatur (Tctl).");
    if (valid(s,"gpu_c") && s.value("gpu_c").toDouble()>=warmGpuC)
        note("warm","gpu_c","Hohe GPU-Temperatur.");
    return out;
}

struct Telemetry::State {
    QString boot=fileText("/proc/sys/kernel/random/boot_id");
    QString session=QUuid::createUuid().toString(QUuid::WithoutBraces);
    KernelJournal journal{boot};
    Limits limits;
    SystemResources resources;
    ProfilePoll profile;
    energy::Observer energy;
    PolicyHistory policies;
    bool providerSeen=false;
    int missed=0;
    QJsonObject board;
    detail::BoardProbe probe;
    bool owned=false,observing=false,loginCheck=false;
    QString previousProfile,previousControl;
    QJsonValue previousMains;
    QStringList previousNotes;
    qint64 seq=0,profileAt=0,boardAt=0,resumedAt=0;
    sample_clock::Timeline timeline;
    int segment=0;
    bool background=false,reseedResources=false;
    void checkResume(QJsonObject &row,bool ordered);
    qint64 checkPeriod() const {
        // Only steady passive monitoring can use the slower schedule.
        // A handoff, recovery or a failed query keeps the shorter interval.
        if (loginCheck) {
            constexpr auto loginPeriodUs=(curve::maxAgeMs-defaultIntervalMs-defaultIntervalMs/2)*usPerMs;
            static_assert(loginPeriodUs>0);
            return loginPeriodUs;
        }
        if (!background && !observing) return normalProbeUs;
        const auto status=probe.status();
        return status["probed"]==true && status["mode"]=="mainboard" && status["error"]==0
            ? backgroundProbeUs : normalProbeUs;
    }
};

void Telemetry::State::checkResume(QJsonObject &row,bool ordered) {
    // Check after all sources, including the energy observer. A monotonic
    // timestamp alone cannot place a field on either side of a suspend.
    const auto stamp=sample_clock::currentStamp();
    const auto status=timeline.advance(stamp);
    const auto end=row.value("mono_us").toInteger();
    if (ordered && stamp.monoUs>=end && status==sample_clock::Continuity::Continuous) return;
    const bool resumed=status==sample_clock::Continuity::Resume;
    // Unknown timing also breaks counter continuity, but is not evidence
    // for a resume. Keep a usable monotonic endpoint for journal replay.
    const auto now=std::max({stamp.monoUs,end,row.value("begin_us").toInteger()});

    // Keep an explicit boundary in the recording. The next complete reading
    // seeds both system-wide CPU counters and the new Limits segment.
    row["segment"]=++segment;
    row["mono_us"]=now;
    resumedAt=now;
    row["time"]=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    reseedResources=true;
    probe.invalidate();
    owned=false;
    board={};
    boardAt=0;
    profile.invalidate();
    profileAt=0;
    energy.reset();
    previousNotes.clear();
    previousMains={};
    previousControl="unavailable";
    previousProfile.clear();

    auto fields=row.value("quality").toObject();
    for (auto it=fields.begin();it!=fields.end();++it) {
        auto meta=it.value().toObject();
        if (meta["state"]=="valid") meta["state"]="stale";
        meta["age_ms"]=QJsonValue::Null;
        // Order the profile invalidation after any pending pre-suspend reply.
        if (it.key()=="profile") meta["mono_us"]=now;
        it.value()=meta;
        if (!it.key().contains('.')) row[it.key()]=QJsonValue::Null;
    }
    row["quality"]=fields;
    auto sources=row.value("sources").toObject();
    for (auto it=sources.begin();it!=sources.end();++it)
        if (it.key()!="journal" && it.value()=="valid") it.value()="stale";
    sources["clock"]=resumed?"stale":"error";
    row["sources"]=sources;
    row["fan_mode"]="unavailable";
    row["fans"]=QJsonObject{};
    row["extra"]=QJsonObject{};
    for (const auto *key:{"cpu_policy","energy","energy_request","energy_transitions"}) row.remove(key);
    row["diagnoses"]=QJsonArray{};
    // Keep independent kernel messages and loss accounting, never emit
    // a thermal peak or a change inferred from this interrupted reading.
    QJsonArray retained;
    for (const auto &entry:row.value("events").toArray()) {
        const auto event=entry.toObject();
        if (event["source"]=="journal" || event["kind"]=="overflow") retained.append(event);
    }
    retained.append(resumed ? eventAt(row,"resume","clock","Fortsetzung nach Ruhezustand.")
                            : eventAt(row,"clock_error","clock","Zeitbasis unsicher. Messwerte verworfen."));
    row["events"]=retained;
}

Telemetry::Telemetry(bool background):d(std::make_unique<State>()) {
    d->background=background;
}
Telemetry::~Telemetry()=default;
void Telemetry::primeBoard() {
    d->probe.prime();
}
void Telemetry::prefetchStatus() {
    if (!d->observing && !d->owned) d->probe.prefetch(d->checkPeriod(),false);
}
void Telemetry::prefetchBoard(qint64 untilNextUs,bool capabilities,bool rescan) {
    d->observing=true;
    d->probe.prefetch(std::max<qint64>(0,d->checkPeriod()-untilNextUs),true,capabilities,d->owned,rescan);
}
QJsonObject Telemetry::readBoard(QJsonObject &sample,int budgetMs) {
    d->observing=true;
    return d->probe.collect(&sample,budgetMs);
}
QJsonObject Telemetry::boardReaderHealth() const {return d->probe.readerHealth();}
QJsonObject Telemetry::boardStatus() const {
    return d->probe.status();
}
void Telemetry::handoff(const QJsonObject &checked) {
    // START can fail after the EC changed even before the first successful
    // acknowledgement. An older reply must never re-establish ownership.
    d->owned=false;
    d->probe.invalidate(checked.value("probed")==true?checked:QJsonObject{});
}
void Telemetry::primeResources() {
    QJsonObject unused,states;
    d->resources.append(unused,states,false);
    // A standalone status request also needs a real energy interval.
    (void)d->limits.read(d->boot,monotonicUs(),d->segment);
}
void Telemetry::loginProbe(bool checking) {
    // Only the brief login check needs a board reading younger than 1.5 s.
    // Sampling returns the previous result while the next one is in
    // flight. Allow a full tick plus half a tick of scheduling margin.
    d->loginCheck=checking;
}
QString Telemetry::pollProfile(bool refresh) {
    d->energy.start(true);
    if (refresh) {
        d->energy.refresh();
        d->profile.refresh();
    }
    const auto provider=d->energy.current();
    if (!provider.isEmpty()) {
        d->providerSeen=true;
        d->profileAt=provider["mono_us"].toInteger();
        return provider["active"].toString();
    }
    // Legacy services can lack GetAll. Once the richer interface replied,
    // never resurrect a cached profile after owner loss or invalidation.
    if (d->providerSeen || !d->energy.initialized()) {
        d->profileAt=0;
        return {};
    }
    d->profile.poll(monotonicUs());
    d->profileAt=d->profile.sampledUs();
    return d->profile.value();
}
void Telemetry::pollPending() {
    // A long CLI interval can exceed the worker deadline. Drain a finished
    // CHECK between ticks without requesting another transaction.
    d->probe.poll();
    pollProfile();
}
void Telemetry::skippedIntervals(int count) {
    if (count>0) d->missed+=count;
}
QString Telemetry::readProfile(ProfileRead mode) {
    const auto provider=d->energy.readNow();
    if (!provider.isEmpty()) {
        d->profileAt=provider["mono_us"].toInteger();
        d->providerSeen=true;
        return provider["active"].toString();
    }
    if (d->providerSeen) {d->profileAt=0;return {};}
    // Include D-Bus latency, as for ProfilePoll. There is no service timestamp.
    d->profileAt=monotonicUs();
    return currentProfile(mode);
}

void Telemetry::complete(QJsonObject &s,qint64 start,std::optional<curve::Duty> request,
                         std::optional<curve::Duty> confirmed,
                         qint64 requestAtUs,qint64 confirmedAtUs) {
    const auto at=monotonicUs();
    auto policies=s.take("_policies").toObject();
    // Slow sources can still return a cached result on a later tick.
    if (d->resumedAt && policies.value("full_mono_us").toInteger()<=d->resumedAt) policies={};
    auto stamps=s.take("_times").toObject();
    auto states=s.take("_states").toObject();
    const bool reseed=std::exchange(d->reseedResources,false);
    if (reseed) {
        // The CPPC reader has its own clock check before acquisition. A
        // boundary detected later here must also retire that counter base.
        for (const auto *key:{"cpu_mhz","core_mhz"}) {
            if (!s.contains(key)) continue;
            s[key]=QJsonValue::Null;
            states[key]="stale";
        }
    }
    d->resources.append(s,states,reseed,&stamps);
    const auto resourcesAt=monotonicUs();
    const auto jr=d->journal.drain();
    const auto limits=d->limits.read(d->boot,at,d->segment);
    auto quality=limits["quality"].toObject();
    QJsonArray events;
    constexpr qsizetype journalBudget=48*1024;
    qsizetype used=0;
    qint64 lost=jr.value("dropped").toInteger();
    for (const auto &e:jr["events"].toArray()) {
        const auto bytes=QJsonDocument(e.toObject()).toJson(QJsonDocument::Compact).size();
        if (used+bytes>journalBudget) {++lost; continue;}
        events.append(e);
        used+=bytes;
    }
    for (const auto &e:limits["events"].toArray()) events.append(e);

    if (confirmed) {
        if (!d->owned) d->probe.invalidate();
        d->owned=true;
        d->board={{"mode","program"},{"pwm1",confirmed->fan1},{"pwm2",confirmed->fan2},{"error",0}};
        d->boardAt=confirmedAtUs>0?confirmedAtUs:at;
    } else {
        if (d->owned) handoff({});
        if (!d->observing) d->probe.poll();
        d->board=d->probe.status();
        d->boardAt=d->board["mono_us"].toInteger();
        if (!d->boardAt) d->board={{"mode","unavailable"},{"error",QJsonValue::Null}};
    }
    const auto mode=d->board.value("mode").toString();
    s["fan_mode"]=mode;
    s["fan_errno"]=d->board.value("error");
    for (int i:{1,2}) {
        QString n=QString::number(i);
        s["fan_request"+n+"_pct"]=request ? QJsonValue(i==1?request->fan1:request->fan2) : QJsonValue();
        s["fan_readback"+n+"_pct"]=d->board.value("error").toInt(-1)==0 ?
            d->board.value("pwm"+n) : QJsonValue();
    }
    const auto end=monotonicUs();
    const auto probePeriod=d->checkPeriod();
    const auto annotate=[&](const QString &key,const QJsonValue &value) {
        auto stamp=stamps.value(key).toInteger(resourcesAt);
        auto maxAge=ktc::quality::maxAgeMs(key);
        if (key.startsWith("fan_request")) stamp=requestAtUs>0?requestAtUs:at;
        else if (key.startsWith("fan_")) {
            stamp=d->boardAt;
            maxAge=d->owned?curve::maxAgeMs:static_cast<int>(probePeriod/usPerMs)+millisecondsPerSecond;
        }
        if (key=="profile") stamp=d->profileAt;
        const auto age=stamp>0 ? (end-stamp)/usPerMs : -1;
        QString state=value.isNull() || value.isUndefined() ? states.value(key).toString("unavailable") : "valid";
        if ((key=="cpu_c" || key=="ccd1_c" || key=="ccd2_c") && !stamps.contains(key)) state="unsupported";
        if (key=="fan_mode" && mode=="unavailable") state="unavailable";
        if (value.isArray()) {
            const auto vector=value.toArray();
            if (std::none_of(vector.begin(),vector.end(),[](auto item){return item.isDouble();}))
                state="unavailable";
        }
        const int cacheMs=key.startsWith("fans." KTC_DRIVER " ")?KTC_CACHE_MS:0;
        if (state=="valid" && (stamp<=d->resumedAt || stamp>end || age<0 ||
                               age+cacheMs>(cacheMs?curve::maxAgeMs:maxAge))) state="stale";
        QJsonObject q{{"source",source(key)},{"unit",expectedUnit(key)},{"state",state},
                      {"mono_us",stamp>0?QJsonValue(stamp):QJsonValue()},
                      {"age_ms",age>=0?QJsonValue(age):QJsonValue()}};
        if (q.value("source")=="power_supply") q["source"]=d->resources.supplyName(key=="ac_online");
        if (cacheMs) {
            q["cache_ms"]=cacheMs;
            if (d->observing) q["max_age_ms"]=maxAge;
        }
        if (key.startsWith("fan_")) q["max_age_ms"]=maxAge;
        quality.insert(key,q);
    };
    for (auto i=s.constBegin();i!=s.constEnd();++i) {
        if (i.key()=="time" || i.key()=="elapsed_ms") continue;
        if (i.value().isObject()) {
            const auto nested=i.value().toObject();
            for (auto j=nested.constBegin();j!=nested.constEnd();++j) annotate(i.key()+"."+j.key(),j.value());
        } else annotate(i.key(),i.value());
    }
    for (auto it=states.constBegin();it!=states.constEnd();++it)
        if (!quality.contains(it.key())) annotate(it.key(),QJsonValue());
    const auto values=limits.value("values").toObject();
    for (auto i=values.constBegin();i!=values.constEnd();++i) {
        s.insert(i.key(),i.value());
        auto q=quality.value(i.key()).toObject();
        const auto stamp=q.value("mono_us").toInteger(at);
        q["mono_us"]=stamp;
        q["age_ms"]=(end-stamp)/usPerMs;
        if (q["state"]=="valid" && (stamp>end || ktc::quality::expired(i.key(),q))) q["state"]="stale";
        quality[i.key()]=q;
    }
    s["quality"]=quality;
    s["schema"]=telemetrySchema;
    s["boot_id"]=d->boot;
    s["session_id"]=d->session;
    if (d->missed) {
        d->seq+=d->missed;
        s["skipped_intervals"]=d->missed;
    }
    s["seq"]=++d->seq;
    s["segment"]=d->segment;
    s["begin_us"]=start;
    s["mono_us"]=end;
    s["time"]=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    d->policies.append(s,events,policies);
    d->energy.append(s,events,false);
    auto status=limits["status"].toObject();
    status["journal"]=jr.value("status");
    s["sources"]=status;
    s["journal_message"]=jr.value("message");
    s["journal_gaps"]=jr.value("gaps");
    s["journal_rotations"]=jr.value("rotations");
    s["journal_errno"]=jr.value("errno");
    s["journal_dropped"]=lost;
    if (d->missed) {
        events.append(eventAt(s,"overflow","sampler",
            QString("%1 Messtermine ausgelassen.").arg(d->missed)));
        d->missed=0;
    }
    if (lost>0)
        events.append(eventAt(s,"overflow","journal","Kernelmeldungen gingen durch Überlauf verloren."));
    const auto profile=s.value("profile").toString();
    if (d->seq>1 && profile!=d->previousProfile)
        events.append(eventAt(s,"profile","PowerProfiles","Profil geändert oder nicht mehr erreichbar. "+profile));
    if (d->seq>1 && mode!=d->previousControl)
        events.append(eventAt(s,"control","ktc_xmg","Lüfterzuständigkeit geändert. "+mode));
    const auto mains=s.value("ac_online");
    if (valid(s,"ac_online") && d->previousMains.isBool() && d->previousMains!=mains)
        events.append(eventAt(s,"power_supply","power_supply",mains.toBool()?"Netzteil verbunden.":"Netzversorgung unterbrochen."));
    d->previousMains=valid(s,"ac_online") ? mains : QJsonValue();
    d->previousProfile=profile;
    d->previousControl=mode;
    const auto notes=evidence(s);
    QStringList current;
    for (const auto &note:notes) {
        auto message=note.toObject().value("message").toString();
        current.append(message);
        if (!d->previousNotes.contains(message)) events.append(note);
    }
    d->previousNotes=current;
    s["diagnoses"]=notes;
    s["events"]=events;
    d->checkResume(s,start>0 && start<=at && at<=resourcesAt && resourcesAt<=end);
}
}
