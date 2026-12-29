#include "tunedconfig.hpp"
#include "language.hpp"
#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <QSet>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>

namespace ktc::tuned {
bool identifier(const QString &name) {
    if (name.isEmpty() || name.size()>maxName || name.startsWith('-')) return false;
    return std::all_of(name.cbegin(),name.cend(),[](QChar c){
        return (c>='a' && c<='z') || (c>='0' && c<='9') || c=='-' || c=='_';
    });
}
QByteArray readFile(const QString &path,bool local) {
    const int fd=::open(QFile::encodeName(path).constData(),O_RDONLY|O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW);
    if (fd<0) return {};
    const auto closeFd=qScopeGuard([fd]{::close(fd);});
    QFile file;
    if (!file.open(fd,QIODevice::ReadOnly)) return {};
    struct stat st{};
    if (::fstat(fd,&st) || !S_ISREG(st.st_mode) || st.st_size>maxBytes ||
        (local && (st.st_uid!=::geteuid() || st.st_nlink!=1 || (st.st_mode&(S_IWGRP|S_IWOTH))))) return {};
    auto bytes=file.read(maxBytes+1);
    if (file.error()!=QFile::NoError || bytes.size()!=st.st_size || bytes.size()>maxBytes) return {};
    return bytes;
}
namespace {
// Interpret only literal settings. Never execute scripts or expand TuneD functions.
QMap<QString,QString> fields(const QByteArray &data) {
    QMap<QString,QString> out;
    QString section;
    for (const auto &raw:QString::fromUtf8(data).split('\n')) {
        const auto line=raw.trimmed();
        if (line.isEmpty() || line.startsWith('#') || line.startsWith(';')) continue;
        if (line.startsWith('[') && line.endsWith(']')) {section=line.sliced(1,line.size()-2);continue;}
        const auto pos=line.indexOf('=');
        if (pos>0) out[section+'/'+line.left(pos).trimmed()]=line.mid(pos+1).trimmed();
    }
    return out;
}
// Merge children first. Unknown includes invalidate the chain rather than
// silently supplying a fallback from an unrelated vendor profile.
void resolve(Snapshot &out,const QString &root,const QString &name,QMap<QString,Options> &cache) {
    auto base=name;
    QStringList chain;
    Options options;
    while (!base.isEmpty()) {
        if (!identifier(base) || chain.contains(base) || chain.size()>=maxDepth) return;
        chain.append(base);
        if (!cache.contains(base)) {
            const auto suffix="/profiles/"+base+"/tuned.conf";
            const auto custom=root+"/etc/tuned"+suffix;
            const auto path=QFileInfo::exists(custom)?custom:root+"/usr/lib/tuned"+suffix;
            cache.insert(base,fields(readFile(path)));
        }
        const auto layer=cache.value(base);
        if (layer.isEmpty()) return;
        for (auto it=layer.cbegin();it!=layer.cend();++it)
            if (!options.contains(it.key()) && !it.key().startsWith("main/")) options.insert(it.key(),it.value());
        base=layer.value("main/include");
    }
    out.lineage[name]=chain;
    out.effective[name]=options;
    const auto literal=[&options](const QString &key) {
        const auto value=options.value(key);
        if (value.isEmpty()) return QString("?");
        for (const auto &v:value.split('|')) if (!identifier(v)) return QString("?");
        return value;
    };
    out.defaults[name]=QString("Governor %1   ·   EPP %2   ·   Boost %3")
        .arg(literal("cpu/governor"),literal("cpu/energy_performance_preference"),literal("cpu/boost"));
}
QString comparison(const Snapshot &snap,const QString &a,const QString &b) {
    const auto unknown=ui::tr("ungeklärt","unknown");
    if (!snap.effective.contains(a) || !snap.effective.contains(b)) return a+" / "+b+"   ·   "+unknown;
    const auto left=snap.effective.value(a),right=snap.effective.value(b);
    QStringList diffs;
    for (const auto *k:{"cpu/governor","cpu/energy_performance_preference","cpu/boost",
                         "cpu/min_perf_pct","cpu/energy_perf_bias","acpi/platform_profile"}) {
        auto display=[k,&unknown](const Options &o) {
            const auto value=o.value(k);
            if (value.isEmpty()) return QString("?");
            for (const auto &v:value.split('|')) if (!identifier(v)) return unknown;
            return value;
        };
        if (left.value(k)!=right.value(k))
            diffs<<QString(k).section('/',1).replace("energy_performance_preference","EPP")+" "+
                   display(left)+" → "+display(right);
    }
    return a+" → "+b+"   ·   "+(diffs.isEmpty()?ui::tr("keine bekannten CPU-Unterschiede",
             "no known CPU differences"):diffs.join(", "));
}
}
Snapshot inspect(const QString &root) {
    Snapshot result;
    const auto ppd=fields(readFile(root+"/etc/tuned/ppd.conf"));
    result.active=QString::fromUtf8(readFile(root+"/etc/tuned/active_profile")).trimmed();
    if (!identifier(result.active)) result.active.clear();
    QSet<QString> bases{"balanced","balanced-battery","throughput-performance","powersave"};
    for (const QString key:{"balanced","performance","power-saver"}) {
        const auto ac=ppd.value("profiles/"+key);
        if (!identifier(ac)) continue;
        const auto battery=ppd.value("battery/"+key,ac);
        bases.insert(ac);
        result.ac[key]=ac;
        if (identifier(battery)) {result.battery[key]=battery;bases.insert(battery);}
    }
    QMap<QString,Options> cache;
    bases.insert("xmg-leistung");
    for (const auto &base:bases) resolve(result,root,base,cache);
    result.comparison=comparison(result,result.ac.value("balanced"),result.ac.value("performance"))+"\n"+
        comparison(result,"throughput-performance","xmg-leistung")+"\n"+
        ui::tr("Konfiguration am Netz. Dynamische Ausdrücke und fehlende Angaben bleiben ungeklärt.",
               "AC configuration. Dynamic expressions and missing settings remain unknown.");
    return result;
}
}
