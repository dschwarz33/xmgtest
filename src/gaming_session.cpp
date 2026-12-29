#include "gaming_session.hpp"
#include <cmath>
#include <utility>
#include <limits>

namespace ktc::gaming {
namespace {
bool identified(const Wifi &w) {
    return w.available && w.connected && w.eligible && !w.owner.isEmpty() &&
        !w.active.isEmpty() && w.active!="/" && !w.device.isEmpty() &&
        !w.profile.isEmpty() && !w.target.isEmpty() && w.gaming==(w.profile==w.target);
}
}
Step Session::block(Event reason) {
    state_=Phase::Blocked;
    owned_=false;
    return {reason};
}
bool Session::dispatched(QString path,qint64 bootMs) {
    if (!pending() || !expected_.isEmpty() || path.isEmpty() || path=="/" ||
        path==previous_ || bootMs<0) {
        (void)block(Event::Failed);
        return false;
    }
    expected_=std::move(path);
    requestedMs_=bootMs;
    return true;
}
Step Session::update(const Wifi &w,bool playing,qint64 bootMs) {
    if (state_==Phase::Blocked) {
        if (!playing) *this=Session{};
        return {};
    }
    if (state_==Phase::Waiting) {
        if (!playing) return {};
        if (bootMs<0 || !identified(w)) return block(Event::Unavailable);
        before_=w;
        previous_=w.active;
        if (w.gaming) {
            expected_=w.active;
            state_=Phase::Active;
            return {Event::AlreadyActive};
        }
        state_=Phase::Starting;
        return {Event::Activate,Action::Switch};
    }
    retiring_=retiring_ || !playing;
    if (bootMs<0 || !w.available || w.owner!=before_.owner) return block(Event::Lost);
    if (pending()) {
        if (expected_.isEmpty() || bootMs<requestedMs_ ||
            bootMs-requestedMs_>=limits::transition.count()) return block(Event::Failed);
        if (!w.connected) {
            if ((!w.active.isEmpty() && w.active!="/" && w.active!=previous_ &&
                 w.active!=expected_) || (!w.device.isEmpty() && w.device!=before_.device))
                return block(Event::Conflict);
            return {};
        }
        if (w.active==previous_ && w.device==before_.device) return {};
        if (w.active!=expected_ || w.device!=before_.device) return block(Event::Conflict);
        if (state_==Phase::Returning) {
            if (!identified(w) || w.profile!=before_.profile || w.gaming) return block(Event::Conflict);
            *this=Session{};
            return {Event::Restored};
        }
        if (!identified(w) || !w.gaming || w.profile!=before_.target) return block(Event::Conflict);
        state_=Phase::Active;
        owned_=true;
        if (!retiring_) return {Event::Active};
    }
    if (!w.connected) return block(Event::Lost);
    if (!identified(w) || w.active!=expected_ || !w.gaming || w.device!=before_.device ||
        w.profile!=before_.target) return block(Event::Conflict);
    if (!retiring_) return {};
    if (!owned_) {
        *this=Session{};
        return {};
    }
    state_=Phase::Returning;
    previous_=std::exchange(expected_,{});
    owned_=false;
    return {Event::Restore,Action::Restore};
}

void Timeline::reset(qint64 bootMs,qint64 scanMs) {
    *this=Timeline{};
    began_=bootMs;
    metrics_.scanKnown=scanMs>=0 && scanMs<=bootMs;
    // Seed with the last historical scan. Never report it as a new event.
    if (metrics_.scanKnown) metrics_.lastScanMs=scanMs;
}
QList<Entry> Timeline::observe(qint64 now,qint64 utc,qint64 scan,
                               const QList<netdiag::GatewayReply> &replies) {
    QList<Entry> entries;
    if (began_<0 || now<began_ || utc<0) return entries;
    auto &m=metrics_;
    const auto fresh=[&](qint64 t){return t>=began_ && t<=now && now-t<=limits::fresh.count();};
    const auto pair=[&] {
        if (!m.scans || !fresh(m.lastScanMs) || !fresh(spike_) || spike_<=paired_ ||
            std::abs(m.lastScanMs-spike_)>limits::nearby.count()) return;
        ++m.nearby;
        paired_=spike_;
        entries.append({Level::Warning,Event::Overlap,utc-(now-std::max(spike_,m.lastScanMs)),peakMs_});
    };
    m.scanKnown=scan>=0 && scan<=now && scan>=m.lastScanMs;
    if (m.scanKnown && scan>m.lastScanMs) {
        m.lastScanMs=scan;
        if (fresh(scan)) {
            ++m.scans;
            entries.append({Level::Info,Event::Scan,utc-(now-scan)});
            pair();
        }
    }
    for (const auto &reply:replies) {
        if (!fresh(reply.bootMs) || reply.bootMs<=m.lastReplyMs ||
            !std::isfinite(reply.latencyMs) || reply.latencyMs<0 ||
            reply.latencyMs>std::numeric_limits<int>::max()) continue;
        m.lastReplyMs=reply.bootMs;
        m.latencyMs=reply.latencyMs;
        if (m.latencyMs>limits::spikeMs) {
            ++m.spikes;
            spike_=reply.bootMs;
            peakMs_=int(std::lround(m.latencyMs));
            entries.append({Level::Warning,Event::Spike,utc-(now-spike_),peakMs_});
            pair();
        }
    }
    return entries;
}
}
