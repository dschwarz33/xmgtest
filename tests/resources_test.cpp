#include "resources.hpp"
#include "telemetry.hpp"
#include <QFile>
#include <QTemporaryDir>
#include <cassert>

int main() {
    QTemporaryDir temp;
    assert(temp.isValid());
    const auto root=temp.path();
    const auto put=[&](QString path,QByteArray data) {
        QFile f(root+"/"+path);
        assert(QDir().mkpath(QFileInfo(f).absolutePath()));
        assert(f.open(QIODevice::WriteOnly));
        assert(f.write(data)==data.size());
    };
    put("proc/meminfo","MemTotal: 8192 kB\nMemAvailable: 2048 kB\nSwapTotal: 0 kB\nSwapFree: 0 kB\n");
    put("proc/pressure/cpu","some avg10=7.25 avg60=6.00 total=54\nfull avg10=0.00");
    put("proc/pressure/io","some avg10=104");
    put("proc/stat","cpu 20 2 20 5 0 0 0 0 10 5");
    put("AC/type","Mains");
    put("AC/online","0");
    put("AC0/type","Mains");
    put("AC0/online","1");
    put("BAT/type","Battery");
    put("BAT/capacity","90");
    put("BAT/status","Full");
    ktc::SystemResources r(root+"/proc",root);
    QJsonObject row,states;
    r.append(row,states,false);
    assert(row["ram_total_mib"]==8 && row["ram_used_mib"]==6 && row["swap_used_mib"]==0);
    assert(row["psi_cpu_pct"]==7.25 && row["psi_memory_pct"].isNull());
    assert(states["psi_io_pct"]=="error" && states["psi_memory_pct"]=="unsupported");
    assert(row["ac_online"]==true && row["battery_pct"]==90 && row["battery_status"]=="Full");
    assert(row["cpu_pct"].isNull() && states["charge_limit_pct"]=="unsupported");
    put("BAT/charge_control_end_threshold","80");
    assert(r.supplyName(true)=="power_supply/AC0");
    put("AC0/online","2");
    put("BAT/capacity","-1");
    put("proc/stat","cpu 21 2 20 8 0 0 0 0 11 5");
    put("proc/meminfo","MemTotal: 8192 kB\nMemAvailable: 16384 kB\n");
    r.append(row,states,false);
    assert(row["cpu_pct"]==25 && row["ram_used_mib"].isNull());
    assert(row["ac_online"].isNull() && states["ac_online"]=="error" && row["battery_pct"].isNull());
    assert(row["charge_limit_pct"]==80);
    put("proc/stat","cpu 41 2 20 12 0 0 0 0");
    r.append(row,states,true);
    assert(row["cpu_pct"].isNull() && states["cpu_pct"]=="stale");
    auto cores=[&](const QByteArray &lines,bool resume=false) {
        put("proc/stat","cpu 50 2 21 55 1 0 0 0\n"+lines);
        r.append(row,states,resume);
        return row["core_pct"].toArray();
    };
    auto pct=cores("cpu0 5 0 0 1 0 0 0 0\ncpu2 4 0 5 1 0 0 0 0");
    assert(pct.size()==3 && pct.at(0).isNull() && pct.at(1).isNull() && pct.at(2).isNull());
    pct=cores("cpu2 5 0 6 2 1 0 0 0 80 50\ncpu0 5 0 0 2 0 0 0 0\ncpu500000 1 0 0 0 0 0 0 0");
    assert(pct.size()==3 && pct.at(0)==0 && pct.at(1).isNull() && pct.at(2)==50);
    pct=cores("cpu0 7 0 0 2 0 0 0 0\ncpu2 4 0 9 6 1 0 0 0");
    assert(pct.at(0)==100 && pct.at(2).isNull());
    pct=cores("cpu0 7 0 0 2 0 0 0 0\ncpu2 8 invalid 9 6 1 0 0 0");
    assert(pct.at(0).isNull() && pct.at(2).isNull());
    pct=cores("cpu2 8 0 9 6 1 0 0 0");
    assert(pct.at(2).isNull());
    pct=cores("cpu0 9 0 1 4 0 0 0 0\ncpu2 9 0 9 7 1 0 0 0");
    assert(pct.at(0).isNull() && pct.at(2)==50);
    pct=cores("cpu0 10 0 1 7 0 0 0 0",true);
    assert(pct.at(0).isNull());
    constexpr int processors=512;
    const auto manyCores=[&](int tick) {
        QByteArray lines;
        for (int i=0;i<processors;++i) {
            const auto count=QByteArray::number(1000000+tick);
            lines+="cpu"+QByteArray::number(i)+' '+count+" 0 124502 "+count+" 0 11764 6175 0 0 0\n";
        }
        return cores(lines,tick==0);
    };
    assert(manyCores(0).size()==processors);
    const auto all=manyCores(1);
    assert(all.size()==processors);
    for (const auto &value:all) assert(value==50);
    // A line longer than the storage bound cannot seed a later delta.
    const auto invalid=QByteArray("cpu0 1 2 3 4 5 6 7 8 ")+QByteArray(300,'0')+'\n';
    assert(cores(invalid).isEmpty());
    assert(cores("cpu0 10 10 10 10 10 10 10 10").at(0).isNull());
    QJsonObject stamps;
    const auto before=ktc::monotonicUs();
    r.append(row,states,false,&stamps);
    const auto after=ktc::monotonicUs();
    for (const auto &key:row.keys()) {
        assert(stamps.contains(key));
        assert(stamps[key].toInteger()>=before && stamps[key].toInteger()<=after);
    }
    assert(stamps["cpu_pct"]==stamps["core_pct"]);
    assert(ktc::expectedUnit("ac_online")=="bool" && ktc::expectedUnit("gpu_used_mib")=="MiB");
}
