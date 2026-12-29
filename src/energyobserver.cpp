#include "energyobserver.hpp"
#include "energy_limits.h"
#include "energypolicy.hpp"
#include "profiles.hpp"
#include "records.hpp"
#include "sampleclock.hpp"
#include "telemetry.hpp"
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusServiceWatcher>
#include <QDateTime>
#include <QMutex>
#include <QThread>
#include <QTimer>
#include <deque>
#include <utility>

namespace ktc::energy {
namespace {
using namespace std::chrono;
// A new observer starts at the current cursor. Metadata is never written to
// disk outside an existing explicit recording, result, or incident.
struct Requests {
    QMutex mutex;
    quint64 count=0;
    std::deque<QJsonObject> entries;
};
Requests &requests() {
    static Requests queue;
    return queue;
}
struct Feed {
    QMutex mutex;
    QJsonObject system;
    tuned::Snapshot config;
    QJsonArray changes;
    int dropped=0;
    qint64 acceptedAt=0;
    bool queued=false;

    void accept(QJsonObject next,tuned::Snapshot settings,qint64 started) {
        QMutexLocker guard(&mutex);
        if (started<=acceptedAt) return;
        acceptedAt=started;
        system=std::move(next);
        config=std::move(settings);
    }
};

// Qt signals need an event loop even for CLI collection. Subscription,
// coalescing and bounded GetAll retries live off both the UI and sampler.
class Listener final : public QObject {
    Q_OBJECT
    Feed &feed;
    QTimer *timer=nullptr;
    bool periodic;
    qint64 settleUntil=0;
    QString unique,tunedId;
    void changed(const QString &field,const QString &value,const QString &sender) {
        const auto at=monotonicUs();
        {
            QMutexLocker lock(&feed.mutex);
            if (at<feed.acceptedAt) return;
            feed.acceptedAt=at;
            feed.system={};
            if (feed.changes.size()>=signalCapacity) {
                feed.changes.removeFirst();
                ++feed.dropped;
            }
            feed.changes.append(QJsonObject{{"field",field},{"value",value.left(maxText)},
                                            {"owner",sender},{"mono_us",at}});
        }
        requestFullPolicies();
        schedule();
    }
    void schedule() {
        settleUntil=sample_clock::bootMs()+duration_cast<milliseconds>(settleTime).count();
        if (!timer->isActive() || timer->remainingTime()>debounce.count()) timer->start(debounce);
    }
public:
    explicit Listener(Feed &data,bool async):feed(data),periodic(async) {}
    void start() {
        timer=new QTimer(this);
        timer->setSingleShot(true);
        connect(timer,&QTimer::timeout,this,&Listener::collect);
        auto bus=QDBusConnection::systemBus();
        auto *watch=new QDBusServiceWatcher(ppd::service,bus,QDBusServiceWatcher::WatchForOwnerChange,this);
        watch->addWatchedService("com.redhat.tuned");
        connect(watch,&QDBusServiceWatcher::serviceOwnerChanged,this,
                [this](const QString &service,const QString &,const QString &next) {
            (service==ppd::service?unique:tunedId)=next;
            changed("owner",service,next);
        });
        bus.connect(ppd::service,ppd::path,"org.freedesktop.DBus.Properties","PropertiesChanged",
                    this,SLOT(properties(QString,QVariantMap,QStringList,QDBusMessage)));
        bus.connect("com.redhat.tuned","/Tuned","com.redhat.tuned.control","profile_changed",
                    this,SLOT(tunedChanged(QString,bool,QString,QDBusMessage)));
        if (periodic) collect();
    }
    void trigger() {
        {QMutexLocker lock(&feed.mutex);feed.queued=false;}
        schedule();
    }
private slots:
    void properties(const QString &iface,const QVariantMap &values,const QStringList &invalid,
                    const QDBusMessage &message) {
        if (iface!=ppd::service || (!unique.isEmpty() && message.service()!=unique)) return;
        for (const auto *name:{"ActiveProfile","ActiveProfileHolds","PerformanceDegraded","PerformanceInhibited","Profiles"})
            if (values.contains(name) || invalid.contains(name)) {
                changed(name,values.value(name).toString(),message.service());
                return;
            }
    }
    void tunedChanged(const QString &name,bool ok,const QString &,const QDBusMessage &message) {
        if (tunedId.isEmpty() || message.service()==tunedId)
            changed("TuneD",ok?name:QString{},message.service());
    }
    void collect() {
        if (QThread::currentThread()->isInterruptionRequested()) return;
        const auto at=monotonicUs();
        auto data=readSystem();
        unique=data.value("owner").toString();
        tunedId=data.value("tuned_owner").toString();
        feed.accept(std::move(data),tuned::inspect(),at);
        if (sample_clock::bootMs()<settleUntil) timer->start(settleStep);
        else if (periodic) timer->start(profileRefreshMs);
    }
};
}

void publishRequest(const QJsonObject &request) {
    if (request["id"].toString().isEmpty() || request["mono_us"].toInteger()<=0) return;
    requestFullPolicies();
    auto &q=requests();
    QMutexLocker lock(&q.mutex);
    if (q.entries.size()>=size_t(requestCapacity)) q.entries.pop_front();
    q.entries.push_back(request);
    ++q.count;
}

struct Observer::State {
    Feed feed;
    QThread thread;
    Listener *listener=nullptr;
    quint64 cursor=0;
    QJsonObject ticket;
    QString lastPhase;
    bool done=false;
    qint64 verifiedBy=0;
    State() {
        auto &q=requests();
        QMutexLocker lock(&q.mutex);
        cursor=q.count;
    }
    ~State() {
        thread.requestInterruption();
        thread.quit();
        thread.wait();
    }
    void receive(QJsonObject &row,QJsonArray &events,Observer &observer) {
        const auto now=row.value("mono_us").toInteger();
        QJsonArray transitions;
        bool lost=false;
        auto &q=requests();
        {
            QMutexLocker lock(&q.mutex);
            const auto oldest=q.count-q.entries.size();
            if (cursor<oldest) {cursor=oldest;lost=true;}
            while (cursor<q.count) {
                const auto &e=q.entries[cursor-oldest];
                if (e.value("reply_us").toInteger(e.value("mono_us").toInteger())>now) break;
                transitions.append(e);
                ++cursor;
            }
        }
        if (lost) events.append(eventAt(row,"overflow","PowerProfiles","Anforderungsverlauf unvollständig."));
        QJsonArray accepted;
        for (const auto &v:transitions) {
            auto t=v.toObject();
            const auto isReply=t["status"]!="requested";
            const bool same=ticket["id"]==t["id"];
            if (!ticket.isEmpty()) {
                if (same && (!isReply || ticket["status"]!="requested")) continue;
                if (!same && t["mono_us"].toInteger()<=ticket["mono_us"].toInteger()) continue;
                if (same && ticket["owner"].isString() && !ticket["owner"].toString().isEmpty() &&
                    ticket["owner"]!=t["owner"]) continue;
            }
            const auto when=isReply?t["reply_us"].toInteger():t["mono_us"].toInteger();
            if (when<=0) continue;
            // A local hold publishes its initial snapshot with the request.
            // The manual helper only returns that snapshot in its reply.
            if (same && isReply && ticket["source"]!="manual") t.remove("before");
            accepted.append(t);
            t.remove("before");
            t.remove("after");
            ticket=t;
            done=t["status"]=="failed";
            verifiedBy=when+duration_cast<microseconds>(settleTime).count();
            lastPhase.clear();
            if (isReply) observer.refresh();
        }
        if (!accepted.isEmpty()) row["energy_transitions"]=accepted;
    }
    void check(QJsonObject &row,QJsonArray &events,const QJsonObject &system) {
        if (ticket.isEmpty()) return;
        const auto at=row.value("mono_us").toInteger();
        const auto reply=ticket["reply_us"].toInteger();
        const auto policy=row.value("cpu_policy").toObject();
        if (!done && ticket["status"]=="confirmed") {
            const bool timely=at<=verifiedBy;
            const auto fresh=system["mono_us"].toInteger()>reply &&
                             policy["full_mono_us"].toInteger(policy["mono_us"].toInteger())>reply;
            if (fresh && timely) {
                const bool owned=system["owner"]==ticket["owner"];
                const bool target=ticket["source"]=="release" || system["active"]==ticket["profile"];
                const auto state=system["verification"].toString();
                if (!owned || !target) {
                    ticket["status"]="mismatch";
                    done=true;
                } else if (state=="verified" || (state=="partial" && system["tuned"]==system["expected_tuned"] &&
                           system["tuned"].isString())) {
                    ticket["status"]=state;
                    done=true;
                }
                ticket["checked_us"]=at;
                ticket["last_check"]=owned && target?state:QStringLiteral("mismatch");
            } else if (!timely) {
                ticket["status"]=ticket["last_check"]=="mismatch"?"mismatch":"partial";
                done=true;
            }
        }
        const auto phase=ticket["status"].toString();
        if (phase!=lastPhase) {
            auto event=eventAt(row,"energy_request","PowerProfiles",
                QString("%1 · %2 → %3 · %4").arg(ticket["source"].toString(),ticket["previous"].toString(),
                                                ticket["target"].toString(),phase));
            event["request"]=ticket;
            events.append(event);
            lastPhase=phase;
        }
        row["energy_request"]=ticket;
    }
};
Observer::Observer():d(std::make_unique<State>()) {}
Observer::~Observer()=default;
void Observer::start(bool asynchronous) {
    if (d->listener) return;
    d->listener=new Listener(d->feed,asynchronous);
    d->listener->moveToThread(&d->thread);
    QObject::connect(&d->thread,&QThread::started,d->listener,&Listener::start);
    QObject::connect(&d->thread,&QThread::finished,d->listener,&QObject::deleteLater);
    d->thread.start();
}
bool Observer::initialized() const {
    QMutexLocker guard(&d->feed.mutex);
    return d->feed.acceptedAt>0;
}
void Observer::reset() {
    d->ticket={};
    {
        auto &q=requests();
        QMutexLocker guard(&q.mutex);
        d->cursor=q.count;
    }
    {
        QMutexLocker guard(&d->feed.mutex);
        d->feed.system={};
        d->feed.changes={};
        d->feed.dropped=0;
        d->feed.acceptedAt=monotonicUs();
    }
    refresh();
}
void Observer::refresh() {
    if (!d->listener) return;
    {
        QMutexLocker guard(&d->feed.mutex);
        if (std::exchange(d->feed.queued,true)) return;
    }
    QMetaObject::invokeMethod(d->listener,&Listener::trigger,Qt::QueuedConnection);
}
QJsonObject Observer::readNow() {
    start(false);
    const auto at=monotonicUs();
    auto data=readSystem();
    d->feed.accept(std::move(data),tuned::inspect(),at);
    return current();
}
QJsonObject Observer::current() const {
    QMutexLocker lock(&d->feed.mutex);
    return d->feed.system;
}
void Observer::append(QJsonObject &row,QJsonArray &events,bool resumed) {
    if (resumed) {reset();return;}
    const auto at=row["mono_us"].toInteger();
    QJsonArray changes;
    QJsonObject system;
    tuned::Snapshot config;
    int dropped=0;
    {
        QMutexLocker lock(&d->feed.mutex);
        if (d->feed.acceptedAt<=at && d->feed.system.value("end_us").toInteger()<=at) {
            system=d->feed.system;
            config=d->feed.config;
            changes=std::exchange(d->feed.changes,{});
            dropped=std::exchange(d->feed.dropped,0);
        }
    }
    if (dropped) events.append(eventAt(row,"overflow","PowerProfiles","Profilmeldungen verloren."));
    for (const QJsonValue &change:changes) {
        auto event=eventAt(row,"energy_changed","D-Bus",change["field"].toString()+" · "+change["value"].toString());
        event["mono_us"]=change["mono_us"];
        event["owner"]=change["owner"];
        event["field"]=change["field"];
        event["value"]=change["value"];
        events.append(event);
    }
    d->receive(row,events,*this);
    const auto stamp=system.value("mono_us").toInteger();
    if (stamp>0 && stamp<=at && at-stamp<=duration_cast<microseconds>(maxProviderAge).count()) {
        system["age_ms"]=(at-stamp)/usPerMs;
        system["max_age_ms"]=qint64(duration_cast<milliseconds>(maxProviderAge).count());
        verify(system,row["cpu_policy"].toObject(),row["ac_online"],config);
        row["energy"]=system;
        if (stamp>=row.value("quality")["profile"]["mono_us"].toInteger()) {
            row["profile"]=system["active"];
            auto quality=row["quality"].toObject();
            quality["profile"]=QJsonObject{{"state","valid"},{"source","PowerProfiles"},{"unit","text"},
                {"mono_us",stamp},{"age_ms",system["age_ms"]}};
            row["quality"]=quality;
        }
    } else system={};
    d->check(row,events,system);
}
}
#include "energyobserver.moc"
