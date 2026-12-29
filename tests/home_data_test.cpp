#include "home_data.hpp"
#include "curve.hpp"
#include <QCoreApplication>
#include <cassert>
#include <unistd.h>

using namespace ktc::home;

int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    const QByteArray stat="123 (one ) two) S 1 1 1 0 0 0 0 0 0 0 30 10 0 0 0 0 0 0 540 8000 3 0";
    const auto t=parseTask(stat,"read_bytes: 4096\nwrite_bytes: 8192\n",4096);
    assert(t && t->name=="one ) two" && t->birth==540 && t->ticks==40 && t->resident==12288);
    assert(t->reads==4096 && t->writes==8192);
    assert(!parseTask("123 (broken) S 1 2","",4096));
    assert(!parseTask(QByteArray(stat).replace("30 10","18446744073709551615 1"),"",4096));
    assert(!parseTask(QByteArray(stat).replace("8000 3","8000 18446744073709551615"),"",4096));
    assert(!parseTask(QByteArray(stat).replace(") S ",") Z "),"",4096));
    assert(!parseTask(stat,"",-1));
    assert(!parseTask(stat,"read_bytes: -1",4096)->reads);

    Snapshot a,b;
    a.stamp={1000000,1000000};
    a.cpus=2;a.clockHz=100;
    a.tasks[123]=*t;
    a.tasks[123].tcpKnown=true;
    a.tasks[123].connections.insert(7,{10,128,1000});
    b=a;
    b.stamp={3000000,3000000};
    auto &task=b.tasks[123];
    task.ticks=140;task.reads=8192;task.writes=8192;
    task.connections[7]={10,1152,5096};
    auto r=rows(a,b).first();
    assert(r.cpu==25. && r.read==2048. && r.write==0.);
    assert(r.download==512. && r.upload==2048.);
    ++task.connections[7].cookie;
    assert(!rows(a,b).first().upload);
    task.connections.clear();
    assert(!rows(a,b).first().download);
    auto later=b;
    later.stamp={5000000,5000000};
    const auto empty=rows(b,later).first();
    assert(empty.noTcp && !empty.download && !empty.upload);
    task.reads=12;
    assert(!rows(a,b).first().read);
    ++task.birth;
    assert(!rows(a,b).first().cpu && !rows(a,b).first().write);
    --task.birth;
    b.stamp.bootUs+=1000000;
    assert(!rows(a,b).first().cpu);
    b.stamp={6000000,6000000};
    assert(!rows(a,b).first().cpu);
    assert(!rows({},a).first().cpu);

    const auto disks=parseInventory(R"({"blockdevices":[
        {"kname":"zram0","type":"disk","size":12},
        {"kname":"nvme0n1","type":"disk","size":500,"children":[
          {"kname":"nvme0n1p1","type":"part","fstype":"vfat","mountpoints":["/boot/efi"]},
          {"kname":"nvme0n1p2","type":"part","fstype":"btrfs","mountpoints":["/home","/"],
           "uuid":"one","fssize":400,"fsused":123},
          {"kname":"nvme0n1p2","type":"part","fstype":"btrfs","mountpoints":["/home"],"uuid":"one"}]},
        {"kname":"sda","type":"disk","tran":"usb","disk-seq":13,"size":1000,"children":[
          {"kname":"sda1","type":"part","fstype":"ext4","size":999,"uuid":"clone","label":"USB","mountpoints":[null]}]},
        {"kname":"sdb","type":"disk","tran":"usb","disk-seq":14,"size":1000,"fstype":"ext4",
         "uuid":"clone","mountpoints":["/run/media/example"]},
        {"kname":"sdc","type":"disk","tran":"usb","size":1000,"fstype":"vfat","mountpoints":[]},
        {"kname":"sdd","type":"disk","tran":"usb","disk-seq":16,"size":1000,"fstype":"crypto_LUKS"},
        {"kname":"sde","type":"disk","tran":"usb","disk-seq":17,"size":1000,"fstype":"ext4","mountpoints":["/","/home"]}
    ]})");
    assert(disks.valid && disks.drives==1 && disks.usbDrives==5 && disks.volumes.size()==6);
    assert(disks.volumes[0].mount=="/" && disks.volumes[0].used==123 && disks.volumes[0].size==400);
    assert(disks.volumes[1].usb && disks.volumes[1].used<0 && disks.volumes[1].mount.isEmpty());
    assert(!disks.volumes[0].target);
    assert(disks.volumes[1].target->disk=="sda" && disks.volumes[1].target->sequence==13);
    assert(disks.volumes[2].target->disk=="sdb" && disks.volumes[2].target->sequence==14);
    for (int i:{3,4,5}) assert(!disks.volumes[i].target);
    assert(!parseInventory("{}").valid && !parseInventory("broken").valid);
    assert(parseInventory(R"({"blockdevices":[]})").valid);

    QJsonObject network{{"state","valid"},{"max_age_ms",3000},{"mono_us",1000000},{"rx_Bps",0}};
    QJsonObject row{{"mono_us",3900000},{"network",network}};
    int limit=ktc::curve::maxAgeMs;
    assert(liveNetwork(row,limit)["rx_Bps"]==0 && limit==100);
    limit=ktc::curve::maxAgeMs-100;
    assert(liveNetwork(row,limit).isEmpty());
    limit=ktc::curve::maxAgeMs;
    row["mono_us"]=900000;
    assert(liveNetwork(row,limit).isEmpty());
    row["mono_us"]=2000000;
    network["state"]="stale";row["network"]=network;
    assert(liveNetwork(row,limit).isEmpty());
    const auto live=collect();
    assert(live.stamp.valid() && live.tasks.contains(::getpid()));
}
