#include "modes.hpp"
#include "language.hpp"
#include "oasis_store.hpp"
#include "oasis_profiles.hpp"
#include "oasis_panel_limits.h"
#include "tunedconfig.hpp"
#include <QFile>
#include <QLockFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QScopeGuard>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>

namespace ktc::modes {
namespace {
QString path(bool create) {
    const auto root=apps::profileDirectory(create);
    return root.isEmpty()?QString{}:root+"/modes.json";
}
QJsonArray points(const oasis_curve::Points &values) {
    QJsonArray result;
    for (int value:values) result.append(value);
    return result;
}
bool readPoints(const QJsonArray &values,oasis_curve::Points &out) {
    if (values.size()!=qsizetype(out.size())) return false;
    for (size_t i=0;i<out.size();++i) out[i]=values.at(qsizetype(i)).toInt(-1);
    return true;
}
QByteArray encode(const Config &c,int revision) {
    QJsonObject powers,curves;
    QJsonArray modes;
    for (auto i=c.powers.cbegin();i!=c.powers.cend();++i)
        powers[i.key()]=QJsonObject{{"fedora",i->fedora},{"ac",i->amdAc},{"battery",i->amdBattery},{"nvidia",i->nvidia}};
    for (auto i=c.curves.cbegin();i!=c.curves.cend();++i) curves[i.key()]=curve::toJson(i.value());
    for (const auto &m:c.modes) {
        QJsonObject item{{"energy",m.power},{"cooling",m.fan},{"programs",QJsonArray::fromStringList(m.programs)},
            {"network",m.network},{"switch",m.switchWifi},{"wifi",m.wifi.toString(QUuid::WithoutBraces)},
            {"probe",m.probe},{"guard",m.guard}};
        if (revision>=returnSchema) item["after"]=m.after;
        if (revision>=schema) item["all"]=m.requireAll;
        if (revision>=oasisSchema) {
            item["oasis"]=QJsonValue::Null;
            if (m.oasis) item["oasis"]=QJsonObject{{"target",m.oasis->target},{"preset",m.oasis->preset},
                {"fan",points(m.oasis->curve.fan)},{"pump",points(m.oasis->curve.pump)}};
        }
        modes.append(item);
    }
    return QJsonDocument(QJsonObject{{"schema",revision},{"powers",powers},{"curves",curves},{"modes",modes},
        {"fallback",c.fallback},{"automatic",c.automatic}}).toJson(QJsonDocument::Compact);
}
}
std::optional<oasis_curve::Curve> preset(const QString &key) {
    using namespace oasis_curve::limits;
    if (key=="balanced") return oasis_curve::Curve{};
    if (key=="quiet") return oasis_curve::Curve{quietFan,quietPump};
    if (key=="early") return oasis_curve::Curve{earlyFan,earlyPump};
    return {};
}
QString externalLabel(const QString &key) {
    if (key.startsWith(oasis_curve::namedPrefix)) return key.mid(oasis_curve::namedPrefix.size());
    if (key=="balanced") return ui::tr("Ausgeglichen","Balanced");
    if (key=="quiet") return ui::tr("Leise","Quiet");
    if (key=="early") return ui::tr("Früh kühlen","Early cooling");
    if (key=="custom") return ui::tr("Eigene Kurve","Custom curve");
    return ui::tr("Unverändert","Unchanged");
}
QString name(int kind) {
    if (kind==Balanced) return ui::tr("Ausgeglichen","Balanced");
    if (kind==Saving) return ui::tr("Energiesparen","Power saver");
    return "Gamer";
}
Config defaults() {
    Config c;
    c.powers={{"Ausgeglichen",{"balanced",{},{} }},{"Performance",{"performance",{},{} }},
              {"Energiesparen",{"power-saver",{},{} }}};
    c.curves={{"Gaming",curve::gaming()},{"Leise",curve::quiet()},{"Früh kühlen",curve::early()}};
    c.modes[Balanced].power="Ausgeglichen";
    c.modes[Saving].power="Energiesparen";
    auto &gamer=c.modes[Gamer];
    gamer.power="Performance";
    gamer.programs={"steam","PathOfExileSteam.exe"};
    gamer.network=true;
    return c;
}
bool validName(const QString &s) {
    return !s.isEmpty() && s.size()<=apps::maxTitle && s.trimmed()==s &&
        std::all_of(s.begin(),s.end(),[](QChar ch){return ch.isPrint();});
}
QSet<QString> wanted(const Config &c) {
    QSet<QString> result;
    for (const auto &m:c.modes) for (const auto &p:m.programs) result.insert(apps::key(p));
    return result;
}
Match resolve(const Config &c,const QSet<QString> &found) {
    // The test button and the live controller must evaluate the same priority.
    Match result{c.fallback,{},{}};
    for (const auto i:order) {
        const auto &m=c.modes[i];
        if (m.requireAll && !std::all_of(m.programs.cbegin(),m.programs.cend(),
            [&](const QString &p){return found.contains(apps::key(p));})) continue;
        for (const auto &p:m.programs) {
            if (!found.contains(apps::key(p))) continue;
            if (result.hits.isEmpty()) result.selected=i;
            if (i!=result.selected) {
                result.otherModes<<name(i);
                break;
            }
            result.hits<<p;
        }
    }
    return result;
}
int returnMode(const Config &c,int selected) {
    const auto after=c.modes[selected].after;
    return after==useDefault?c.fallback:after;
}
Match RuleState::observe(const Config &c,const QSet<QString> &found) {
    auto result=resolve(c,found);
    if (!result.hits.isEmpty()) {
        lastMatched_=result.selected;
        misses_=0;
    } else if (lastMatched_!=useDefault) {
        // Only a real match arms a return. Keep that target until another
        // rule matches, even if the return profile has a rule of its own.
        result.returningFrom=lastMatched_;
        result.selected=returnMode(c,lastMatched_);
        if (misses_<apps::missesToRelease) ++misses_;
        result.waiting=result.selected!=lastMatched_ && misses_<apps::missesToRelease;
    }
    return result;
}
int choose(const Config &c,const QSet<QString> &found) {return resolve(c,found).selected;}
bool valid(const Config &c) {
    if (c.fallback<0 || c.fallback>=Count || c.powers.size()>apps::maxRules ||
        c.curves.size()>apps::maxRules || (c.automatic && wanted(c).isEmpty())) return false;
    for (auto i=c.powers.cbegin();i!=c.powers.cend();++i) {
        if (!validName(i.key()) || (i->fedora!="balanced" && i->fedora!="performance" && i->fedora!="power-saver") ||
            i->nvidia< -1 || i->nvidia>2) return false;
        if ((!i->amdAc.isEmpty() || !i->amdBattery.isEmpty()) &&
            (!tuned::identifier(i->amdAc) || !tuned::identifier(i->amdBattery))) return false;
    }
    for (auto i=c.curves.cbegin();i!=c.curves.cend();++i)
        if (!validName(i.key()) || !curve::valid(i.value())) return false;
    QSet<QString> assigned;
    for (int i=0;i<Count;++i) {
        const auto &m=c.modes[i];
        if (m.after<useDefault || m.after>=Count || m.after==i ||
            (m.programs.isEmpty() && m.after!=useDefault) || (m.requireAll && m.programs.size()<2)) return false;
        if (!c.powers.contains(m.power) || (!m.fan.isEmpty() && !c.curves.contains(m.fan)) ||
            m.programs.size()>maxPrograms || (m.switchWifi && !m.network) || m.switchWifi==m.wifi.isNull()) return false;
        if (m.oasis) {
            const auto &o=*m.oasis;
            constexpr auto prefix=oasis_panel::savedSelector;
            const bool named=o.preset.startsWith(oasis_curve::namedPrefix) &&
                             oasis_curve::profileName(o.preset.mid(oasis_curve::namedPrefix.size()));
            if (!o.target.startsWith(prefix) || !lct::validId(o.target.mid(prefix.size())) ||
                !oasis_curve::valid(o.curve) || (!named && o.preset!="custom" && preset(o.preset)!=o.curve)) return false;
        }
        for (const auto &p:m.programs) {
            if (!apps::validExecutable(p) || assigned.contains(apps::key(p))) return false;
            assigned.insert(apps::key(p));
        }
    }
    return true;
}
std::optional<Config> load() {
    const auto file=path(false);
    if (file.isEmpty()) return {};
    const int fd=::open(QFile::encodeName(file).constData(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
    if (fd<0) {
        if (errno==ENOENT) return defaults();
        return {};
    }
    const auto close=qScopeGuard([fd]{::close(fd);});
    struct stat state{};
    QFile f;
    if (::fstat(fd,&state) || !S_ISREG(state.st_mode) || state.st_uid!=::geteuid() ||
        state.st_nlink!=1 || (state.st_mode&(S_IRWXG|S_IRWXO)) || state.st_size>maxBytes ||
        !f.open(fd,QIODevice::ReadOnly)) return {};
    const auto bytes=f.read(maxBytes+1);
    if (bytes.size()>maxBytes || bytes.size()!=state.st_size || f.error()!=QFileDevice::NoError) return {};
    const auto json=QJsonDocument::fromJson(bytes).object();
    const auto modes=json["modes"].toArray();
    const auto revision=json["schema"].toInt(-1);
    const bool legacy=revision==1;
    if (modes.size()!=Count || revision<1 || revision>schema) return {};
    Config c;
    c.fallback=json["fallback"].toInt(-1);
    c.automatic=json["automatic"].toBool();
    const auto powers=json["powers"].toObject(),curves=json["curves"].toObject();
    for (auto i=powers.begin();i!=powers.end();++i) {
        const auto p=i.value().toObject();
        c.powers[i.key()]={p["fedora"].toString(),p["ac"].toString(),p["battery"].toString(),p["nvidia"].toInt(-1)};
    }
    for (auto i=curves.begin();i!=curves.end();++i) {
        const auto parsed=curve::fromJson(i.value().toObject());
        if (!parsed) return {};
        c.curves[i.key()]=*parsed;
    }
    for (int i=0;i<Count;++i) {
        const auto m=modes.at(i).toObject();
        c.modes[i]={m["energy"].toString(),m["cooling"].toString(),m["programs"].toVariant().toStringList(),
                    m["network"].toBool(),m["switch"].toBool(),m["probe"].toBool(),m["guard"].toBool(),
                    QUuid(m["wifi"].toString())};
        if (revision>=returnSchema) c.modes[i].after=m["after"].toInt(useDefault);
        if (revision>=schema) c.modes[i].requireAll=m["all"].toBool();
        if (!legacy && !m["oasis"].isNull()) {
            const auto o=m["oasis"].toObject();
            External entry{o["target"].toString(),o["preset"].toString(),{}};
            if (revision<schema && entry.preset.startsWith(oasis_curve::namedPrefix)) return {};
            if (!readPoints(o["fan"].toArray(),entry.curve.fan) ||
                !readPoints(o["pump"].toArray(),entry.curve.pump)) return {};
            c.modes[i].oasis=entry;
        }
    }
    // Require an exact schema including booleans. Missing or coerced fields
    // must not turn a broken file into permission to operate hardware.
    if (!valid(c) || QJsonDocument::fromJson(encode(c,revision)).object()!=json) return {};
    if (legacy) {
        // The middle disk slot used to default to Performance. Do not silently
        // approve a new power profile or tie breaker for an existing rule.
        auto &saving=c.modes[Saving];
        const bool changed=saving.power=="Performance" && c.powers.contains("Energiesparen");
        if (changed) saving.power="Energiesparen";
        if ((changed && (c.fallback==Saving || !saving.programs.isEmpty())) ||
            (!saving.programs.isEmpty() && !c.modes[Balanced].programs.isEmpty())) c.automatic=false;
    }
    // Older versions allowed Gamer at startup without a matching app. Keep
    // the profile, but do not grant any replacement mode without a choice.
    if (c.fallback==Gamer) c.automatic=false;
    return c;
}
bool save(const Config &before,const Config &next) {
    const auto file=path(true);
    if (file.isEmpty() || !valid(next) || (next.automatic && next.fallback==Gamer)) return false;
    QLockFile lock(file+".lock");
    if (!lock.tryLock(0) || load()!=before) return false;
    // Use the oldest format that represents all of the selected options.
    const bool explicitReturn=std::any_of(next.modes.cbegin(),next.modes.cend(),
                                          [](const Mode &m){return m.after!=useDefault;});
    const bool extended=std::any_of(next.modes.cbegin(),next.modes.cend(),[](const Mode &m){
        return m.requireAll || (m.oasis && m.oasis->preset.startsWith(oasis_curve::namedPrefix));
    });
    const auto data=encode(next,extended?schema:explicitReturn?returnSchema:oasisSchema);
    QSaveFile out(file);
    return data.size()<=maxBytes && out.open(QIODevice::WriteOnly) &&
        out.setPermissions(QFile::ReadOwner|QFile::WriteOwner) && out.write(data)==data.size() &&
        out.commit() && load()==next;
}
}
