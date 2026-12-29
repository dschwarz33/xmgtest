#include "net_data.hpp"
#include "net_limits.h"
#include "net_metrics.hpp"
#include "net_echo_io.h"
#include "quality.hpp"
#include "telemetry.hpp"
#include <QMap>
#include <algorithm>
#include <cmath>

namespace ktc::netdiag {
namespace {
// Only these program-defined codes cross the anonymous recording boundary.
const QMap<QString,QString> messages{
    {"link","Verbindung oder Träger gewechselt."},{"roam","Zugangspunkt gewechselt."},
    {"route","Netzwerkroute geändert."},{"reset","Zählerbasis erneuert."},
    {"suspend","Netzmessung nach Standby neu begonnen."},{"disconnect","Verbindung unterbrochen."},
    {"connect","Verbindung hergestellt."},{"overflow","Netzwerkproben fehlen."},
    {"stopped","Verbindungstest angehalten."},{"rejected","Zielweg konnte nicht bestätigt werden."}};
void numbers(QJsonObject &out,const QJsonObject &in,std::initializer_list<const char*> keys) {
    for (const auto *key:keys) {
        const auto value=in[key];
        if (!value.isUndefined())
            out[key]=value.isDouble() && value.toDouble()>=0 && std::isfinite(value.toDouble())
                ? value:QJsonValue(QJsonValue::Null);
    }
}
void choice(QJsonObject &out,const QJsonObject &in,const char *key,std::initializer_list<const char*> options) {
    for (const auto *item:options) if (in[key]==item) {out[key]=item;return;}
}
QJsonObject cleanTest(const QJsonObject &test) {
    QJsonObject out;
    if (test.isEmpty()) return out;
    out["active"]=test["active"]==true;
    numbers(out,test,{"segment","mono_us","worker_delay_us"});
    for (const auto *role:{"gateway","reference"}) {
        const auto lane=test[role].toObject();
        if (lane.isEmpty()) continue;
        QJsonObject data;
        choice(data,lane,"source",{"icmp4","icmp6"});
        choice(data,lane,"state",{"valid","idle","error"});
        numbers(data,lane,{"count","on_time","pending","timeouts","late","unreachable","local_errors",
            "cancelled","uncertain","decided","adjacent_pairs","timeout_pct","median_ms","p95_ms",
            "max_ms","mean_abs_step_ms","last_ms","last_us","last_age_ms","sequence","sent_us",
            "error","result_us","result_sent_us","result_sequence","deadline_us"});
        // Derive percentages from bounded counters, including on old imports.
        const int onTime=lane["on_time"].toInt(-1),timeouts=lane["timeouts"].toInt(-1);
        const int late=lane["late"].toInt(-1);
        if (onTime>=0 && onTime<=limits::windowSeconds && timeouts>=0 &&
            timeouts<=limits::windowSeconds-onTime && late>=0 && late<=timeouts) {
            Metrics m;
            m.onTime=std::size_t(onTime);
            m.timedOut=std::size_t(timeouts);
            m.late=std::size_t(late);
            m.updateRates();
            data["unanswered"]=int(m.unanswered());
            data["echo_loss_pct"]=m.echoLossPercent ? QJsonValue(*m.echoLossPercent) : QJsonValue::Null;
            data["timeout_pct"]=m.timeoutPercent ? QJsonValue(*m.timeoutPercent) : QJsonValue::Null;
        }
        choice(data,lane,"result",{"reply","timeout","late","unreachable","error","cancelled","uncertain"});
        out[role]=data;
    }
    return out;
}
bool near(qint64 a,qint64 b,qint64 limit) {
    return a>=0 && b>=0 && std::max(a,b)-std::min(a,b)<=limit;
}
bool elevated(const QJsonObject &lane) {
    const auto base=lane["median_ms"].toDouble(-1),last=lane["last_ms"].toDouble(-1);
    return lane["on_time"].toInt()>=limits::baselineCount && base>=0 &&
        last>=std::max(base+limits::riseMs,base*limits::relativeRise);
}
}
QJsonObject anonymize(const QJsonObject &n) {
    QJsonObject out;
    choice(out,n,"state",{"valid","offline","unavailable","error","stale"});
    choice(out,n,"source",{"rtnetlink","rtnetlink+NetworkManager"});
    choice(out,n,"type",{"ethernet","wifi","vpn","unknown","other"});
    for (const auto *key:{"route4","route6","reference_route"})
        choice(out,n,key,{"tunnel","direct","gateway","unknown","none"});
    choice(out,n,"phase",{"idle","starting","running","stopping"});
    choice(out,n,"hint",{"both","reference","silent","delayed","frame","local",""});
    for (const auto *key:{"vpn","gateway_known"}) if (n[key].isBool()) out[key]=n[key];
    numbers(out,n,{"segment","age_ms","max_age_ms","mono_us","interval_us","command","connected_s",
        "rx_Bps","tx_Bps","rx_drops","tx_drops","rx_errors","tx_errors","strength_pct",
        "frequency_mhz","bitrate_mbps","poll_delay_us","cancelled_previous"});
    QJsonArray events;
    for (const auto value:n["events"].toArray())
        if (messages.contains(value.toString()) && !events.contains(value)) events.append(value);
    out["events"]=events;
    if (n["test"].isObject()) out["test"]=cleanTest(n["test"].toObject());
    return out;
}
void addEvents(QJsonObject &row,const QJsonObject &n) {
    const auto codes=n["events"].toArray();
    if (codes.isEmpty()) return;
    auto events=row["events"].toArray();
    for (const auto value:codes) {
        const auto code=value.toString();
        if (!messages.contains(code)) continue;
        auto event=eventAt(row,"network_"+code,"network",messages[code]);
        const bool command=code=="stopped" || code=="rejected";
        event["mono_us"]=command ? n["test"].toObject().value("mono_us").toInteger(n["mono_us"].toInteger())
                                 : n["mono_us"].toInteger();
        event["network_segment"]=n["segment"];
        events.append(event);
    }
    row["events"]=events;
}
QString assessment(const QJsonObject &row,const QJsonObject &n) {
    const auto test=n["test"].toObject();
    const auto a=test["gateway"].toObject(),b=test["reference"].toObject();
    const auto now=row["mono_us"].toInteger(-1);
    const auto recent=[&](const QJsonObject &lane) {
        const auto when=lane["result_us"].toInteger(-1);
        return when<=now && near(when,now,limits::us(limits::coincidence));
    };
    if (n["poll_delay_us"].toInteger()>limits::us(echo::stallThreshold) ||
        test["worker_delay_us"].toInteger()>0 ||
        (recent(a) && a["result"]=="uncertain") || (recent(b) && b["result"]=="uncertain")) return "delayed";
    for (const auto event:n["events"].toArray())
        if (event=="link" || event=="roam" || event=="route" || event=="disconnect" || event=="connect")
            return "local";
    if (!n["events"].toArray().isEmpty()) return {};
    if (n["state"]!="valid" || !test["active"].toBool()) return {};
    const bool both=recent(a) && recent(b) && near(a["result_sent_us"].toInteger(-1),
        b["result_sent_us"].toInteger(-1),limits::us(limits::pairGap));
    // At a deadline the reference can already have answered the next probe.
    if (a["result"]=="timeout" && recent(a) && b["result"]=="reply" &&
        near(a["result_us"].toInteger(-1),b["last_us"].toInteger(-1),limits::us(limits::coincidence)))
        return "silent";
    if (!both || a["result"]!="reply" || b["result"]!="reply" ||
        a["on_time"].toInt()<limits::baselineCount || b["on_time"].toInt()<limits::baselineCount) return {};
    if (elevated(b)) return elevated(a)?"both":"reference";
    if (elevated(a) || row["skipped_gui"].toInt()>0 || row["present"]!="measured") return {};
    for (const auto *key:{"rx_drops","tx_drops","rx_errors","tx_errors"})
        if (n[key].toDouble(-1)!=0) return {};
    // Only the monotonic local presentation source is verified. A manually
    // aligned external frame log cannot establish simultaneous observations.
    const auto frame=row["quality"].toObject()["worst_ms"].toObject();
    const auto at=frame["mono_us"].toInteger(-1);
    if (quality::usable(row,"worst_ms") && frame["source"]=="XPresent" &&
        row["worst_ms"].toDouble()>=limits::frameSpikeMs &&
        near(at,a["last_us"].toInteger(-1),limits::us(limits::coincidence)) &&
        near(at,b["last_us"].toInteger(-1),limits::us(limits::coincidence))) return "frame";
    return {};
}

bool normalizeReplay(QJsonObject &row) {
    if (!row.contains("network")) return true; // Original schema-1 recordings.
    auto n=anonymize(row["network"].toObject());
    if (!n.contains("state") || !n.contains("source")) return false;
    const auto now=row["mono_us"].toInteger(-1),at=n.value("mono_us").toInteger(-1);
    if (at<0) {
        if (n["state"]!="unavailable") return false;
        row["network"]=QJsonObject{{"state","unavailable"},{"source","rtnetlink"}};
        return true;
    }
    if (now<at || (now-at)/usPerMs!=n["age_ms"].toInteger(-1) ||
        n["segment"].toInteger()<1 || n["strength_pct"].toDouble()>100) return false;
    n["max_age_ms"]=limits::us(limits::lifetime)/usPerMs;
    if (now-at>limits::us(limits::lifetime)) n["state"]="stale";
    const auto test=n.value("test").toObject();
    if (!test.isEmpty()) {
        const auto cursor=test["mono_us"].toInteger(-1);
        if (cursor<at || cursor>now) return false;
        for (const auto *role:{"gateway","reference"}) {
            const auto lane=test[role].toObject();
            if (lane.isEmpty()) continue;
            for (const auto *key:{"last_us","sent_us","result_us","result_sent_us"})
                if (lane[key].toInteger()>cursor) return false;
            if (lane["last_ms"].isDouble() && (lane["last_us"].toInteger(-1)<0 ||
                (cursor-lane["last_us"].toInteger())/usPerMs!=lane["last_age_ms"].toInteger(-1))) return false;
            const int count=lane["count"].toInt(-1);
            if (count<0 || count>limits::windowSeconds || !lane.contains("unanswered")) return false;
            int sum=0;
            for (const auto *k:{"on_time","pending","timeouts","unreachable","local_errors","cancelled","uncertain"}) {
                const int entries=lane[k].toInt(-1);
                if (entries<0 || entries>count) return false;
                sum+=entries;
            }
            if (sum!=count || lane["decided"].toInt(-1)!=lane["on_time"].toInt()+lane["timeouts"].toInt()) return false;
        }
    }
    n["hint"]=assessment(row,n);
    row["network"]=n;
    return true;
}

QJsonObject exportRow(const QJsonObject &sample) {
    if (!sample.contains("network")) return sample;
    auto out=sample;
    out["network"]=anonymize(sample["network"].toObject());
    // Raw journal text can include addresses even though the new adapter never
    // exports them. Keep classified events and timestamps in network recordings.
    QJsonArray events;
    for (const auto value:sample["events"].toArray()) {
        auto e=value.toObject();
        e.remove("raw");
        e.remove("raw_b64");
        if (e["source"]=="network") {
            const auto kind=e.value("kind").toString();
            if (!kind.startsWith("network_")) continue;
            const auto code=kind.mid(QStringLiteral("network_").size());
            if (!messages.contains(code)) continue;
            e=QJsonObject{{"boot_id",sample["boot_id"]},{"mono_us",e.value("mono_us")},
                {"kind","network_"+code},{"message",messages[code]},{"source","network"},
                {"network_segment",e.value("network_segment").toInteger()}};
        }
        events.append(e);
    }
    if (sample.contains("events")) out["events"]=events;
    return out;
}

void addColumns(QJsonObject &csv) {
    const auto n=csv.value("network").toObject();
    if (n.isEmpty()) return;
    // Keep the structured field and add scalar columns for spreadsheet users.
    for (const auto *key:{"mono_us","age_ms","state","type","segment","strength_pct","frequency_mhz",
            "bitrate_mbps","rx_Bps","tx_Bps","rx_drops","tx_drops","rx_errors","tx_errors","hint"})
        csv[QString("net_")+key]=n.value(key).isUndefined()?QJsonValue(QJsonValue::Null):n[key];
    const auto test=n["test"].toObject();
    for (const auto *role:{"gateway","reference"}) {
        const auto lane=test[role].toObject();
        for (const auto *key:{"count","on_time","pending","last_ms","last_age_ms","median_ms","p95_ms",
                "max_ms","mean_abs_step_ms","timeouts","decided","timeout_pct","late","unanswered",
                "echo_loss_pct","uncertain",
                "local_errors","unreachable","cancelled","result"})
            csv[QString("net_")+role+"_"+key]=lane.value(key).isUndefined()?QJsonValue(QJsonValue::Null):lane[key];
    }
}
}
