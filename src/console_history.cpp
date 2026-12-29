#include "console_history.hpp"
#include "console_history_limits.h"
#include "console_metrics.hpp"
#include "history_events.hpp"
#include <QJsonDocument>
#include <algorithm>
#include <iterator>
#include <limits>

namespace ktc::console {
namespace {
qint64 stamp(const QJsonObject &s) {return s.value("mono_us").toInteger(-1);}
qint64 sequence(const QJsonObject &s) {return s.value("seq").toInteger(-1);}
QJsonObject error(const QString &message) {
    return {{"ok",false},{"complete",false},{"reason","history"},{"message",message}};
}
bool validSpan(int seconds,qint64 endUs,qint64 cursorUs) {
    return seconds>0 && seconds<=maxBeforeS && endUs>0 && cursorUs>=0 && cursorUs<=endUs;
}
}

QJsonObject historyPage(const IncidentRing &ring,const QString &session,int seconds,qint64 endUs,qint64 cursorUs) {
    const auto &history=ring.history();
    if (!validSpan(seconds,endUs,cursorUs) || session.isEmpty() || history.empty() ||
        history.back().value("session_id")!=session)
        return error("Verlauf nicht verfügbar.");
    const auto at=[&](qint64 time) {
        return std::lower_bound(history.begin(),history.end(),time,
                                [](const auto &row,qint64 us){return stamp(row)<us;});
    };
    const auto anchor=at(endUs);
    const auto cutoff=endUs-seconds*usPerSecond;
    auto it=at(cursorUs?cursorUs:cutoff);
    // Both endpoints are inclusive. After the first page, only the next
    // unread row must still exist. Already delivered rows may have expired.
    if (anchor==history.end() || stamp(*anchor)!=endUs || it>anchor ||
        (!cursorUs && ring.precedingUs()>=0 && ring.precedingUs()>=cutoff) ||
        (cursorUs && (cursorUs<cutoff || stamp(*it)!=cursorUs)))
        return error("Verlauf bereits verdrängt oder Messabschnitt gewechselt.");
    const auto previousUs=it==history.begin()?ring.precedingUs():stamp(*std::prev(it));
    const auto previousSeq=it==history.begin()?ring.precedingSeq():sequence(*std::prev(it));
    const bool covered=stamp(*it)==cutoff ||
        (previousUs>0 && previousUs<cutoff && stamp(*it)-previousUs<=limits::gap.count() &&
         previousSeq>0 && sequence(*it)>0 && sequence(*it)-1==previousSeq);
    // The journal cursor loss counter is cumulative. The first observation
    // in the requested window establishes the baseline, even if nonzero.
    qint64 previousJournal=-1;
    if (cursorUs) previousJournal=it==history.begin()?ring.precedingJournalGaps():
        std::prev(it)->value("journal_gaps").toInteger(-1);
    QJsonArray rows;
    for (;it<=anchor && rows.size()<limits::pageRows;++it) {
        if (it->value("schema")!=telemetrySchema || it->value("session_id")!=session ||
            it->value("segment")!=anchor->value("segment") ||
            it->value("boot_id")!=anchor->value("boot_id") || stamp(*it)<=0 || sequence(*it)<1)
            return error("Ungültige Verlaufszeile.");
        // Quality is relative to the original sample, never to the time of this query.
        auto row=compact(*it,0);
        row.remove("age_ms");
        row["offset_ms"]=(stamp(*it)-endUs)/usPerMs;
        auto activity=historyEvents(*it,row,ring.stutterAt(stamp(*it)));
        const auto journal=it->value("journal_gaps").toInteger(-1);
        if (previousJournal>=0 && journal>previousJournal) activity["journal_gaps"]=journal-previousJournal;
        previousJournal=journal;
        if (!activity.isEmpty()) row["activity"]=activity;
        rows.append(row);
    }
    return {{"ok",true},{"rows",rows},{"next_us",it>anchor?0:stamp(*it)},{"covered_start",covered}};
}

QJsonObject collectHistory(const SessionView &view,int seconds,Detail detail,const std::atomic_bool &stop,
                           const HistoryFetcher &fetch,SessionDeadline deadline) {
    const auto anchor=view.response.value("sample").toObject();
    const auto endUs=stamp(anchor);
    const auto endSeq=sequence(anchor);
    const auto segment=anchor.value("segment").toInteger(-1);
    if (!view.target.valid() || !validSpan(seconds,endUs,0) || segment<0 || endSeq<1 || !fetch)
        return error("Ungültiger Startpunkt.");
    const auto cutoff=endUs-seconds*usPerSecond;
    Statistics stats;
    QJsonArray values;
    qint64 cursor=0,firstUs=0,firstSeq=0,lastUs=0,lastSeq=0,gaps=0,pauses=0,active=0,omitted=0;
    qsizetype bytes=0;
    size_t count=0;
    bool covered=false;
    qint64 overflowSamples=0,journalGaps=0;
    const auto interrupted=[&] {
        return stop.load(std::memory_order_relaxed) || deadline.timeoutMs()==0;
    };
    do {
        if (interrupted()) return error("Verlaufsabfrage abgebrochen oder abgelaufen.");
        const auto reply=fetch(cursor);
        if (interrupted()) return error("Verlaufsabfrage abgebrochen oder abgelaufen.");
        if (reply["ok"]!=true) return error(reply["message"].toString("Verlauf nicht bestätigt."));
        const auto rows=reply["rows"].toArray();
        const auto next=reply["next_us"].toInteger(-1);
        const auto size=QJsonDocument(reply).toJson(QJsonDocument::Compact).size();
        if (rows.isEmpty() || rows.size()>limits::pageRows || next<0 || next>endUs ||
            !reply["covered_start"].isBool() || size>limits::pageBytes ||
            size>limits::historyBytes-bytes || count+size_t(rows.size())>IncidentRing::capacity)
            return error("Unzulässige Verlaufsseite.");
        bytes+=size;
        if (!cursor) covered=reply["covered_start"].toBool();
        for (const auto &value:rows) {
            const auto row=value.toObject();
            const auto seq=sequence(row);
            const auto t=stamp(row);
            if (row["session_id"]!=view.target.id || row["segment"]!=segment ||
                t<=lastUs || t<cutoff || t>endUs || seq<=lastSeq || seq>endSeq || (cursor && t!=cursor))
                return error("Reihenfolge oder Sitzung im Verlauf gewechselt.");
            cursor=0;
            if (!count) {firstUs=t; firstSeq=seq;}
            else {
                gaps+=seq-lastSeq-1;
                if (t-lastUs>limits::gap.count()) ++pauses;
            }
            lastSeq=seq;
            lastUs=t;
            ++count;
            stats.append(row);
            const auto activity=row["activity"].toObject();
            if (!activity.isEmpty()) {
                ++active;
                if (activity["overflow"]==true) ++overflowSamples;
                // A lost cursor tells us nothing about the number of lost messages.
                const auto delta=activity.contains("journal_gaps")?activity.value("journal_gaps").toInteger(-1):0;
                if (delta<0 || delta>std::numeric_limits<qint64>::max()-journalGaps)
                    return error("Ungültiger Journalzähler.");
                journalGaps+=delta;
                for (const auto *key:{"omitted","journal_dropped","gui_events_lost","deferred_journal_dropped"}) {
                    const auto n=activity.contains(key)?activity.value(key).toInteger(-1):0;
                    if (n<0 || n>std::numeric_limits<qint64>::max()-omitted)
                        return error("Ungültiger Ereigniszähler.");
                    omitted+=n;
                }
            }
            if (detail==Detail::Samples || (detail==Detail::Events && !activity.isEmpty())) values.append(row);
        }
        if (next && (next<=lastUs || lastUs==endUs)) return error("Ungültige Fortsetzung.");
        cursor=next;
    } while (cursor);
    if (lastUs!=endUs || lastSeq!=endSeq || interrupted()) return error("Messende nicht bestätigt.");
    QJsonObject out{{"ok",true},{"session_id",view.target.id},{"segment",segment},{"requested_s",seconds},
        {"first_seq",firstSeq},{"last_seq",lastSeq},{"end_us",endUs},{"end_time",anchor.value("time")},
        {"span_ms",(endUs-firstUs)/usPerMs},{"covered_start",covered},{"gaps",gaps},{"long_intervals",pauses},
        {"activity_samples",active},{"omitted_events",omitted},{"summary",stats.result()},
        {"overflow_samples",overflowSamples},{"journal_gaps",journalGaps},
        {"complete",covered && !gaps && !pauses && !omitted && !overflowSamples && !journalGaps}};
    if (detail!=Detail::Summary) out[detail==Detail::Events?"events":"samples"]=values;
    if (interrupted()) return error("Verlaufsabfrage abgebrochen oder abgelaufen.");
    return out;
}
}
