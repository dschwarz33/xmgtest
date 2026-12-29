#include "console.hpp"
#include "console_history.hpp"
#include "../driver/xne16a25.h"
#include "quality.hpp"
#include "console_metrics.hpp"
#include "console_protocol.hpp"
#include "sampleclock.hpp"
#include "self_resources.hpp"
#include "session.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <limits>
#include <thread>
#include <unistd.h>

namespace ktc::console {
bool sendLine(const QString &name,QJsonObject data) {
    // A previous stream error can leave a partial line. Never append another
    // reply to that stream or repeat an action to obtain a new reply.
    if (std::ferror(stdout)) return false;
    data["command"]=name;
    data["api"]=apiVersion;
    data["version"]=KTC_VERSION;
    auto bytes=QJsonDocument(data).toJson(QJsonDocument::Compact);
    bytes.append('\n');
    const auto size=static_cast<size_t>(bytes.size());
    return std::fwrite(bytes.constData(),1,size,stdout)==size &&
           std::fflush(stdout)==0 && !std::ferror(stdout);
}
namespace {
using namespace std::chrono;
QJsonObject failure(const QString &message,const QString &reason="unavailable") {
    return {{"ok",false},{"reason",reason},{"message",message}};
}
QJsonObject usage() {
    return failure("Ungültige Eingabe. Siehe ktc console help.","usage");
}
QJsonObject help() {
    return {{"ok",true},{"pages",QJsonArray::fromStringList(pages)},
        {"message",QStringLiteral(
            "ktc console status | read | watch SEKUNDEN [--stream] | shell | help\n"
            "health | self | selftest | limits | cooling | trace\n"
            "history SEKUNDEN [--summary] | events [SEKUNDEN]   (1 bis 300)\n"
            "trace start TOKEN MHZ VORLAUF_S NACHLAUF_S --apply | trace stop TOKEN --apply\n"
            "show SEITE --apply\nrecord start|stop TOKEN --apply\n"
            "mark SITZUNGS_ID VORLAUF_S NACHLAUF_S --apply\nretry VORFALL_ID --apply\n"
            "In der Konsole ohne Präfix eingeben. exit beendet nur die Konsole.\n"
            "Status vor Änderungen prüfen. Die Aufnahme bleibt im RAM. Siehe docs/KONSOLE.md.")}};
}
int integer(const QString &word,int maximum) {
    bool valid=false;
    const auto value=word.toInt(&valid);
    return valid && value>=0 && value<=maximum && word==QString::number(value)?value:-1;
}

qint64 ageOf(const QJsonObject &sample) {
    const auto local=sessionAgeMs(sample,0);
    const auto remote=sample.value("session_age_ms").toInteger(sample.contains("session_age_ms")?-1:0);
    return local<0 || remote<0?-1:std::max(local,remote);
}
QJsonObject state(const QJsonObject &caps,const QJsonObject &sample,qint64 age) {
    const auto version=caps["host"].toObject()["software"].toString();
    QJsonObject result{{"ok",true},{"age_ms",age},{"seq",sample["seq"]},
                       {"peer_version",version},{"same_version",version==KTC_VERSION}};
    for (const auto *key:{"session_id","mode","ready","can_mark","can_retry","trace_active",
                          "writing","pending","unsaved","incident_id","app","saved_count","post_complete"}) {
        result[key]=caps.contains(key)?caps.value(key):QJsonValue();
    }
    if (caps.contains("on_low_clock") && caps.contains("on_stutter"))
        result["trace_active"]=caps["on_low_clock"].toBool() || caps["on_stutter"].toBool();
    return result;
}

QJsonObject watch(const SessionView &view,const QJsonObject &result,int secondsToWatch,bool stream,
                  const std::atomic_bool &stop) {
    const auto start=sample_clock::bootMs();
    if (start<=0) return failure("Zeitbasis fehlt.");
    const auto window=duration_cast<milliseconds>(seconds(secondsToWatch));
    const auto end=start+window.count();
    Statistics stats;
    auto row=view.response["sample"].toObject();
    const auto segment=row.value("segment").toInteger(-1);
    const auto boot=row.value("boot_id").toString();
    qint64 lastSeq=0,lastUs=0,duplicates=0,gaps=0,pauses=0,lastSampleMs=0;
    QString error;
    while (!stop.load(std::memory_order_relaxed)) {
        const auto now=sample_clock::bootMs();
        const auto age=ageOf(row);
        const auto seq=row.value("seq").toInteger(-1);
        const auto stamp=row.value("mono_us").toInteger(-1);
        if (now<start || !sessionFresh(age) || seq<1 || stamp<=0 || segment<0 ||
            row.value("segment").toInteger(-1)!=segment || row.value("boot_id").toString()!=boot ||
            seq<lastSeq || (seq==lastSeq?stamp!=lastUs:stamp<=lastUs)) {
            error="Messreihe unterbrochen oder Messwert veraltet.";
            break;
        }
        if (now>=end) break;
        if (lastSeq==seq) ++duplicates;
        else {
            if (lastSeq) {
                gaps+=seq-lastSeq-1;
                // A stalled producer can resume with consecutive sequence numbers.
                if (stamp-lastUs>limits::gap.count()) ++pauses;
            }
            const auto sample=compact(row,age);
            stats.append(sample);
            lastSeq=seq;
            lastUs=stamp;
            lastSampleMs=now-age;
            if (stream && !sendLine("console",{{"ok",true},{"sample",sample}})) {
                error="Ausgabekanal geschlossen.";
                break;
            }
        }
        const auto next=std::min(end,now+limits::pollPeriod.count());
        auto time=sample_clock::bootMs();
        while (time>=now && time<next && !stop.load(std::memory_order_relaxed)) {
            std::this_thread::sleep_for(std::min(limits::stopPeriod,milliseconds(next-time)));
            time=sample_clock::bootMs();
        }
        if (time<now || time-now>maxIntervalMs) {
            error="Zeitbasis oder Abfrageintervall unterbrochen.";
            break;
        }
        if (time>=end || stop.load(std::memory_order_relaxed)) break;
        const auto answer=snapshotFor(view.target);
        if (answer["ok"]!=true) {
            error=answer["message"].toString("Messsitzung verloren.");
            break;
        }
        row=answer["sample"].toObject();
    }
    if (stop.load(std::memory_order_relaxed)) error="Beobachtung beendet.";
    const auto summary=stats.result();
    const auto elapsed=sample_clock::bootMs()-start;
    if (error.isEmpty() && (elapsed<window.count() || summary["samples"].toInteger()<2))
        error="Keine vollständige Beobachtung mit neuen Messpunkten.";
    if (error.isEmpty() && sample_clock::bootMs()-lastSampleMs>limits::maxTail.count())
        error="Messwerte am Ende der Beobachtung ausgeblieben.";
    // Keep changing GUI state out of the result. It was read before the window.
    QJsonObject out{{"ok",error.isEmpty()},{"complete",error.isEmpty() && !gaps && !pauses},
                    {"summary",summary},{"first_seq",result["seq"]},{"last_seq",lastSeq},
                    {"elapsed_ms",elapsed},{"duplicates",duplicates},{"gaps",gaps},{"long_intervals",pauses}};
    for (const auto *key:{"mode","session_id","peer_version","same_version"}) out[key]=result.value(key);
    if (!error.isEmpty()) {
        out["reason"]="interrupted";
        out["message"]=error;
    }
    return out;
}

QJsonObject traceControl(const SessionTarget &target,const QJsonObject &app,const QStringList &words) {
    const auto current=app["trace"].toObject();
    const bool start=words[1]=="start";
    if (current["token"]!=words[2] || current["active"]!=(!start) || current["available"]!=true)
        return failure("Trace belegt oder geändert. Status prüfen.","rejected");
    const auto value=words.mid(2,words.size()-3).join(',');
    const auto reply=appActionFor(target,start?"trace-start":"trace-stop",value);
    if (reply["ok"]!=true) return reply;
    const auto trace=reply["app"]["trace"].toObject();
    if (trace["active"]!=start || !validToken(trace["token"].toString()) || trace["token"]==words[2] ||
        (start && (trace["below_mhz"]!=words[3].toInt() || trace["before_s"]!=words[4].toInt() ||
                   trace["after_s"]!=words[5].toInt())))
        return failure("Takt-Trace unbestätigt. Status prüfen.","unconfirmed");
    return reply;
}

QJsonObject control(const SessionTarget &target,const QJsonObject &status,const QStringList &words) {
    if (!status["same_version"].toBool()) return failure("Versionen weichen ab. Nur Lesen möglich.","version");
    const auto &op=words.front();
    if (op=="mark") {
        if (words[1]!=target.id || status["can_mark"]!=true || status["trace_active"]==true)
            return failure("Sitzung oder Markierung nicht verfügbar. Aktiven Trace beachten.");
        return consoleMarkFor(target,words[2].toInt(),words[3].toInt());
    }
    if (op=="retry") {
        if (words[1]!=target.incident || status["can_retry"]!=true)
            return failure("Vorfall nicht zur Wiederholung verfügbar.");
        return consoleRetryFor(target);
    }
    const auto app=status["app"].toObject();
    if (status["mode"]!="gui" || app.isEmpty() || app["busy"]!=false)
        return failure("Passende, freie Oberfläche fehlt.");
    if (op=="trace") return traceControl(target,app,words);
    const auto action=op=="show"?op:words[1];
    const auto value=op=="show"?words[1]:words[2];
    const auto before=app["recording"].toObject();
    if (op=="record" && (before["token"]!=value || before["active"]!=(action=="stop") ||
                         (action=="start" && before["unsaved"]!=false)))
        return failure("Aufnahmezustand geändert oder Daten ungesichert. Status prüfen.","rejected");
    const auto reply=appActionFor(target,action,value);
    if (reply["ok"]!=true) return reply;
    const auto updated=reply["app"].toObject();
    const auto after=updated["recording"].toObject();
    const bool confirmed=op=="show"?updated["page"]==value:
        after["active"]==(action=="start") && after["token"]!=value && validToken(after["token"].toString());
    if (!confirmed) return failure("Zielzustand unbestätigt. Status vor weiteren Schritten prüfen.","unconfirmed");
    return reply;
}

// Age a snapshot only once, including lookup-to-reply time for any subsequent
// system query. Unknown and out-of-range ages must never revive stale values.
qint64 deliveredAge(const QJsonValue &value,qint64 elapsed) {
    const auto age=value.toInteger(-1);
    return age>=0 && elapsed>=0 && age<=std::numeric_limits<qint64>::max()-elapsed ? age+elapsed : -1;
}

QJsonObject deliveredSelf(QJsonObject self,qint64 elapsed) {
    const auto age=deliveredAge(self.value("age_ms"),elapsed);
    self["age_ms"]=age>=0?QJsonValue(age):QJsonValue();
    if (!sessionFresh(age)) self["readers"]=QJsonObject{};
    auto quality=self.value("quality").toObject();
    const auto expiry=quality.take("expiry_ms").toArray();
    const auto valid=quality.value("valid").toInt();
    const auto stale=quality.value("stale").toInt();
    if (valid>0 && stale>=0) {
        qint64 retained=0;
        if (sessionFresh(age) && expiry.size()==valid) {
            for (const auto &limit:expiry)
                if (limit.toInteger(-1)>age) ++retained;
        }
        quality["valid"]=retained;
        quality["stale"]=qint64(stale)+valid-retained;
    }
    self["quality"]=quality;

    auto process=self.value("process").toObject();
    const auto processAge=deliveredAge(process.value("age_ms"),elapsed);
    const auto limit=process.value("max_age_ms").toInteger(-1);
    if (processAge<0 || processAge>limit || limit>self_limits::maxAge.count()) {
        auto expired=SelfResources::emptyValues();
        expired["state"]=process.value("state")=="unavailable"?"unavailable":"stale";
        expired["mono_us"]=process.value("mono_us");
        expired["max_age_ms"]=qint64(self_limits::maxAge.count());
        process=expired;
    }
    process["age_ms"]=processAge>=0?QJsonValue(processAge):QJsonValue();
    self["process"]=process;
    return self;
}

QJsonObject monitorStatus(const QString &op) {
    // A brief suspend may fit inside one D-Bus timeout but invalidate process deltas.
    const auto started=sample_clock::currentStamp();
    const auto view=inspectHealth(op=="health"?HealthDetail::System:HealthDetail::Self);
    const auto &response=view.response;
    if (response["ok"]!=true) return response;
    const auto caps=response["capabilities"].toObject();
    if (caps["host"]["software"]!=KTC_VERSION || !caps["self"].isObject())
        return failure("Eigenüberwachung benötigt einen passenden Empfänger.","version");
    const auto finished=sample_clock::currentStamp();
    const auto now=sample_clock::millis(finished.bootUs);
    if (sample_clock::compare(started,finished)!=sample_clock::Continuity::Continuous ||
        view.capabilitiesIssuedMs<=0 || now<view.capabilitiesIssuedMs)
        return failure("Zeitbasis der Eigenüberwachung unterbrochen.");
    const auto elapsed=now-view.capabilitiesIssuedMs;
    const auto self=deliveredSelf(caps["self"].toObject(),elapsed);
    const auto capsAge=deliveredAge(caps["age_ms"],elapsed);
    const bool ready=caps["ready"]==true && sessionFresh(capsAge);
    QJsonObject result{{"ok",true},{"session_id",caps["session_id"]},{"mode",caps["mode"]},
        {"peer_version",KTC_VERSION},{"ready",ready},{"age_ms",capsAge>=0?QJsonValue(capsAge):QJsonValue()},
        {"seq",caps["seq"]},{"self",self}};
    if (op=="health") {
        result["app"]=caps.contains("app")?caps["app"]:QJsonValue();
        if (!ready && caps["app"]["trace"].isObject()) {
            auto app=caps["app"].toObject();
            auto trace=app.value("trace").toObject();
            trace["available"]=false;
            app["trace"]=trace;
            result["app"]=app;
        }
        result["pending"]=caps["pending"];
        result["writing"]=caps["writing"];
        result["trace_active"]=caps.contains("trace_active")?caps["trace_active"].toBool():
            caps["on_low_clock"].toBool() || caps["on_stutter"].toBool();
        const auto row=response.value("sample").toObject();
        const auto age=ageOf(row);
        // The sensor snapshot can advance between the capability and sample calls.
        if (caps["ready"]==true && sessionFresh(age)) {
            result["ready"]=true;
            result["system"]=compact(row,age);
            result["seq"]=row["seq"];
            result["age_ms"]=age;
        } else {
            result["ready"]=false;
            result["system"]=QJsonValue();
        }
    }
    return result;
}

QJsonObject focus(const QString &op,const QJsonObject &sample,qint64 age,QJsonObject state) {
    const auto clean=compact(sample,age);
    if (op=="read") state["sample"]=clean;
    else if (op=="selftest") {
        // Check the existing observations. A missing optional channel cannot prove a device fault.
        QJsonObject checks;
        int valid=0,errors=0;
        for (const auto *key:{"cpu_c","cpu_mhz","cpu_w","gpu_c","gpu_mhz","gpu_w","profile","ac_online",
                              "amd_status","fan_mode","fan_errno","fans." KTC_DRIVER " fan1","fans." KTC_DRIVER " fan2"}) {
            const auto meta=sample["quality"].toObject().value(key).toObject();
            const auto name=meta["state"].toString();
            QString status="unavailable";
            const auto field=QString::fromLatin1(key);
            const auto projected=field.startsWith("fans.")?clean["fans"].toObject().value(field.section('.',1)):clean.value(field);
            if (quality::usable(sample,key,age) && !projected.isNull() && !projected.isUndefined()) {
                if (field=="fan_errno" && clean["fan_errno"].toInteger()!=0) {
                    status="error";
                    ++errors;
                } else {status="valid"; ++valid;}
            } else if (name=="error") {status="error"; ++errors;}
            else if (name=="unsupported" || name=="stale") status=name;
            else if (name=="valid" && !quality::usable(sample,key,age) && quality::usable(sample,key)) status="stale";
            checks[key]=status;
        }
        state["checks"]=checks;
        state["passive"]=true;
        state["result"]=errors?"error":valid==checks.size()?"valid":"partial";
    } else if (op=="limits" || op=="cooling") {
        QJsonObject values;
        const auto add=[&](std::initializer_list<const char *> keys) {
            for (const auto *key:keys) values[key]=clean.value(key);
        };
        add({"cpu_c","gpu_c","cpu_mhz","cpu_w","gpu_w","cpu_gpu_w","gpu_thermal"});
        if (op=="limits")
            add({"cpu_limit_mhz","cpu0_limit_mhz","cpu_boost","cpu_epp","cpu_pct","amd_status","amd_flags",
                 "profile","ac_online","gpu_pct","gpu_mhz","gpu_power_cap","gpu_power_brake","gpu_limit_w",
                 "gpu_requested_limit_w","gpu_default_limit_w","gpu_enforced_limit_w","gpu_configured_limit_w"});
        else add({"ccd1_c","ccd2_c","amd_soc_c","fan_mode","fan_errno","fans",
                  "fan_readback1_pct","fan_readback2_pct","gpu_fan_pct"});
        state[op]=values;
    } else if (op=="trace") {
        if (!state.value("app")["trace"].isObject()) return failure("Takt-Trace nur mit passender Oberfläche verfügbar.");
        state["trace"]=state.value("app")["trace"];
    }
    return state;
}

bool actionSyntax(const QStringList &words) {
    if (words.isEmpty() || words.back()!="--apply") return false;
    const auto &op=words.front();
    if (op=="trace") {
        if (words.size()==4 && words[1]=="stop") return validToken(words[2]);
        return words.size()==limits::maxWords && words[1]=="start" &&
               traceSettings(words.mid(2,limits::traceParts).join(',')).has_value();
    }
    if (op=="show") return words.size()==3 && pages.contains(words[1]);
    if (op=="record") return words.size()==4 && (words[1]=="start" || words[1]=="stop") && validToken(words[2]);
    if (op=="mark") return words.size()==5 && !words[1].isEmpty() && integer(words[2],maxBeforeS)>=0 &&
                           integer(words[3],maxAfterS)>=0;
    return op=="retry" && words.size()==3 && !words[1].isEmpty();
}
}

QJsonObject command(const QStringList &args,const std::atomic_bool &stop) {
    if (args.isEmpty() || args==QStringList{"help"}) return help();
    if (args.size()>limits::maxWords) return usage();
    qsizetype remaining=limits::maxLineBytes-(args.size()-1);
    for (const auto &word:args) {
        if (word.isEmpty() || word.size()>remaining) return usage();
        remaining-=word.size();
    }
    const auto &op=args.front();
    const bool stream=args.size()==3 && args[2]=="--stream";
    const auto duration=op=="watch" && (args.size()==2 || stream)?integer(args[1],maxSeconds):-1;
    const bool action=actionSyntax(args);
    if (args.size()==1 && (op=="health" || op=="self")) return monitorStatus(op);
    const bool history=op=="history" || op=="events";
    const bool summary=op=="history" && args.size()==3 && args[2]=="--summary";
    const auto window=history && (args.size()==2 || summary)?integer(args[1],maxBeforeS):
                      (op=="events" && args.size()==1?maxBeforeS:0);
    const bool single=args.size()==1 && (op=="status" || op=="read" || op=="limits" || op=="cooling" ||
                                         op=="selftest" || op=="trace");
    if (!action && duration<1 && !single && window<1) return usage();
    const auto deadline=history?SessionDeadline(limits::historyTimeout):SessionDeadline{};
    const auto view=inspectSessionWithin(deadline);
    if (view.response["ok"]!=true) return view.response;
    const auto sample=view.response["sample"].toObject();
    const auto age=ageOf(sample);
    if (!view.target.valid() || !sessionFresh(age)) return failure("Keine frische, gebundene Sitzung.");
    auto result=state(view.response["capabilities"].toObject(),sample,age);
    if (stop.load(std::memory_order_relaxed)) return failure("Befehl abgebrochen.","interrupted");
    if (action) return control(view.target,result,args);
    if (op=="watch") return watch(view,result,duration,stream,stop);
    if (history) {
        if (result["same_version"]!=true) return failure("Verlauf benötigt einen passenden Empfänger.","version");
        const auto detail=summary?Detail::Summary:op=="events"?Detail::Events:Detail::Samples;
        auto out=collectHistory(view,window,detail,stop,[&](qint64 cursor){
            return fetchHistoryPage(view.target,window,sample["mono_us"].toInteger(),cursor,deadline);
        },deadline);
        out["mode"]=result["mode"];
        out["peer_version"]=result["peer_version"];
        out["anchor_age_ms"]=age;
        return out;
    }
    if (op=="status") return result;
    return focus(op,sample,age,result);
}

int shell(const std::atomic_bool &stop) {
    const bool tty=::isatty(STDIN_FILENO);
    int status=0;
    while (!stop.load(std::memory_order_relaxed)) {
        if (tty) {std::fputs("XMG Thermik > ",stderr);std::fflush(stderr);}
        QByteArray line;
        bool invalid=false;
        int ch=0;
        // Consume an invalid line as one unit. Never interpret its suffix.
        while (!stop.load(std::memory_order_relaxed) && (ch=std::fgetc(stdin))!=EOF && ch!='\n') {
            if (line.size()>=limits::maxLineBytes || (ch!='\t' && ch!='\r' && (ch<' ' || ch>'~'))) invalid=true;
            if (!invalid) line.append(char(ch));
        }
        if (stop.load(std::memory_order_relaxed) || std::ferror(stdin)) return 1;
        if (line.endsWith('\r')) line.chop(1);
        invalid=invalid || line.contains('\r');
        const auto words=QString::fromLatin1(line).simplified().split(' ',Qt::SkipEmptyParts);
        const bool quit=!invalid && words==QStringList{"exit"};
        if (invalid || !words.isEmpty()) {
            const auto answer=invalid?usage():quit?QJsonObject{{"ok",true}}:command(words,stop);
            if (!sendLine("console",answer)) return 1;
            if (answer["ok"]!=true) status=1;
        }
        if (quit || ch==EOF) break;
    }
    return status;
}
}
