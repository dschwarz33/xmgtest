#include "self_resources.hpp"
#include <QFile>
#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <limits>
#include <string_view>

namespace ktc {
namespace {
using namespace self_limits;
using std::chrono::microseconds;

QByteArray readProc(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly|QIODevice::Unbuffered)) return {};
    auto bytes=file.read(procBytes+1);
    return file.error()==QFileDevice::NoError && bytes.size()<=procBytes?bytes:QByteArray{};
}

SelfResources::Reading processReading() {
    // CPU time includes the process's threads but excludes separate sensor helpers.
    return {sample_clock::readUs(CLOCK_PROCESS_CPUTIME_ID),readProc(QStringLiteral("/proc/self/status")),
            readProc(QStringLiteral("/proc/self/io"))};
}

// Reject duplicate fields, partial lines and out-of-range values before conversion
// to the signed integer representation used by the console.
qint64 field(const QByteArray &data,std::string_view key,std::string_view unit={}) {
    if (data.size()>procBytes || !data.endsWith('\n')) return -1;
    auto lines=std::string_view(data.constData(),size_t(data.size()));
    qint64 value=-1;
    while (!lines.empty()) {
        const auto end=lines.find('\n');
        auto line=lines.substr(0,end);
        lines.remove_prefix(end+1);
        if (!line.starts_with(key)) continue;
        if (value>=0) return -1;
        line.remove_prefix(key.size());
        const auto first=line.find_first_not_of(" \t");
        if (first==std::string_view::npos || line[first]<'0' || line[first]>'9') return -1;
        const auto *last=line.data()+line.size();
        const auto parsed=std::from_chars(line.data()+first,last,value);
        if (parsed.ec!=std::errc{} || std::string_view(parsed.ptr,last)!=unit) return -1;
    }
    return value;
}

}

QJsonObject SelfResources::emptyValues() {
    QJsonObject values;
    for (const auto *key:{"cpu_pct","interval_ms","threads","rss_mib","peak_rss_mib",
                         "write_bytes","write_delta_bytes","rss_delta_mib","rss_window_ms","rss_growth_hint"})
        values[key]=QJsonValue::Null;
    return values;
}

SelfResources::SelfResources():SelfResources(sample_clock::currentStamp,processReading) {}

void SelfResources::poll() {
    const auto start=now_();
    if (!start.valid()) {
        sampled_={};
        values_={};
        return;
    }
    const auto age=ageUs(sampled_,start);
    // The mailbox schedules in boot time. A discontinuity must reseed the
    // deltas even when less than one period elapsed on the awake clock.
    if (age>=0 && microseconds(age)<period) return;
    const bool contiguous=age>=0 && microseconds(age)<=maxAge;
    const auto reading=read_();
    // A suspended or stalled read must not seed counters in the new segment.
    // An invalid timestamp also makes the very next observation eligible.
    const auto duration=ageUs(start,now_());
    if (duration<0 || microseconds(duration)>maxAge) {
        sampled_={};
        values_={};
        return;
    }
    const auto rss=field(reading.status,"VmRSS:"," kB");
    const auto peak=field(reading.status,"VmHWM:"," kB");
    const auto threads=field(reading.status,"Threads:");
    const auto written=field(reading.io,"write_bytes:");
    const bool validPeak=peak>=0 && peak>=rss;
    const bool validThreads=threads>0 && threads<=std::numeric_limits<int>::max();
    values_=emptyValues();
    if (rss>=0) values_["rss_mib"]=rss/kibPerMiB;
    if (validPeak) values_["peak_rss_mib"]=peak/kibPerMiB;
    if (validThreads) values_["threads"]=threads;
    if (written>=0) values_["write_bytes"]=written;
    if (contiguous) {
        const auto interval=start.monoUs-sampled_.monoUs;
        values_["interval_ms"]=sample_clock::millis(interval);
        if (cpuUs_>=0 && reading.cpuUs>=cpuUs_)
            values_["cpu_pct"]=perCpuPercent*double(reading.cpuUs-cpuUs_)/double(interval);
        if (written_>=0 && written>=written_) values_["write_delta_bytes"]=written-written_;
    }
    const bool cpuOk=reading.cpuUs>=0 && (!contiguous || reading.cpuUs>=cpuUs_);
    const bool ioOk=written>=0 && (!contiguous || written>=written_);
    const bool statusOk=rss>=0 && validPeak && validThreads;
    const bool any=reading.cpuUs>=0 || written>=0 || rss>=0 || validPeak || validThreads;
    values_["state"]=cpuOk && ioOk && statusOk?"valid":any?"partial":"unavailable";
    sampled_=start;
    cpuUs_=reading.cpuUs;
    written_=written;
    updateMemory(rss,contiguous);
}

void SelfResources::updateMemory(qint64 kib,bool contiguous) {
    if (!contiguous || kib<0) history_.fill({});
    if (kib<0) return;
    std::shift_right(history_.begin(),history_.end(),1);
    history_.front()={sampled_.monoUs,kib};
    int rises=0;
    bool decreased=false;
    for (size_t i=1;i<history_.size();++i) {
        const auto &prior=history_[i];
        if (prior.kib<0) break;
        const auto delta=history_[i-1].kib-prior.kib;
        if (delta>0) ++rises;
        if (delta<0) decreased=true;
        const auto window=sampled_.monoUs-prior.monoUs;
        if (microseconds(window)<growthWindow) continue;
        // A growing process can be filling its normal measurement buffers.
        values_["rss_delta_mib"]=(kib-prior.kib)/kibPerMiB;
        values_["rss_window_ms"]=sample_clock::millis(window);
        values_["rss_growth_hint"]=!decreased && rises>=growthSteps && kib-prior.kib>=growthKiB;
        break;
    }
}

QJsonObject SelfResources::snapshot() const {
    const auto age=ageUs(sampled_,now_());
    const bool fresh=age>=0 && microseconds(age)<=maxAge;
    auto out=fresh?values_:emptyValues();
    if (!fresh) out["state"]=values_.isEmpty()?"unavailable":"stale";
    out["mono_us"]=sampled_.monoUs<0?QJsonValue():QJsonValue(sampled_.monoUs);
    out["age_ms"]=age<0?QJsonValue():QJsonValue(sample_clock::millis(age));
    out["max_age_ms"]=qint64(maxAge.count());
    return out;
}
}
