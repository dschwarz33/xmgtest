#include "gaming_worker.hpp"
#include "gaming_guard.hpp"
#include "appprofiles.hpp"
#include "sampleclock.hpp"
#include <QCoreApplication>
#include <QFile>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <memory>
#include <semaphore>
#include <thread>

#ifdef NDEBUG
#error This test requires assertions to be enabled.
#endif

using namespace std::chrono_literals;
namespace {
using namespace ktc::gaming;
using ktc::sample_clock::bootMs;
const QString executable="private_game.exe", base="/profile/home", target="/profile/game";
const QString startingPath="/active/home", gamingPath="/active/game", handbackPath="/active/restored";
const QString owner=":1.55";
constexpr quint64 ticket=72;
constexpr auto limit=12s;
constexpr double spikeMs=65.0;
const Options options{executable,true,true,Mode::Automatic,{},true};
enum class Link { Home, Gaming, Manual, Lost, Returned };
enum class Pause { None, BeforeRequest, AfterDispatch };

// The worker is real. Only external side effects are replaced at link time.
// A scenario outlives its thread, including all pending hand-back operations.
struct Fixture;
Fixture *current=nullptr;
struct Fixture {
    std::atomic<Link> link=Link::Home;
    std::atomic_bool playing=true, stoppedProbe=false, guard=false, probe=false;
    std::atomic_int scans=0, reads=0, switches=0, restores=0, requests=0, releases=0;
    std::atomic_int refreshes=0, probeStarts=0, probeStops=0, probeReads=0;
    std::atomic<Pause> pause=Pause::None;
    std::binary_semaphore entered{0},proceed{0};

    Fixture() {assert(!current); current=this;}
    ~Fixture() {assert(!guard && !probe); current=nullptr;}
    void barrier(Pause phase) {
        if (!pause.compare_exchange_strong(phase,Pause::None)) return;
        entered.release();
        assert(proceed.try_acquire_for(limit));
    }
};

template<class Check>
void waitFor(Check check) {
    const auto deadline=std::chrono::steady_clock::now()+limit;
    while (!check()) {
        assert(std::chrono::steady_clock::now()<deadline);
        std::this_thread::sleep_for(2ms);
    }
}
bool has(const Status &s,Event event) {
    return std::any_of(s.events.cbegin(),s.events.cend(),[&](const Entry &e){return e.event==event;});
}
void awaitReady(const Worker &worker) {
    waitFor([&]{
        const auto s=worker.status();
        return s.phase==Phase::Active && s.game && s.probing && s.guardReady;
    });
}
Status finish(Worker &worker) {
    worker.stop();
    worker.stop();
    waitFor([&]{return worker.status().finished;});
    const auto s=worker.status();
    assert(!s.logError && !s.probing && !s.guardReady && !s.owned);
    assert(has(s,Event::Enabled) && has(s,Event::Disabled));
    return s;
}
}

namespace ktc::apps {
QString key(QString name) {
    assert(name==executable);
    return name;
}
Scan scan(QSet<QString> wanted) {
    assert(wanted==QSet<QString>{executable});
    ++current->scans;
    Scan s;
    s.startedMs=bootMs();
    s.complete=true;
    if (current->playing) s.found.insert(executable);
    return s;
}
bool Scan::current(qint64 nowMs) const {
    return complete && startedMs>=0 && nowMs>=startedMs && nowMs-startedMs<scanPeriod.count();
}
}

