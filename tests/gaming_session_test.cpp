#include "gaming_session.hpp"
#include <cassert>
#include <limits>
using namespace ktc::gaming;
namespace {
Wifi base() {
    Wifi w;
    w.available=w.connected=w.eligible=true;
    w.owner=":1.101";
    w.device="/device";
    w.active="/active";
    w.profile="/settings/base";
    w.target="/settings/game";
    return w;
}
Wifi active() {
    auto w=base();
    w.profile=w.target;
    w.active="/game";
    w.gaming=true;
    return w;
}
Session requested() {
    Session s;
    assert(s.update(base(),true,100).action==Action::Switch && !s.owns());
    assert(s.dispatched("/game",110));
    return s;
}
Session live() {
    auto s=requested();
    auto transition=base();
    transition.active="/";
    transition.connected=false;
    assert(s.update(transition,true,120).action==Action::None && !s.owns());
    assert(s.update(base(),true,130).action==Action::None && s.pending());
    assert(s.update(active(),true,140).event==Event::Active && s.owns());
    return s;
}
void ownership() {
    Session manual;
    assert(manual.update(active(),true,1).event==Event::AlreadyActive && !manual.owns());
    assert(manual.update(active(),false,2).action==Action::None);
    assert(manual.phase()==Phase::Waiting);
    auto s=live();
    assert(s.original()==base().profile);
    assert(s.update(active(),false,150).action==Action::Restore);
    assert(s.dispatched("/back",160));
    assert(s.update(active(),false,170).action==Action::None && s.pending());
    auto back=base();
    back.active="/back";
    assert(s.update(back,false,180).event==Event::Restored && !s.pending());
    auto withdrawn=requested();
    assert(withdrawn.update(base(),false,130).action==Action::None);
    assert(withdrawn.update(active(),false,140).action==Action::Restore);
    auto expired=requested();
    assert(expired.update(active(),true,110+limits::transition.count()).event==Event::Failed);
    assert(!expired.owns());
    auto req=requested();
    auto other=active();
    other.active="/foreign";
    assert(req.update(other,true,150).event==Event::Conflict);
    auto lost=live();
    assert(lost.update({},true,155).event==Event::Lost && !lost.owns());
    assert(lost.update(base(),true,156).action==Action::None);
    assert(lost.update(base(),false,157).action==Action::None);
    assert(lost.update(base(),true,160).action==Action::Switch);
    assert(!lost.dispatched({},161) && lost.phase()==Phase::Blocked);
    for (auto field:{&Wifi::owner,&Wifi::profile,&Wifi::target,&Wifi::device,&Wifi::active}) {
        auto changed=active();
        changed.*field="/different";
        auto session=live();
        assert(session.update(changed,false,160).action==Action::None && !session.owns());
    }
    auto invalid=base();
    invalid.eligible=false;
    Session refused;
    assert(refused.update(invalid,true,1).event==Event::Unavailable);
    assert(refused.update(base(),true,2).action==Action::None);
}
void counters() {
    Timeline t;
    t.reset(100,100);
    assert(t.observe(100,100,100,{{100,65}}).size()==1);
    assert(t.metrics().spikes==1 && t.metrics().scans==0 && t.metrics().nearby==0);
    t.reset(10000,9950);
    auto e=t.observe(10100,100000,9950,{{10030,34.2},{10040,20.0},{10050,0.0}});
    assert(e.size()==1 && e.first().event==Event::Spike);
    assert(e.first().utcMs==99930 && t.metrics().latencyMs==0);
    e=t.observe(10600,100500,10500,{{10030,34.2}});
    assert(e.size()==2 && e.first().event==Event::Scan && e.back().event==Event::Overlap);
    assert(t.observe(10601,100501,10500,{}).isEmpty());
    e=t.observe(11510,101410,10500,{{11500,51.25}});
    assert(e.size()==2 && e.last().event==Event::Overlap);
    assert(t.metrics().spikes==2 && t.metrics().nearby==2 && t.metrics().scans==1);
    e=t.observe(13000,102900,12900,{{13001,80},{12980,-1},{12990,std::numeric_limits<double>::quiet_NaN()}});
    assert(e.size()==1 && e.first().event==Event::Scan);
    assert(t.observe(19000,108900,-1,{{13000,84}}).isEmpty() && !t.metrics().scanKnown);
    // Both replies may predate the next NetworkManager observation.
    t.reset(20000,19990);
    (void)t.observe(21500,60000,19990,{{20500,35},{21500,55}});
    e=t.observe(21900,60400,21000,{});
    assert(t.metrics().spikes==2 && t.metrics().nearby==2 && t.metrics().scans==1);
    assert(e.size()==3 && e[1].event==Event::Overlap && e[1].valueMs==35 &&
           e[2].event==Event::Overlap && e[2].valueMs==55);
    // A second nearby scan cannot pair the same reply a second time.
    (void)t.observe(22100,60600,22000,{{21500,55}});
    assert(t.metrics().nearby==2);
    // Conversely, an older scan may be the only match for a delayed reply.
    t.reset(22000,-1);
    (void)t.observe(22400,61000,22300,{});
    (void)t.observe(23900,62500,23800,{{22500,31}});
    assert(t.metrics().scans==2 && t.metrics().nearby==1);
    t.reset(24000,-1);
    assert(t.observe(24001,109000,23999,{{23995,60}}).isEmpty());
    assert(t.metrics().nearby==0 && t.metrics().lastReplyMs<0);
}
}
int main() {ownership();counters();}
