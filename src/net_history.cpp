#include "net_history.hpp"
#include "net_limits.h"
#include "quality.hpp"
#include <QJsonDocument>
#include <QJsonArray>

namespace ktc::netdiag {
QJsonObject displaySample(const QJsonObject &sample) {
    QJsonObject out;
    for (const auto *key:{"boot_id","session_id","segment","seq","mono_us","network","time"})
        out[key]=sample[key];
    // A delayed consumer can receive more than one change in a single row.
    // Keep the original timestamps, without retaining any free-form messages.
    QJsonArray events;
    for (const auto value:sample["events"].toArray()) {
        const auto event=value.toObject();
        const auto kind=event["kind"].toString();
        if (event["source"]!="network" || !kind.startsWith("network_")) continue;
        const auto when=event["mono_us"].toInteger(-1);
        if (when>0 && when<=sample["mono_us"].toInteger())
            events.append(QJsonObject{{"code",kind.mid(QStringLiteral("network_").size())},{"at",when}});
    }
    if (!events.empty()) out["network_events"]=events;
    const auto at=sample["network"].toObject()["mono_us"].toInteger(-1);
    if (at<0 || sample["network"].toObject()["state"]!="valid") return out;
    for (const auto *key:{"cpu_c","cpu_mhz","gpu_c","worst_ms"}) {
        const auto meta=sample["quality"].toObject().value(key).toObject();
        if (QStringView(u"worst_ms")==QLatin1String(key) &&
            (sample["present"]!="measured" || meta["source"]!="XPresent")) continue;
        const auto time=meta["mono_us"].toInteger(-1);
        if (time>=0 && quality::usable(sample,key) && sample["skipped_gui"].toInteger()==0 &&
            std::max(time,at)-std::min(time,at)<=limits::us(limits::coincidence)) out[key]=sample[key];
    }
    return out;
}
void History::remember(const QJsonObject &sample) {
    if (!sample.contains("network")) return;
    auto line=QJsonDocument(displaySample(sample)).toJson(QJsonDocument::Compact);
    line.squeeze();
    rows.push_back(std::move(line));
    bytes+=rows.back().size();
    while (bytes>limits::historyBytes) {
        bytes-=rows.front().size();
        rows.pop_front();
        clipped=true;
    }
}
QList<QJsonObject> History::range(int cursor) const {
    QList<QJsonObject> out;
    if (cursor<0 || cursor>=size()) return out;
    const int start=std::max(0,cursor+1-limits::chartRows);
    out.reserve(cursor-start+1);
    for (int i=start;i<=cursor;++i)
        out.append(QJsonDocument::fromJson(rows[std::size_t(i)]).object());
    return out;
}
}
