#include "gaming_worker.hpp"
#include "gaming_guard.hpp"
#include "appprofiles.hpp"
#include "sampleclock.hpp"
#include <QDateTime>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <utility>
#include <pthread.h>

namespace ktc::gaming {
namespace {
using sample_clock::bootMs;
class Game {
public:
    // Reuse the energy editor's process identity and exit debounce. Unknown
    // scans never count as a clean exit and cannot authorize new writes.
    bool poll(const QString &key,qint64 now) {
        if (now<0) return false;
        if (now<next_) return true;
        const auto scan=apps::scan({key});
        next_=now+apps::scanPeriod.count();
        if (!scan.current(bootMs())) return false;
        if (scan.found.contains(key)) {
            found=true;
            misses_=0;
        } else if (found && ++misses_>=apps::missesToRelease) {
            found=false;
        }
        return true;
    }
    bool found=false;
private:
    qint64 next_=0;
    int misses_=0;
};

Level severity(Event e) {
    switch (e) {
    case Event::Failed:return Level::Error;
    case Event::Lost:case Event::Unavailable:case Event::Conflict:
    case Event::Stale:case Event::ProbeUnavailable:case Event::GuardUnavailable:
        return Level::Warning;
    default:return Level::Info;
    }
}

// Worker-local state. Destruct and release all resources on the same thread.
class Run {
public:
    Run(const Options &cfg,netdiag::Feed &source):options(cfg),feed(source) {}
    Status view;
    Session session;
    void note(Event e) { record({severity(e),e,QDateTime::currentMSecsSinceEpoch()}); }
    void release() {
        guard.release();
        if (ticket) feed.stopGateway(std::exchange(ticket,0));
        view.probing=false;
        view.window={};
        if (std::exchange(view.guardReady,false)) note(Event::GuardReleased);
        guardReported=false;
    }

    void monitor(const Wifi &w,qint64 now,bool first,std::stop_token stop) {
        if (first) {
            activeAt=now;
            timeline.reset(now,w.lastScanMs);
            tried=false;
        }
        if (options.guard && !stop.stop_requested()) {
            const bool ready=guard.refresh();
            if (!guardReported || ready!=view.guardReady)
                note(ready?Event::GuardReady:Event::GuardUnavailable);
            guardReported=true;
            view.guardReady=ready;
        }
        netdiag::GatewayBatch batch;
        if (options.probe && !stop.stop_requested()) {
            if (!tried) {
                ticket=feed.startGateway(w.owner+w.active);
                tried=ticket!=0 || now-activeAt>=limits::gatewayGrace.count();
                if (tried && !ticket) note(Event::ProbeUnavailable);
            }
            if (ticket) {
                batch=feed.takeGateway(ticket);
                if (!batch.owned) {
                    ticket=0;
                    note(Event::ProbeUnavailable);
                }
                if (batch.dropped) note(Event::Stale);
                view.probing=batch.running;
                view.window=batch.window;
            }
        }
        // Read boottime after draining so an overlapping publication cannot
        // masquerade as a future echo and disappear from the next batch.
        for (auto entry:timeline.observe(bootMs(),QDateTime::currentMSecsSinceEpoch(),
                                        w.lastScanMs,batch.replies)) record(entry);
        view.metrics=timeline.metrics();
    }
    void advance(Network &net,bool playing,std::stop_token stop) {
        if (!playing || stop.stop_requested()) release();
        const auto old=session.phase();
        const bool owed=session.owns();
        const bool inspect=session.pending() || old==Phase::Active ||
            (old==Phase::Waiting && playing && !stop.stop_requested());
        auto wifi=inspect ? net.read() : Wifi{};
        if (!options.allowSwitch && wifi.connected) {
            // Observe the existing link. A different saved profile can cause
            // a full disconnect even when both profiles use the same AP.
            wifi.target=wifi.profile;
            wifi.gaming=wifi.eligible=true;
        }
        const auto now=bootMs();
        const auto step=session.update(wifi,playing && !stop.stop_requested(),now);
        if (session.phase()!=Phase::Active || stop.stop_requested()) release();
        if (step.event) note(*step.event);
        if (step.action!=Action::None) {
            if (!options.allowSwitch) {
                (void)session.block(Event::Conflict);
                return;
            }
            const bool restore=step.action==Action::Restore;
            const auto path=net.activate(wifi,restore,session.original(),restore?std::stop_token{}:stop);
            if (!session.dispatched(path,bootMs())) {
                note(Event::Failed);
                view.uncertain=true;
            }
        }
        if (session.phase()==Phase::Blocked && (owed || old==Phase::Starting || old==Phase::Returning))
            view.uncertain=true;
        if (session.phase()==Phase::Active && playing && !stop.stop_requested())
            monitor(wifi,now,old!=Phase::Active,stop);
    }
    void snapshot() {
        view.events=log.recent();
        view.updatedMs=bootMs();
        view.phase=session.phase();
        view.owned=session.owns();
    }
private:
    const Options &options;
    netdiag::Feed &feed;
    ScanGuard guard;
    Log log;
    Timeline timeline;
    qint64 activeAt=-1;
    quint64 ticket=0;
    bool tried=false,guardReported=false;
    void record(const Entry &e) {
        if (!log.append(e)) view.logError=true;
    }
};
}

struct Worker::State {
    const Options options;
    const std::shared_ptr<netdiag::Feed> feed;
    mutable std::mutex mutex;
    Status latest;
    std::jthread thread;

