#include "net_data.hpp"
#include "net_limits.h"
#include "net_history.hpp"
#include "capture.hpp"
#include <QCoreApplication>
#include <QTemporaryDir>
#include <QFile>
#include <cassert>
using namespace ktc;
using namespace ktc::netdiag;

namespace {
// A monotonic fixture timestamp with enough preceding time for late responses.
constexpr qint64 at=10*usPerSecond;
QJsonObject reply(double ms) {
    return {{"count",4},{"on_time",4},{"pending",0},{"timeouts",0},{"decided",4},{"late",0},
        {"unreachable",0},{"local_errors",0},{"cancelled",0},{"uncertain",0},
        {"median_ms",5},{"last_ms",ms},{"last_age_ms",0},{"last_us",at},
        {"result","reply"},{"result_us",at},{"result_sent_us",at-qint64(ms*usPerMs)}};
}
QJsonObject network(const QJsonObject &a,const QJsonObject &b) {
    return {{"type","wifi"},{"state","valid"},{"mono_us",at},{"age_ms",0},{"source","rtnetlink"},
        {"rx_drops",0},{"tx_drops",0},{"rx_errors",0},{"tx_errors",0},{"segment",1},
        {"events",QJsonArray{}},{"test",QJsonObject{{"gateway",a},{"reference",b},
            {"mono_us",at},{"active",true},{"segment",1}}}};
}
QJsonObject sample() {
    QJsonObject quality;
    for (const auto *key:{"cpu_c","gpu_c","cpu_mhz","profile","worst_ms","present"})
        quality[key]=QJsonObject{{"mono_us",at},{"state","valid"},{"age_ms",0},
            {"source","XPresent"},{"unit",expectedUnit(key)}};
    return makeSample({{"mono_us",at},{"begin_us",at},{"seq",1},{"segment",0},{"session_id","session"},
        {"boot_id","boot"},{"schema",telemetrySchema},{"quality",quality},{"cpu_c",51},{"cpu_mhz",3200},
        {"gpu_c",43},{"fans",QJsonObject{}},{"extra",QJsonObject{}},{"events",QJsonArray{}},
        {"present","measured"},{"worst_ms",70}},"balanced",0);
}
QByteArray bytes(const QString &path) {
    QFile f(path);
    assert(f.open(QIODevice::ReadOnly));
    return f.readAll();
}
void hints() {
    auto s=sample();
    const auto fast=reply(5),slow=reply(50);
    assert(assessment(s,network(slow,slow))=="both");
    assert(assessment(s,network(fast,slow))=="reference");
    assert(assessment(s,network(fast,fast))=="frame");
    auto absent=fast;
    absent["result"]="timeout";
    absent["result_sent_us"]=at-usPerSecond;
    assert(assessment(s,network(absent,fast))=="silent");
    auto n=network(fast,fast);
    n["poll_delay_us"]=usPerSecond;
    assert(assessment(s,n)=="delayed");
    n["poll_delay_us"]=0;
    n["events"]=QJsonArray{"stopped","rejected"};
    assert(assessment(s,n).isEmpty());
    n["events"]=QJsonArray{"roam"};
    assert(assessment(s,n)=="local");
    n["events"]=QJsonArray{};
    n["rx_drops"]=1;
    assert(assessment(s,n).isEmpty());
    s["skipped_gui"]=1;
    assert(assessment(s,network(fast,fast)).isEmpty());
    s["skipped_gui"]=0;
    auto meta=s["quality"].toObject();
    auto frame=meta["worst_ms"].toObject();
    frame["source"]="MangoHud CSV";
    meta["worst_ms"]=frame;
    s["quality"]=meta;
    assert(assessment(s,network(fast,fast)).isEmpty());
}
}

int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    hints();
    QTemporaryDir temp;
    assert(temp.isValid());
    auto s=sample();
    const auto old=temp.filePath("old.jsonl");
    QString error;
    assert(saveSamples({s},old,error));
    const auto legacy=replay(old);
    assert(legacy.error.isEmpty() && !legacy.rows.front().contains("network"));
    auto a=reply(4);
    a["echo_loss_pct"]=99; // Never trust imported ratios over the observations.
    a["destination"]="203.0.113.7";
    a["error"]="private.local";
    auto n=network(a,reply(10));
    n["ssid"]="private.local";
    n["bssid"]="ff:ee:dd:cc:bb:aa";
    n["events"]=QJsonArray{"roam","private.local"};
    s["network"]=n;
    auto e=eventAt(s,"kernel","journal","Kernelmeldung");
    e["raw"]="private.local 203.0.113.7";
    e["raw_b64"]="secretPayload";
    s["events"]=QJsonArray{e};
    addEvents(s,n);
    const auto dir=temp.filePath("capture");
    assert(saveBundle({s},{},dir).isEmpty());
    PackedSamples packed;
    assert(packed.append(s) && packed.save(temp.filePath("packed.jsonl"),error));
    assert(packed.save(temp.filePath("packed.csv"),error));
    for (const auto *path:{"capture/samples.jsonl","capture/samples.csv","capture/events.jsonl",
                          "capture/metadata.json","packed.jsonl","packed.csv"}) {
        const auto raw=bytes(temp.filePath(path));
        for (const auto *secret:{"private.local","203.0.113.7","ff:ee:dd:cc:bb:aa","secretPayload"})
            assert(!raw.contains(secret));
        if (QString(path).endsWith(".csv")) assert(raw.contains("net_gateway_p95_ms") &&
            raw.contains("net_gateway_echo_loss_pct") && raw.contains("net_reference_unanswered"));
    }
    const auto saved=replay(dir);
    assert(saved.error.isEmpty() && saved.rows.size()==1);
    assert(saved.rows.front()["network"].toObject()["hint"]=="local");
    const auto gate=saved.rows.front()["network"].toObject()["test"].toObject()["gateway"].toObject();
    assert(gate["echo_loss_pct"]==0 && gate["unanswered"]==0);
    assert(saved.rows.front()["events"].toArray().size()==2);
    History history;
    history.remember(saved.rows.front());
    assert(history.size()==1 && history.range(1).isEmpty() && history.range(0).size()==1);
    assert(history.range(0).front()["cpu_mhz"]==3200);
    assert(history.range(0).front()["network_events"].toArray().first().toObject()["at"]==at);
    auto stopped=n;
    stopped["mono_us"]=at-usPerSecond;
    stopped["events"]=QJsonArray{"stopped"};
    QJsonObject delayed;
    addEvents(delayed,stopped);
    assert(delayed["events"].toArray().first().toObject()["mono_us"]==at);
    auto damaged=s;
    damaged["mono_us"]=at-1;
    assert(!normalizeReplay(damaged));
    auto other=n;
    other["age_ms"]=1;
    damaged=s;
    damaged["network"]=other;
    assert(!normalizeReplay(damaged));
    other=n;
    auto t=other["test"].toObject();
    t["mono_us"]=at+1;
    other["test"]=t;
    damaged["network"]=other;
    assert(!normalizeReplay(damaged));
    damaged=s;
    damaged["mono_us"]=at+limits::us(limits::lifetime)+usPerSecond;
    n["age_ms"]=(damaged["mono_us"].toInteger()-at)/usPerMs;
    damaged["network"]=n;
    assert(normalizeReplay(damaged) && damaged["network"].toObject()["state"]=="stale");
}