namespace ktc::gaming {
struct Network::State {};
Network::Network(QUuid) {}
Network::~Network()=default;
Wifi Network::read() {
    ++current->reads;
    current->barrier(Pause::BeforeRequest);
    Wifi w;
    w.available=true;
    w.owner=owner;
    const auto link=current->link.load();
    if (link==Link::Lost) return w;
    w.connected=true;
    w.eligible=true;
    w.gaming=link==Link::Gaming || link==Link::Manual;
    w.device="/device/wifi";
    w.target=target;
    w.active=link==Link::Manual ? QString("/active/manual") :
        w.gaming ? gamingPath : link==Link::Returned ? handbackPath : startingPath;
    w.profile=w.gaming ? target : base;
    w.lastScanMs=bootMs();
    w.ticket=quint64(current->reads.load());
    return w;
}
QString Network::activate(const Wifi &expected,bool restore,const QString &original,std::stop_token token) {
    ++current->requests;
    assert(expected.owner==owner && expected.ticket==quint64(current->reads.load()));
    assert(!current->probe && !current->guard);
    if (restore) {
        assert(!token.stop_requested() && original==base);
        assert(expected.active==gamingPath && expected.gaming && current->link==Link::Gaming);
        ++current->restores;
        current->link=Link::Returned;
        return handbackPath;
    }
    if (token.stop_requested()) return {};
    assert(expected.active==startingPath && !expected.gaming && current->link==Link::Home);
    ++current->switches;
    // Once NM accepts the method, cancellation must not erase the receipt.
    current->barrier(Pause::AfterDispatch);
    current->link=Link::Gaming;
    return gamingPath;
}
ScanGuard::~ScanGuard() { release(); }
bool ScanGuard::refresh() noexcept {
    ++current->refreshes;
    current->guard=true;
    return true;
}
void ScanGuard::release() noexcept {
    if (current->guard.exchange(false)) ++current->releases;
}
}

namespace ktc::netdiag {
struct Feed::State {};
Feed::Feed()=default;
Feed::~Feed()=default;
quint64 Feed::startGateway(const QString &identity,quint64 epoch) {
    assert(!epoch);
    assert(identity==owner+gamingPath && !current->probe.exchange(true));
    ++current->probeStarts;
    return ticket;
}
GatewayBatch Feed::takeGateway(quint64 id) {
    assert(id==ticket && current->probe);
    ++current->probeReads;
    if (current->stoppedProbe) {
        current->probe=false;
        return {};
    }
    GatewayBatch batch;
    batch.owned=true;
    batch.running=true;
    batch.replies.push_back({bootMs(),spikeMs});
    return batch;
}
void Feed::stopGateway(quint64 id) {
    assert(id==ticket && current->probe.exchange(false));
    ++current->probeStops;
}
}