    State(Options cfg,std::shared_ptr<netdiag::Feed> source):
        options(std::move(cfg)),feed(std::move(source)),thread([this](std::stop_token s){run(s);}) {}

    void publish(Run &run) {
        run.snapshot();
        std::lock_guard lock(mutex);
        latest=run.view;
    }
    void run(std::stop_token stop) {
        (void)pthread_setname_np(pthread_self(),"ktc-gaming");
        Network net(options.profile);
        Run run(options,*feed);
        Game game;
        const bool automatic=options.mode==Mode::Automatic;
        const auto key=automatic?apps::key(options.executable):QString{};
        run.note(Event::Enabled);
        std::condition_variable_any wake;
        std::mutex sleepMutex;
        auto stamp=sample_clock::currentStamp();
        bool stale=false;
        while (!stop.stop_requested() && options.mode!=Mode::Standard) {
            const auto begin=std::chrono::steady_clock::now();
            const auto now=sample_clock::currentStamp();
            const bool timely=sample_clock::compare(stamp,now)==sample_clock::Continuity::Continuous &&
                sample_clock::millis(now.bootUs-stamp.bootUs)<(apps::scanPeriod+limits::heartbeat).count();
            stamp=now;
            if (!timely || (automatic && !game.poll(key,bootMs()))) {
                run.release();
                if (!stale) run.note(Event::Stale);
                stale=true;
                game=Game{};
                // Resume always requires a new explicit manual session.
                if (!automatic) break;
            } else if (stale) {
                // Require a new complete absence after a stale scan or wake.
                // Do not immediately reacquire a network the user may have changed.
                if (!game.found) stale=false;
            }
            const bool playing=!stale && (game.found || !automatic);
            if (automatic && run.view.game!=playing) {
                if (playing) run.view.metrics={};
                else run.release();
                run.note(playing?Event::GameStart:Event::GameStop);
                run.view.game=playing;
            }
            run.advance(net,playing,stop);
            publish(run);
            const auto period=run.session.pending()?limits::recheck:
                (playing || stale ? limits::heartbeat:apps::scanPeriod);
            std::unique_lock lock(sleepMutex);
            wake.wait_until(lock,stop,begin+period,[]{return false;});
        }
        run.release();
        const auto deadline=std::chrono::steady_clock::now()+limits::drain;
        // A stop after dispatch can still produce a valid receipt and require
        // hand-back. Wait for that exact identity, never restore by name.
        while (run.session.phase()==Phase::Active || run.session.pending()) {
            if (std::chrono::steady_clock::now()>=deadline) {
                (void)run.session.block(Event::Failed);
                run.view.uncertain=true;
                run.note(Event::Failed);
                break;
            }
            run.advance(net,false,stop);
            publish(run);
            if (run.session.pending()) std::this_thread::sleep_for(limits::recheck);
        }
        run.note(Event::Disabled);
        run.view.finished=true;
        publish(run);
    }
};

Worker::Worker(Options options,std::shared_ptr<netdiag::Feed> feed):
    d(std::make_unique<State>(std::move(options),std::move(feed))) {}
Worker::~Worker() {stop();}
void Worker::stop() {d->thread.request_stop();}
Status Worker::status() const {
    std::lock_guard lock(d->mutex);
    return d->latest;
}
}
