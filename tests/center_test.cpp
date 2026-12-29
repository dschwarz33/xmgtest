#include "center_shell.hpp"
#include "center_art.hpp"
#include "home_view.hpp"
#include "language.hpp"
#include <QApplication>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMenu>
#include <QFileInfo>
#include <QLocale>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QSemaphore>
#include <QTabBar>
#include <QTableView>
#include <atomic>
#include <cassert>
#include <cmath>

using namespace ktc;
using namespace ktc::center;

namespace {
// Fixed examples for offscreen tests and documentation. No host paths,
// program names or measured traffic are needed for the screenshot.
std::atomic<bool> secondMounted=false;
QSemaphore usbStarted,usbContinue;
std::atomic<int> usbActions=0;
std::atomic<int> stops=0;
home::StopResult stopExample(const QList<home::Target> &targets) {
    assert(targets.size()==2 && targets.at(0).pid==104 && targets.at(1).pid==105);
    ++stops;
    return {2};
}
home::Inventory drives() {
    return {2,2,{{"System","nvme0n1p2","/",2'000'000'000'000,632'000'000'000,false},
                 {"Spiele","nvme1n1","/games",4'000'000'000'000,2'418'000'000'000,false},
                 {"USB Stick","sda1","/media/example",128'000'000'000,32'000'000'000,true,
                  home::UsbIdentity{"sda","one","ext4",12}},
                 {"Backup","sdb1",secondMounted?"/media/backup":"",64'000'000'000,-1,true,
                  home::UsbIdentity{"sdb","two","vfat",13}}},true};
}
home::usb::Result changeStick(const home::Volume &selected) {
    assert(selected.usb && selected.device=="sdb1" && selected.target->sequence==13);
    ++usbActions;
    usbStarted.release();
    assert(usbContinue.tryAcquire(1,5000));
    if (!selected.mount.isEmpty()) return home::usb::Result::Busy;
    secondMounted=true;
    return home::usb::Result::Mounted;
}
void checkUsb(Shell &shell,home::View &view) {
    const auto find=[&](const QString &operation) -> QPushButton* {
        for (auto *button:shell.findChildren<QPushButton *>("square")) {
            if (button->property("usbAction").toString()==operation &&
                button->accessibleName().contains("sdb1")) return button;
        }
        return nullptr;
    };
    auto *mount=find("mount");
    assert(mount && !mount->icon().isNull() && mount->isEnabled() && !find("eject"));
    mount->click();
    assert(usbStarted.tryAcquire(1,5000));
    assert(view.usbBusy() && !mount->isEnabled());
    mount->click();
    assert(shell.go("gamermode"));
    view.visible(true);
    assert(shell.go("dashboard"));
    view.visible(true);
    usbContinue.release();

    const auto waitForRefresh=[&] {
        QEventLoop loop;
        QTimer poll;
        QObject::connect(&poll,&QTimer::timeout,&loop,[&]{
            auto *eject=find("eject");
            if (!view.usbBusy() && eject && eject->isEnabled()) loop.quit();
        });
        poll.start(20);
        QTimer::singleShot(5000,&loop,&QEventLoop::quit);
        loop.exec();
        assert(!view.usbBusy() && find("eject") && find("eject")->isEnabled());
    };
    waitForRefresh();
    assert(usbActions==1 && !find("mount"));
    auto *notice=shell.findChild<QLabel *>("usbNotice");
    assert(notice && notice->text().contains("Backup") && notice->text().endsWith("Eingehängt."));
    find("eject")->click();
    assert(usbStarted.tryAcquire(1,5000));
    usbContinue.release();
    waitForRefresh();
    assert(usbActions==2 && notice->text().contains("in Benutzung"));
}
home::Snapshot programs() {
    home::Snapshot s;
    s.stamp=sample_clock::currentStamp();
    s.cpus=32;s.clockHz=100;
    static const auto start=s.stamp.monoUs;
    const auto seconds=(s.stamp.monoUs-start)/1'000'000.;
    const auto add=[&](int pid,QString name,double cpu,double mib,int rx,int tx,int read,int write) {
        auto &task=s.tasks[pid];
        task.name=name;task.birth=pid;task.resident=mib*1024*1024;
        task.ticks=quint64(seconds*cpu*s.clockHz*s.cpus/100);
        task.reads=quint64(read*seconds);task.writes=quint64(write*seconds);
        task.tcpKnown=true;
        task.connections.insert(pid,{1,quint64(rx*seconds),quint64(tx*seconds)});
    };
    add(101,"Rally",21.2,7400,24000,8500,3800000,35200);
    add(102,"Steam",5.1,805,11700000,283000,1800000,12900000);
    add(103,"Discord",2.4,415,96000,18000,0,12400);
    add(104,"Firefox",1.3,1240,210000,104000,224000,18000);
    add(105,"Firefox",0.6,610,108000,64000,56000,24000);
    add(106,"Dolphin",0.2,187,0,0,67000,0);
    return s;
}
void checkHome(Shell &shell,home::View &view,const QString &output) {
    shell.setHost({{"sku","XNE16A25"},{"cpu","AMD Ryzen 9 9955HX3D 16-Core Processor"},
                   {"gpu","NVIDIA GeForce RTX 5090 Laptop GPU"}});
    shell.live("Leistung","19:42:16");
    auto *record=new QPushButton(icon(Icon::Record,QColor("#70e3bf")),"Messung");
    shell.addAction(record);
    QJsonObject data{{"cpu_pct",34},{"gpu_pct",87},{"cpu_mhz",4710},{"gpu_mhz",2235},
                     {"cpu_w",47.5},{"gpu_w",139.2},{"ram_total_mib",62000}};
    QJsonObject network{{"state","valid"},{"max_age_ms",3000},{"type","wifi"},{"tx_Bps",480000}};
    for (int i=0;i<=60;++i) {
        const auto us=1'000'000+i*500'000;
        data["mono_us"]=us;data["elapsed_ms"]=i*500;
        data["cpu_c"]=67+3*std::sin(i*.28)+1.2*std::sin(i*.85)+.7*std::cos(i*2.7);
        data["gpu_c"]=59+std::sin(i*.32)+i*.09+.4*std::sin(i*1.1);
        data["ram_used_mib"]=21600+std::sin(i*.43)*110+i*34+33*std::cos(i*1.9);
        network["mono_us"]=us;
        network["rx_Bps"]=10'500'000+2'500'000*std::sin(i*.66)+600'000*std::cos(i*1.8);
        data["network"]=network;
        view.samples(data);
    }
    view.show(data,network,{{"mode","off"}},"Leistung",{"Rally",true,false});
    assert(shell.findChild<QLabel *>("badge")->text()=="Aktiv");
    auto *table=shell.findChild<QScrollArea *>("dashboard")->findChild<QTableView *>("tasks");
    auto *model=table->model();
    QEventLoop loop;
    QObject::connect(model,&QAbstractItemModel::modelReset,&loop,[&]{
        if (model->rowCount()==5 && model->index(0,1).data().toString()!="—") loop.quit();
    });
    QTimer::singleShot(8000,&loop,&QEventLoop::quit);
    view.visible(true);
    loop.exec();
    assert(model->index(0,0).data()=="Rally" && model->index(3,0).data()=="Firefox (2)");
    assert(shell.findChildren<QProgressBar *>("usage").size()==3);
    QCoreApplication::processEvents();
    if (!output.isEmpty()) assert(shell.grab().save(output,"PNG"));
    assert(shell.go("processes"));
    auto *search=shell.findChild<QLineEdit *>("processSearch");
    search->setText("105");
    auto *tableAll=shell.findChild<QScrollArea *>("processes")->findChild<QTableView *>("tasks");
    auto *matches=static_cast<home::Tasks *>(tableAll->model());
    assert(matches->rowCount()==1 && matches->index(0,0).data()=="Firefox");
    auto *stop=shell.findChild<QPushButton *>("stopTask");
    assert(!stop->isEnabled());
    tableAll->selectRow(0);
    assert(stop->isEnabled() && matches->selection().size()==1);
    search->clear();
    assert(matches->rowCount()==5 && matches->matches()==6 && !stop->isEnabled());
    search->setText("Firefox");
    assert(matches->rowCount()==1 && matches->index(0,7).data()=="—");
    matches->toggle(0);
    assert(matches->rowCount()==3);
    tableAll->selectRow(0);
    assert(stop->text()=="Gruppe beenden" && matches->selection().size()==2);
    search->clear();
    assert(matches->rowCount()==7 && matches->selection().size()==2);
    QCoreApplication::processEvents();
    const auto path=QFileInfo(output).absolutePath();
    if (!output.isEmpty()) assert(shell.grab().save(path+"/Processes.png","PNG"));
    const auto context=[&](int row,const QString &text) {
        tableAll->customContextMenuRequested(tableAll->visualRect(matches->index(row,2)).center());
        auto *menu=qobject_cast<QMenu *>(QApplication::activePopupWidget());
        assert(menu && menu->actions().first()->text()==text);
        menu->hide();
        return menu->actions().first();
    };
    const int group=tableAll->selectionModel()->selectedRows().first().row();
    auto *single=context(group+1,"Prozess beenden");
    assert(matches->selection().size()==1);
    single->trigger();
    auto *singleBox=qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
    assert(singleBox && singleBox->text().contains("PID 104"));
    singleBox->reject();
    auto *groupAction=context(group,"Gruppe beenden");
    assert(matches->selection().size()==2);
    tableAll->selectRow(0);
    groupAction->trigger();
    assert(!view.actionBusy() && !stops);
    context(group,"Gruppe beenden")->trigger();
    auto *groupBox=qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
    assert(groupBox && groupBox->detailedText().contains("104, 105"));
    groupBox->reject();
    const auto ask=[&] {
        stop->click();
        assert(view.actionBusy() && !stop->isEnabled());
        stop->click();
        auto *dialog=qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        assert(dialog && dialog->detailedText().contains("104, 105"));
        return dialog;
    };
    const auto accept=[](QMessageBox *dialog) {
        for (auto *button:dialog->buttons())
            if (dialog->buttonRole(button)==QMessageBox::DestructiveRole) {button->click();return;}
        assert(false);
    };
    ask()->reject();
    assert(!view.actionBusy() && stops==0);
    auto *old=ask();
    search->setText("105");
    accept(old);
    assert(!view.actionBusy() && stops==0);
    search->setText("Firefox");
    tableAll->selectRow(0);
    accept(ask());
    QEventLoop stopped;
    QObject::connect(matches,&QAbstractItemModel::modelReset,&stopped,[&]{if (!view.actionBusy()) stopped.quit();});
    QTimer::singleShot(5000,&stopped,&QEventLoop::quit);
    stopped.exec();
    assert(!view.actionBusy() && stops==1);
    assert(shell.go("update"));
    QCoreApplication::processEvents();
    if (!output.isEmpty()) assert(shell.grab().save(path+"/Update.png","PNG"));
    assert(shell.go("dashboard"));
    checkUsb(shell,view);
}
}
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    app.setStyle("Fusion");
    app.setWindowIcon(QIcon(":/assets/keytempcontrol.svg"));
    QLocale::setDefault(QLocale(QLocale::German));
    app.setStyleSheet(styleSheet());
    home::Tasks list(false),compact(true);
    const QList<home::Row> tasks{{10,"Browser",400,5.,64.,100.,512.,16.},
                                 {12,"Browser",200,2.,{},0.,0.,16.},
                                 {13,"Editor",300,6.,0.,0.,0.,0.}};
    list.refresh(tasks);
    compact.refresh(tasks);
    const auto at=[](const auto &model,int row,int col) {
        return model.data(model.index(row,col),Qt::DisplayRole).toString();
    };
    assert(compact.rowCount()==2 && list.rowCount()==2);
    assert(at(compact,0,0)=="Browser (2)" && at(compact,0,3)=="—");
    auto noSocket=tasks[1];
    noSocket.noTcp=true;
    noSocket.upload.reset();
    for (const auto &group:{QList{noSocket,tasks[0]},QList{tasks[0],noSocket}}) {
        compact.refresh(group);
        assert(at(compact,0,3)=="64 B/s" && at(compact,0,4)=="100 B/s");
    }
    assert(at(list,0,0)=="Browser (2)" && at(list,0,1).startsWith("7,0"));
    list.toggle(0);
    assert(list.rowCount()==4 && at(list,1,7)=="10" && at(list,2,7)=="12");
    list.sort(2,Qt::DescendingOrder);
    assert(at(list,0,0)=="Browser (2)");
    list.filter("EDITOR");
    assert(list.rowCount()==1 && at(list,0,7)=="13");
    list.filter("12");
    assert(list.rowCount()==1 && at(list,0,0)=="Browser");
    list.filter("missing");
    assert(list.rowCount()==0);
    list.filter({});
    assert(list.rowCount()==4);
    {
        std::unique_ptr<QTableView> table(list.table());
        table->selectRow(1);
        assert(list.selection().size()==1);
        list.sort(7,Qt::DescendingOrder);
        assert(list.selection().first().pid==10);
        auto recycled=tasks;
        ++recycled.first().birth;
        list.refresh(recycled);
        assert(list.selection().isEmpty());
    }

