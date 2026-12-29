#include "resources.hpp"
#include "telemetry.hpp"
#include <QDir>
#include <QFile>
#include <QMap>
#include <array>
#include <bitset>
#include <charconv>
#include <string_view>
#include <cmath>
#include <limits>

namespace ktc {
namespace {
constexpr int maxProcBytes=16*1024;
constexpr double kibPerMiB=1024.;
constexpr int percent=100;
constexpr auto rescanUs=30*usPerSecond;
QByteArray read(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly|QIODevice::Unbuffered)) return {};
    const auto value=f.read(maxProcBytes);
    return f.error()==QFileDevice::NoError ? value.trimmed() : QByteArray{};
}
}
SystemResources::SystemResources(QString proc,QString supplies)
    : proc_(std::move(proc)),supplies_(std::move(supplies)) {}
void SystemResources::scan() {
    ac_.clear();
    battery_.clear();
    const QDir root(supplies_);
    for (const auto &name:root.entryList(QDir::Dirs|QDir::NoDotAndDotDot,QDir::Name)) {
        const auto path=root.filePath(name)+"/";
        const auto type=read(path+"type");
        if (type=="Mains" && (ac_.isEmpty() || name=="AC0") && read(path+"scope")!="Device") ac_=path;
        if (type=="Battery" && battery_.isEmpty() && read(path+"scope")!="Device") battery_=path;
    }
}
QString SystemResources::supplyName(bool mains) const {
    const auto &path=mains?ac_:battery_;
    return path.isEmpty()?QString("power_supply"):"power_supply/"+QDir(path).dirName();
}
void SystemResources::append(QJsonObject &row,QJsonObject &states,bool resumed,QJsonObject *timestamps) {
    const auto now=monotonicUs();
    if (resumed || now>=scanAt_) {scan();scanAt_=now+rescanUs;}
    const auto stamp=[timestamps](const QString &key,qint64 at) {
        if (timestamps) timestamps->insert(key,at);
    };
    const auto missing=[&](const QString &key,const QString &state){
        row[key]=QJsonValue::Null;
        states[key]=state;
    };
    const auto supply=[&](const QString &base,const QString &field,const QString &key) {
        stamp(key,monotonicUs());
        const auto path=base+field;
        if (base.isEmpty() || !QFileInfo::exists(path)) {missing(key,"unsupported");return;}
        const auto data=read(path);
        if (data.isEmpty()) {missing(key,"unavailable");return;}
        if (field=="status") {row[key]=QString::fromUtf8(data.left(64));return;}
        bool ok=false;
        const int value=data.toInt(&ok);
        const bool online=field=="online";
        if (!ok || value<0 || value>(online?1:percent)) {missing(key,"error");return;}
        row[key]=online?QJsonValue(value==1):QJsonValue(value);
    };
    supply(ac_,"online","ac_online");
    supply(battery_,"status","battery_status");
    supply(battery_,"capacity","battery_pct");
    supply(battery_,"charge_control_end_threshold","charge_limit_pct");
    const auto memoryAt=monotonicUs();
    stamp("ram_used_mib",memoryAt);
    stamp("ram_total_mib",memoryAt);
    stamp("swap_used_mib",memoryAt);
    const auto info=read(proc_+"/meminfo");
    QMap<QByteArray,quint64> mem;
    for (const auto &line:info.split('\n')) {
        const auto parts=line.simplified().split(' ');
        if (parts.size()!=3 || parts.last()!="kB") continue;
        bool ok=false;
        const auto amount=parts[1].toULongLong(&ok);
        if (ok && !parts[1].startsWith('-')) mem[parts[0]]=amount;
    }
    const auto memory=[&](const QString &key,const QByteArray &total,const QByteArray &free) {
        if (!mem.contains(total) || !mem.contains(free) || mem[total]<mem[free]) {
            missing(key,info.isEmpty()?"unavailable":"error");
            return;
        }
        row[key]=double(mem[total]-mem[free])/kibPerMiB;
    };
    if (mem.value("MemTotal:")>0) row["ram_total_mib"]=double(mem.value("MemTotal:"))/kibPerMiB;
    else missing("ram_total_mib",info.isEmpty()?"unavailable":"error");
    memory("ram_used_mib","MemTotal:","MemAvailable:");
    memory("swap_used_mib","SwapTotal:","SwapFree:");
    for (const auto &resource:QStringList{"cpu","memory","io"}) {
        const auto path=proc_+"/pressure/"+resource;
        const auto key="psi_"+resource+"_pct";
        stamp(key,monotonicUs());
        const auto raw=read(path);
        const auto fields=raw.split('\n').first().simplified().split(' ');
        bool ok=false;
        const auto item=fields.value(1);
        constexpr auto prefix="avg10=";
        const auto value=item.mid(sizeof("avg10=")-1).toDouble(&ok);
        if (fields.first()=="some" && item.startsWith(prefix) && ok && std::isfinite(value)
            && value>=0 && value<=percent) row[key]=value;
        else missing(key,!QFileInfo::exists(path)?"unsupported":raw.isEmpty()?"unavailable":"error");
    }
    const auto loadsAt=monotonicUs();
    stamp("cpu_pct",loadsAt);
    stamp("core_pct",loadsAt);
    cpuLoad(row,states,resumed);
}

