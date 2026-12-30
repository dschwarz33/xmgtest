#include "oasis_profiles.hpp"
#include "curve_autosave.h"
#include "oasis_panel_limits.h"
#include "oasis_curve_view_limits.h"
#include "oasis_store.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <algorithm>

namespace ktc::oasis_curve {
namespace {
// Fixed basenames in the private configuration directory.
constexpr auto libraryFile="oasis-profiles.json",startupFile="oasis-start.json";
// Initial independent document version, distinct from the embedded curve version.
constexpr int revision=1;
QJsonArray encode(const Points &points) {
    QJsonArray array;
    for (const int n:points) array.append(n);
    return array;
}

bool decode(const QJsonValue &value,Points &points) {
    const auto array=value.toArray();
    if (array.size()!=static_cast<qsizetype>(points.size())) return false;
    for (std::size_t i=0;i<points.size();++i)
        points[i]=array.at(static_cast<qsizetype>(i)).toInt(-1);
    return true;
}

}
QJsonObject encodePair(const Curve &value) {
    if (!valid(value)) return {};
    return {{"version",limits::fileVersion},{"temperatures",encode(limits::temperatures)},
            {"fan",encode(value.fan)},{"pump",encode(value.pump)}};
}

std::optional<Curve> decodePair(const QJsonObject &data) {
    Curve value;
    if (data.size()!=view::fileFields || data.value("version").toInt()!=limits::fileVersion ||
        data.value("temperatures")!=encode(limits::temperatures) ||
        !decode(data.value("fan"),value.fan) || !decode(data.value("pump"),value.pump) ||
        !valid(value)) return {};
    return value;
}

namespace {
QJsonObject encodeStore(const Profiles &values) {
    if (values.size()>maxProfiles) return {};
    QJsonObject entries;
    for (auto it=values.cbegin();it!=values.cend();++it) {
        if (!profileName(it.key()) || !valid(it.value())) return {};
        entries[it.key()]=encodePair(it.value());
    }
    return {{"version",revision},{"profiles",entries}};
}
QJsonObject encodeStore(const Startup &value) {
    const auto &target=value.target;
    if (target.isEmpty()) return {{"version",revision},{"enabled",false}};
    if (!target.startsWith(oasis_panel::savedSelector) ||
        !lct::validId(target.mid(oasis_panel::savedSelector.size())) || !valid(value.curve)) return {};
    return {{"version",revision},{"enabled",true},{"target",target},{"curve",encodePair(value.curve)}};
}
bool decodeStore(const QJsonObject &data,Profiles &out) {
    const auto entries=data["profiles"].toObject();
    for (auto it=entries.constBegin();it!=entries.constEnd();++it) {
        const auto curve=decodePair(it.value().toObject());
        if (!curve) return false;
        out.insert(it.key(),*curve);
    }
    return true;
}
bool decodeStore(const QJsonObject &data,Startup &out) {
    if (!data["enabled"].toBool()) return true;
    const auto curve=decodePair(data["curve"].toObject());
    if (!curve) return false;
    out={data["target"].toString(),*curve};
    return true;
}
template<class T> std::optional<T> readStore(const std::optional<curve_draft::Snapshot> &snap) {
    if (!snap) return {};
    if (snap->bytes.isEmpty()) return T{};
    const auto object=QJsonDocument::fromJson(snap->bytes).object();
    T value;
    if (object.isEmpty() || !decodeStore(object,value) || encodeStore(value)!=object) return {};
    return value;
}
template<class T> bool writeStore(const char *file,const T &before,const T &after) {
    const auto data=encodeStore(after);
    const curve_draft::File storage(file);
    const auto snap=storage.read();
    if (data.isEmpty() || readStore<T>(snap)!=before) return false;
    const auto bytes=QJsonDocument(data).toJson(QJsonDocument::Compact);
    return readStore<T>(storage.publish(*snap,bytes))==after;
}
}
std::optional<Profiles> profiles() {return readStore<Profiles>(curve_draft::File(libraryFile).read());}
bool saveProfiles(const Profiles &before,const Profiles &after) {return writeStore(libraryFile,before,after);}
bool savedDraftMatches(const Curve &curve) {
    const auto snap=curve_draft::File(limits::fileName).read();
    if (!snap) return false;
    if (snap->bytes.isEmpty()) return curve==Curve{};
    return decodePair(QJsonDocument::fromJson(snap->bytes).object())==curve;
}
std::optional<Startup> startup() {return readStore<Startup>(curve_draft::File(startupFile).read());}
bool saveStartup(const Startup &before,const Startup &after) {
    if (after.target.isEmpty() && after!=Startup{}) return false;
    return writeStore(startupFile,before,after);
}
}
