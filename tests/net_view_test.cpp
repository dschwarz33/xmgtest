#include "net_address.h"
#include "net_view.hpp"
#include "sampleclock.hpp"
#include <QApplication>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <cassert>

using namespace ktc::netdiag;

namespace {
QString shown(const NetworkView &view) {
    QStringList lines;
    for (const auto *label:view.findChildren<QLabel*>())
        if (label->isVisible()) lines<<label->text();
    return lines.join('\n');
}
QMessageBox *prompt(const NetworkView &view) {
    for (auto *widget:view.findChildren<QMessageBox*>()) if (widget->isVisible()) return widget;
    return nullptr;
}
QJsonObject sample(qint64 stamp,const QString &phase,qint64 command) {
    return {{"mono_us",stamp},{"session_id","simulated"},{"time","2026-12-16T10:00:00.000Z"},
        {"network",QJsonObject{{"mono_us",stamp},{"phase",phase},{"state","valid"},
            {"type","wifi"},{"strength_pct",71},{"gateway_known",true},{"rx_Bps",1234},
            {"frequency_mhz",5500},{"bitrate_mbps",700},{"command",command},{"segment",1},
            {"test",QJsonObject{{"mono_us",stamp},{"segment",1}}}}}};
}
}

int main(int argc,char **argv) {
    QApplication app(argc,argv);
    for (const auto *valid:{"192.0.2.1","2001:db8::7","fe80::1%3"}) assert(validReference(valid));
    for (const auto *invalid:{"","192.0.2.1 ","127.1","example.invalid","192.0.2.1,192.0.2.2","192.0.2.1/24",
         "0.0.0.0","255.255.255.255","224.0.0.1","::","ff02::1","fe80::1","fe80::1%eth0",
         "fe80::1%0","2001:db8::1%1","::ffff:192.0.2.1"}) assert(!validReference(invalid));
    NetworkView v;
    auto *start=v.findChild<QPushButton*>("netStart");
    auto *stop=v.findChild<QPushButton*>("netStop");
    auto *ref=v.findChild<QLineEdit*>("netReference");
    auto *mark=v.findChild<QPushButton*>("netMark");
    assert(start && stop && ref && mark);
    v.show();
    v.setControl(true);
    const QString gateway="192.0.2.1",target="2001:db8::7";
    v.setGateway(gateway,1);
    int starts=0,stops=0,marks=0;
    QObject::connect(&v,&NetworkView::startRequested,&v,[&](quint64 epoch,QString gw,QString endpoint) {
        ++starts;
        assert(epoch==1 && gw==gateway && endpoint==target);
        start->click();
        v.accepted(true,1);
    });
    QObject::connect(&v,&NetworkView::stopRequested,&v,[&] {
        ++stops;
        stop->click();
        v.accepted(true,2);
    });
    QObject::connect(&v,&NetworkView::markRequested,&v,[&]{++marks;});
    auto now=ktc::sample_clock::readUs(CLOCK_MONOTONIC)-500000;
    assert(!start->isEnabled());
    v.updateSample(sample(now,"idle",0));
    assert(start->isEnabled() && shown(v).contains("71 %") && shown(v).contains("5500 MHz"));
    assert(shown(v).contains("1,2 kB/s") && shown(v).contains("700,0 Mbit/s"));
    ref->setText(gateway);
    assert(!start->isEnabled());
    ref->setText(target);
    start->click();
    auto *first=prompt(v);
    assert(first && first->text().contains(gateway) && first->text().contains(target));
    assert(!start->isEnabled() && !stop->isEnabled());
    v.setGateway("192.0.2.2",2);
    assert(!prompt(v) && !start->isEnabled() && !starts);
    v.setGateway(gateway,1);
    start->click();
    prompt(v)->button(QMessageBox::Cancel)->click();
    assert(start->isEnabled() && !starts);
    start->click();
    prompt(v)->button(QMessageBox::Yes)->click();
    assert(!start->isEnabled() && stop->isEnabled() && stop->text().contains("zurückziehen") && starts==1);
    v.updateSample(sample(++now,"idle",0));
    assert(!start->isEnabled());
    v.updateSample(sample(++now,"running",1));
    assert(stop->isEnabled() && !start->isEnabled());
    stop->click();
    v.updateSample(sample(++now,"running",1));
    assert(!stop->isEnabled() && !start->isEnabled() && stops==1);
    v.updateSample(sample(++now,"idle",2));
    assert(!stop->isEnabled() && start->isEnabled());
    v.updateSample(sample(now-1,"running",1));
    assert(!stop->isEnabled() && start->isEnabled());
    v.updateSample(sample(++now,"running",1));
    assert(!stop->isEnabled());
    v.updateSample(sample(++now,"idle",2));
    mark->click();
    assert(marks==1);
    v.setControl(false);
    assert(!start->isVisible() && !shown(v).contains(gateway));
    v.setReplay(true);
    v.setControl(true);
    v.updateSample({{"mono_us",1}});
    assert(!start->isVisible() && shown(v).contains("Keine Netzwerkdaten"));
    auto old=sample(10000000,"running",1);
    auto network=old["network"].toObject();
    network["events"]=QJsonArray{"roam"};
    network["test"]=QJsonObject{{"gateway",QJsonObject{{"timeouts",2},{"unanswered",2},{"decided",2},{"late",0},{"on_time",0}}},
                                 {"reference",QJsonObject{{"last_age_ms",100},{"decided",4},{"unanswered",1},{"echo_loss_pct",25},{"last_ms",5.0},{"last_us",9900000}}}};
    for (const auto &[code,explanation]:std::initializer_list<std::pair<QString,QString>>{
        {"both","Gemeinsamer Weg"},{"reference","weiterer Übertragungsweg"},
        {"silent","Gateway liefert keine"},{"delayed","Zeitliche Zuordnung eingeschränkt"},
        {"frame","Keine gleichzeitige Netzauffälligkeit"},{"local","Lokales Verbindungsereignis"}}) {
        network["hint"]=code;
        old["network"]=network;
        v.updateSample(old);
        assert(shown(v).contains(explanation) && shown(v).contains("Keine Echo-Antwort"));
        assert(shown(v).contains("Paketverlust (Echo) 25,0 %") && shown(v).contains("1/4 ohne Antwort"));
        assert(shown(v).contains("2/2 ohne Antwort") && !shown(v).contains("100,0 %"));
        assert(shown(v).contains("Zugangspunkt gewechselt") && shown(v).contains("5,0 ms"));
    }
    auto backlog=old;
    backlog["time"]=QString{};
    backlog["network_events"]=QJsonArray{QJsonObject{{"code","disconnect"},{"at",8000000}},
                                         QJsonObject{{"code","connect"},{"at",9000000}}};
    v.replayRange({backlog});
    assert(shown(v).contains("9000 ms   Verbunden"));
    assert(!v.grab().isNull());
    old["cpu_c"]=51;
    old["cpu_mhz"]=5000;
    old["gpu_c"]=54;
    old["worst_ms"]=55;
    v.replayRange({sample(1,"idle",0),old});
    assert(shown(v).contains("5000,0 MHz") && shown(v).contains("55,0 ms") && !start->isVisible());
    for (const auto *label:v.findChildren<QLabel*>())
        if (label->text().contains("Frist überschritten"))
            assert(label->minimumHeight()>=label->sizeHint().height());
    v.replayRange({});
    assert(!shown(v).contains("5000,0 MHz") && !shown(v).contains("Zugangspunkt gewechselt"));
    v.setReplay(false);
    v.setControl(true);
    v.setGateway(gateway,1);
    v.updateSample(sample(ktc::sample_clock::readUs(CLOCK_MONOTONIC)-4000000,"idle",2));
    assert(!start->isEnabled() && shown(v).contains("veraltet"));
    assert(starts==1 && stops==1);

    // The disappearance of the link revokes the open confirmation. A tunnel
    // without a gateway allows only a separately selected reference.
    auto stamp=ktc::sample_clock::readUs(CLOCK_MONOTONIC)-100000;
    v.updateSample(sample(stamp,"idle",2));
    start->click();
    assert(prompt(v));
    auto disconnected=sample(++stamp,"idle",2);
    auto link=disconnected["network"].toObject();
    link["state"]="offline";
    link["events"]=QJsonArray{"disconnect"};
    disconnected["network"]=link;
    v.updateSample(disconnected);
    assert(!prompt(v) && !start->isEnabled() && shown(v).contains("unterbrochen"));
    v.setGateway({},1);
    auto tunnel=sample(++stamp,"idle",2);
    link=tunnel["network"].toObject();
    link["type"]="vpn";
    link["gateway_known"]=false;
    tunnel["network"]=link;
    v.updateSample(tunnel);
    assert(!start->isEnabled() && shown(v).contains("Tunnel"));
    ref->setText(target);
    assert(start->isEnabled());
    start->click();
    assert(prompt(v)->text().contains(target) && !prompt(v)->text().contains(gateway));
    v.setControl(false);
    assert(!prompt(v) && starts==1 && stops==1);

    // A withdrawal has its own command ID and must win over late start status.
    NetworkView second;
    second.show();
    second.setControl(true);
    second.setGateway(gateway,1);
    auto *begin=second.findChild<QPushButton*>("netStart");
    auto *end=second.findChild<QPushButton*>("netStop");
    int requested=0,cancelled=0;
    QObject::connect(&second,&NetworkView::startRequested,&second,[&] {
        ++requested;
        second.accepted(requested>1,1);
    });
    QObject::connect(&second,&NetworkView::stopRequested,&second,[&] {
        ++cancelled;
        second.accepted(true,2);
    });
    second.updateSample(sample(++stamp,"idle",0));
    begin->click();
    prompt(second)->button(QMessageBox::Yes)->click();
    assert(begin->isEnabled() && !end->isEnabled());
    begin->click();
    prompt(second)->button(QMessageBox::Yes)->click();
    end->click();
    end->click();
    assert(requested==2 && cancelled==1 && !begin->isEnabled() && !end->isEnabled());
    second.updateSample(sample(++stamp,"running",1));
    assert(!begin->isEnabled() && !end->isEnabled());
    second.updateSample(sample(++stamp,"idle",2));
    assert(begin->isEnabled() && !end->isEnabled());
}