void SystemResources::cpuLoad(QJsonObject &row,QJsonObject &states,bool resumed) {
    constexpr size_t logicalLimit=maxLogicalCpus;
    // /proc/stat can exceed a single read on large systems. Read just its
    // contiguous CPU rows with bounded storage, leaving the interrupt list alone.
    // 10 unsigned 64-bit counters, separators, CPU name and trailing newline.
    constexpr auto cpuLineCapacity=256;
    std::array<char,cpuLineCapacity> buffer;
    QFile stat(proc_+"/stat");
    const bool opened=stat.open(QIODevice::ReadOnly);
    std::bitset<logicalLimit> seen;
    QJsonArray loads;
    // Guest time is already included in user and nice. Treat the first eight
    // counters independently so a reset cannot hide behind another increase.
    auto delta=[&](Counters &base,std::string_view text) -> QJsonValue {
        Counters current;
        const auto *cursor=text.data(),*end=cursor+text.size();
        for (auto &tick:current.ticks) {
            while (cursor<end && (*cursor==' ' || *cursor=='\t')) ++cursor;
            const auto parsed=std::from_chars(cursor,end,tick);
            cursor=parsed.ptr;
            if (parsed.ec!=std::errc{} || tick>std::numeric_limits<quint64>::max()/Count ||
                (cursor<end && *cursor!=' ' && *cursor!='\t')) {
                base.valid=false;
                return {};
            }
        }
        current.valid=true;
        quint64 total=0,idle=0;
        bool usable=base.valid && !resumed;
        for (size_t i=0;i<Count && usable;++i) {
            if (current.ticks[i]<base.ticks[i]) {usable=false;break;}
            const auto elapsed=current.ticks[i]-base.ticks[i];
            total+=elapsed;
            if (i==Idle || i==IoWait) idle+=elapsed;
        }
        base=current;
        if (!usable || !total) return {};
        return percent*double(total-idle)/double(total);
    };
    QJsonValue overall;
    bool aggregateSeen=false;
    bool hasLines=false;
    for (size_t n=0;opened && n<=logicalLimit;++n) {
        const auto length=stat.readLine(buffer.data(),buffer.size());
        if (length<=0) break;
        hasLines=true;
        auto line=std::string_view(buffer.data(),size_t(length));
        if (!line.starts_with("cpu")) break;
        if (line.back()=='\n') line.remove_suffix(1);
        else if (line.size()==buffer.size()-1) break; // Never parse a partial counter.
        const auto space=line.find_first_of(" \t");
        if (space==std::string_view::npos) continue;
        const auto name=line.substr(0,space);
        const auto fields=line.substr(space);
        if (name=="cpu") {
            aggregateSeen=true;
            overall=delta(total_,fields);
            continue;
        }
        size_t id{};
        const auto *end=name.data()+name.size();
        const auto parsed=std::from_chars(name.data()+sizeof("cpu")-1,end,id);
        if (parsed.ec!=std::errc{} || parsed.ptr!=end || id>=logicalLimit) continue;
        if (id>=cpus_.size()) cpus_.resize(id+1);
        while (size_t(loads.size())<=id) loads.append(QJsonValue::Null);
        if (seen.test(id)) {
            cpus_[id].valid=false;
            loads[qsizetype(id)]=QJsonValue::Null;
        } else {
            seen.set(id);
            loads[qsizetype(id)]=delta(cpus_[id],fields);
        }
    }
    if (!aggregateSeen) total_.valid=false;
    for (size_t i=0;i<cpus_.size();++i)
        if (!seen.test(i)) cpus_[i].valid=false;
    row["cpu_pct"]=overall;
    if (overall.isNull())
        states["cpu_pct"]=!hasLines?"unavailable":total_.valid?"stale":"error";
    row["core_pct"]=loads;
}
}