    for (bool english:{false,true}) {
        ui::english=english;
        Shell shell;
        auto *view=new home::View(&shell,{programs,drives,changeStick,stopExample});
        shell.add(Group::Dashboard,"dashboard","Home",view->dashboard());
        shell.add(Group::Dashboard,"processes","Prozesse",view->processes());
        shell.add(Group::Dashboard,"update","Update",view->updates());
        shell.add(Group::Gamer,"gamermode","Übersicht",view->gamer());
        shell.add(Group::Gamer,"gaming","Netzwerk",new QWidget);
        shell.add(Group::Diagnostics,"diagnostics","Live",new QWidget);
        shell.add(Group::Diagnostics,"system","System",new QWidget);
        shell.add(Group::Benchmark,"benchmark","Benchmark",new QWidget);
        shell.add(Group::Oasis,"oasis","OASIS",new QWidget);
        shell.add(Group::Settings,"settings","Einstellungen",new QWidget);
        assert(shell.go("dashboard"));
        shell.resize(1280,900);
        shell.show();
        app.processEvents();
        const auto buttons=shell.findChildren<QPushButton *>("nav");
        assert(buttons.size()==6 && buttons.first()->isChecked());
        auto *benchmark=buttons[int(Group::Benchmark)];
        assert(benchmark->accessibleName()=="Benchmark" && !benchmark->icon().isNull());
        assert(shell.go("system"));
        benchmark->click();
        assert(shell.current()=="benchmark" && shell.findChild<QLabel *>("pageTitle")->text()=="Benchmark");
        buttons[int(Group::Diagnostics)]->click();
        assert(shell.current()=="system");
        assert(shell.go("dashboard"));
        auto *configure=shell.findChild<QPushButton *>("configure");
        assert(configure && configure->isVisible());
        configure->click();
        assert(shell.current()=="gamermode" && buttons[1]->isChecked());
        assert(shell.go("gaming"));
        buttons[0]->click();
        assert(shell.current()=="dashboard");
        buttons[1]->click();
        assert(shell.current()=="gaming");
        assert(shell.go("processes") && shell.findChild<QLineEdit *>("processSearch")->isVisible());
        assert(shell.go("settings") && !shell.go("invalid") && shell.current()=="settings");
        buttons[0]->click();
        assert(shell.current()=="processes");
        assert(shell.go("dashboard"));
        view->show({{"cpu_c",53.5},{"gpu_c",42.0},{"ram_used_mib",256},{"ram_total_mib",1024}},
                   {{"type","wifi"},{"rx_Bps",1200000},{"tx_Bps",16000}},{{"mode","off"}},"Profile",{{},false,true});
        auto *badge=shell.findChild<QLabel *>("badge");
        assert(badge->text()==(english?"Ready":"Bereit"));
        const auto meters=shell.findChildren<QLabel *>("reading");
        assert(meters.size()==4 && meters[2]->text()=="25" && meters[3]->text().startsWith("↓ "));
        view->show({},{},{{"mode","off"}},{},{});
        assert(badge->text()==(english?"Off":"Aus"));
        for (auto *meter:meters) assert(meter->text()=="—");
        view->show({},{},{{"mode","automatic"},{"fresh",false}},{},{});
        assert(badge->text()==(english?"Unconfirmed":"Unbestätigt"));
        shell.resize(900,640);
        app.processEvents();
        assert(buttons.first()->text().isEmpty() && !buttons.first()->accessibleName().isEmpty());
        assert(shell.go("benchmark") && benchmark->isChecked() && benchmark->text().isEmpty());
        assert(shell.go("dashboard"));
        shell.resize(1280,900);
        app.processEvents();
        assert(!buttons.first()->text().isEmpty());
        if (!english) checkHome(shell,*view,argc==3 && app.arguments()[1]=="--example"?app.arguments()[2]:QString{});
        view->visible(true);
        view->visible(false);
        view->shutdown();
        app.processEvents();
        for (auto *table:shell.findChildren<QTableView *>("tasks")) assert(!table->model()->rowCount());
    }
}