namespace {
using ktc::netdiag::Feed;
void cancelAt(Pause when) {
    Fixture fake;
    fake.pause=when;
    Worker worker(options,std::make_shared<Feed>());
    assert(fake.entered.try_acquire_for(limit));
    // stop must return before either outstanding fake call is allowed to finish.
    worker.stop();
    worker.stop();
    fake.proceed.release();
    const auto s=finish(worker);
    assert(!fake.probeStarts && !fake.refreshes);
    if (when==Pause::BeforeRequest) {
        assert(!fake.switches && !fake.restores && fake.link==Link::Home);
    } else {
        assert(fake.requests==2 && fake.switches==1 && fake.restores==1);
        assert(fake.link==Link::Returned && !s.uncertain && has(s,Event::Restored));
    }
}

void manualStopOnExistingProfile() {
    Fixture fake;
    fake.link=Link::Gaming;
    Worker worker(options,std::make_shared<Feed>());
    awaitReady(worker);
    assert(!worker.status().owned && has(worker.status(),Event::AlreadyActive));
    waitFor([&]{const auto m=worker.status().metrics; return m.nearby>0 && m.scans>0;});
    const auto active=worker.status();
    assert(has(active,Event::Scan) && has(active,Event::Spike) && has(active,Event::Overlap));
    fake.stoppedProbe=true;
    waitFor([&]{return !worker.status().probing && has(worker.status(),Event::ProbeUnavailable);});
    const auto refreshes=fake.refreshes.load();
    // Cross another monitoring cycle. A superseded echo must remain stopped.
    waitFor([&]{return fake.refreshes>refreshes;});
    const auto s=finish(worker);
    assert(!fake.requests && fake.link==Link::Gaming && !s.uncertain);
    assert(fake.probeStarts==1 && !fake.probeStops && fake.releases==1);
}

void changedConnection(Link change) {
    Fixture fake;
    Worker worker(options,std::make_shared<Feed>());
    awaitReady(worker);
    assert(worker.status().owned);
    fake.link=change;
    waitFor([&]{return worker.status().phase==Phase::Blocked;});
    const auto s=worker.status();
    assert(s.uncertain);
    assert(has(s,change==Link::Lost ? Event::Lost : Event::Conflict));
    assert(!s.guardReady && !s.probing && !fake.guard && !fake.probe);
    assert(fake.releases==1 && fake.probeStops==1);
    (void)finish(worker);
    assert(fake.switches==1 && !fake.restores && fake.link==change);
}

void manualSession() {
    Fixture fake;
    fake.playing=false;
    auto mode=options;
    mode.mode=Mode::Manual;
    Worker worker(mode,std::make_shared<Feed>());
    waitFor([&]{
        const auto s=worker.status();
        return s.phase==Phase::Active && s.probing && s.guardReady;
    });
    const auto active=worker.status();
    assert(active.owned && !active.game && !fake.scans && !has(active,Event::GameStart));
    const auto s=finish(worker);
    assert(!has(s,Event::GameStop) && !s.uncertain && has(s,Event::Restored));
    assert(!fake.scans && fake.switches==1 && fake.restores==1 && fake.link==Link::Returned);
    assert(fake.releases==1 && fake.probeStops==1);
}

void gameExit() {
    Fixture fake;
    Worker worker(options,std::make_shared<Feed>());
    awaitReady(worker);
    fake.playing=false;
    waitFor([&]{return has(worker.status(),Event::Restored);});
    const auto s=finish(worker);
    assert(has(s,Event::GameStop) && fake.scans>=1+ktc::apps::missesToRelease);
    assert(!s.uncertain && fake.switches==1 && fake.restores==1 && fake.link==Link::Returned);
    assert(fake.releases==1 && fake.probeStops==1);
}
void monitorExistingLink() {
    Fixture fake;
    Worker worker({executable,false,false,Mode::Manual},std::make_shared<Feed>());
    waitFor([&]{return worker.status().phase==Phase::Active;});
    assert(!worker.status().owned);
    const auto stopped=finish(worker);
    assert(!stopped.uncertain && fake.reads>0 && !fake.switches && !fake.restores && fake.link==Link::Home);
}
}

int main(int argc,char **argv) {
    QTemporaryDir tmp;
    assert(tmp.isValid());
    assert(qputenv("XDG_STATE_HOME",tmp.path().toUtf8()));
    assert(qputenv("DBUS_SYSTEM_BUS_ADDRESS","unix:path=/nonexistent-gaming-worker-test"));
    QCoreApplication app(argc,argv);
    assert(Log::path().startsWith(tmp.path()+"/"));
    cancelAt(Pause::BeforeRequest);
    cancelAt(Pause::AfterDispatch);
    manualStopOnExistingProfile();
    changedConnection(Link::Lost);
    changedConnection(Link::Manual);
    manualSession();
    monitorExistingLink();
    gameExit();

    QFile file(Log::path());
    assert(file.open(QIODevice::ReadOnly));
    const auto data=file.readAll();
    assert(!data.contains(executable.toUtf8()) && !data.contains(gamingPath.toUtf8()) &&
           !data.contains(base.toUtf8()) && !data.contains(owner.toUtf8()));
    assert(data.contains("\"game_start\"") && data.contains("\"restored\"") &&
           data.contains("\"spike\"") && data.contains("\"lost\""));
    for (const auto &line:data.split('\n')) {
        if (!line.isEmpty()) assert(QJsonDocument::fromJson(line).isObject());
    }
}
