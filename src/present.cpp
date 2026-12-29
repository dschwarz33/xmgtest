#include "present.hpp"
#include "records.hpp"
#include "presentchannel.hpp"
#ifdef KTC_PRESENT
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <xcb/present.h>
#include <xcb/xcb.h>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <unordered_set>
#endif

namespace ktc {
#ifdef KTC_PRESENT
namespace {
template<class T> auto owner(T *p) {
    return std::unique_ptr<T, decltype(&std::free)>(p, &std::free);
}
constexpr int minWidth = 640;
constexpr int minHeight = 400;
constexpr int maxDepth = 6;
constexpr int windowBudget = 64;
constexpr int staleIntervals = 4;
constexpr int timeUnitUs = 1000;
constexpr quint32 poe2SteamId = 2694490;
constexpr quint32 classPropertyWords = 64;
constexpr int maxLaunchTokens = 3;
constexpr qint64 maxLaunchBytes = 4096;
constexpr double nanosecondsPerSecond = 1'000'000'000.0;
constexpr double nanosecondsPerMillisecond = 1'000'000.0;

bool steamClass(const QByteArray &name) {
    return name.toLower().split('\0').contains("steam_app_" + QByteArray::number(poe2SteamId));
}
bool gameExecutable(const QByteArray &name) {
    return name.compare("PathOfExileSteam.exe",Qt::CaseInsensitive)==0 ||
           name.compare("PathOfExile_x64Steam.exe",Qt::CaseInsensitive)==0;
}
bool probableGameClass(const QByteArray &name) {
    for (const auto &entry : name.toLower().split('\0'))
        if (gameExecutable(entry) || entry.startsWith("poewindowclass") ||
            entry.startsWith("path of exile")) return true;
    return false;
}

bool matchesGame(QByteArray args, QByteArray cwd, bool steamConfirmed) {
    args.replace('\\','/');
    cwd.replace('\\','/');
    const auto directory = [](const QByteArray &path) {
        return path.toLower().split('/').contains("path of exile 2");
    };
    // Wine can expose the process as "Main" with the executable in argv[1].
    const auto tokens=args.split('\0');
    for (qsizetype i=0; i<tokens.size() && i<maxLaunchTokens; ++i) {
        const auto &file=tokens[i];
        if (gameExecutable(file.mid(file.lastIndexOf('/')+1)))
            return steamConfirmed || directory(file) || directory(cwd);
    }
    return false;
}

using Complete = xcb_present_complete_notify_event_t;
std::optional<Complete> complete(const xcb_generic_event_t &raw, quint8 opcode) {
    // XGE length counts 4-byte words after the standard event. XCB also adds
    // full_sequence in both the generic header and the decoded event.
    if (raw.response_type!=XCB_GE_GENERIC) return {};
    xcb_ge_generic_event_t ge{};
    std::memcpy(&ge,&raw,sizeof(ge));
    constexpr auto payloadBytes = sizeof(Complete)-sizeof(ge);
    constexpr auto requiredWords = payloadBytes / sizeof(uint32_t);
    static_assert(payloadBytes % sizeof(uint32_t)==0);
    if (ge.extension!=opcode || ge.event_type!=XCB_PRESENT_COMPLETE_NOTIFY ||
        ge.length<requiredWords) return {};
    Complete result{};
    std::memcpy(&result,&raw,sizeof(result));
    if (result.kind!=XCB_PRESENT_COMPLETE_KIND_PIXMAP) return {};
    return result;
}

}
struct Connection {
    using Window = xcb_window_t;
    xcb_connection_t *conn = nullptr;
    xcb_atom_t activeAtom = 0, pidAtom = 0, steamAtom = 0;
    Window root=0, active=0, renderer=0;
    quint8 opcode=0;
    quint64 prevUst=0;
    quint32 activePid=0;
    int missing=0;
    double missingMs=0;
    QElapsedTimer clock;
    std::unordered_set<Window> subscribed;

    xcb_atom_t atom(const char *name) const {
        const auto cookie=xcb_intern_atom(conn,true,std::strlen(name),name);
        auto a=owner(xcb_intern_atom_reply(conn,cookie,nullptr));
        return a ? a->atom : 0;
    }
    quint32 property(Window w,xcb_atom_t key,xcb_atom_t type) const {
        auto request=xcb_get_property(conn,false,w,key,type,0,1);
        auto result=owner(xcb_get_property_reply(conn,request,nullptr));
        quint32 value=0;
        if (result && result->type==type && result->format==32 &&
            xcb_get_property_value_length(result.get())==sizeof(value))
            std::memcpy(&value,xcb_get_property_value(result.get()),sizeof(value));
        return value;
    }
    bool isPoe(Window w, quint32 pid) const {
        if (!pid) return false;
        const auto steamId=steamAtom ? property(w,steamAtom,XCB_ATOM_CARDINAL) : 0;
        if (steamId && steamId!=poe2SteamId) return false;
        const auto cookie=xcb_get_property(conn,false,w,XCB_ATOM_WM_CLASS,
                                           XCB_ATOM_STRING,0,classPropertyWords);
        auto res=owner(xcb_get_property_reply(conn,cookie,nullptr));
        QByteArray name;
        if (res && res->format==8 && res->type==XCB_ATOM_STRING)
            name=QByteArray(static_cast<const char *>(xcb_get_property_value(res.get())),
                            xcb_get_property_value_length(res.get()));
        const bool steam=steamId==poe2SteamId || steamClass(name);
        // Never inspect arbitrary foreground processes. Only the candidate
        // window's owner may reach procfs. No process enumeration or environ.
        if (!steam && !probableGameClass(name)) return false;
        const QString path=QString("/proc/%1/").arg(pid);
        QFile args(path+"cmdline");
        if (!args.open(QIODevice::ReadOnly)) return false;
        const QByteArray cwd=steam ? QByteArray{} : QFileInfo(path+"cwd").symLinkTarget().toUtf8();
        return matchesGame(args.read(maxLaunchBytes),cwd,steam);
    }
    void close() {
        if (conn) xcb_disconnect(conn);
        conn=nullptr;
        active=renderer=0;
        activePid=0;
        missingMs=0;
        missing=0;
        prevUst=0;
        subscribed.clear();
    }
    ~Connection(){close();}
    bool connect() {
        if (conn && !xcb_connection_has_error(conn)) return true;
        close();
        if (qEnvironmentVariableIsEmpty("DISPLAY")) return false;
        int n=0;
        conn=xcb_connect(nullptr,&n);
        if (!conn || xcb_connection_has_error(conn)) {close();return false;}
        const auto *ext=xcb_get_extension_data(conn,&xcb_present_id);
        if (!ext || !ext->present) {close();return false;}
        auto query=xcb_present_query_version(conn,XCB_PRESENT_MAJOR_VERSION,XCB_PRESENT_MINOR_VERSION);
        auto version=owner(xcb_present_query_version_reply(conn,query,nullptr));
        if (!version || version->major_version<XCB_PRESENT_MAJOR_VERSION) {
            close();
            return false;
        }
        opcode=ext->major_opcode;
        auto it=xcb_setup_roots_iterator(xcb_get_setup(conn));
        for (int i=0;i<n && it.rem;++i) xcb_screen_next(&it);
        if (!it.rem) {close();return false;}
        root=it.data->root;
        activeAtom=atom("_NET_ACTIVE_WINDOW");
        pidAtom=atom("_NET_WM_PID");
        steamAtom=atom("_STEAM_GAME");
        if (!activeAtom || !pidAtom) {close();return false;}
        return true;
    }
    void subscribe(Window w,int depth,int &budget) {
        if (depth>maxDepth || budget<=0) return;
        --budget;
        auto attr=owner(xcb_get_window_attributes_reply(conn,xcb_get_window_attributes(conn,w),nullptr));
        if (!attr || attr->map_state!=XCB_MAP_STATE_VIEWABLE) return;
        auto size=owner(xcb_get_geometry_reply(conn,xcb_get_geometry(conn,w),nullptr));
        if (!subscribed.contains(w) && size && size->width>=minWidth && size->height>=minHeight) {
            auto req=xcb_present_select_input_checked(conn,xcb_generate_id(conn),w,
                                                       XCB_PRESENT_EVENT_MASK_COMPLETE_NOTIFY);
            auto err=owner(xcb_request_check(conn,req));
            if (!err) subscribed.insert(w);
        }
        auto children=owner(xcb_query_tree_reply(conn,xcb_query_tree(conn,w),nullptr));
        if (!children) return;
        auto *ids=xcb_query_tree_children(children.get());
        for (int i=0; i<xcb_query_tree_children_length(children.get()) && budget>0; ++i)
            subscribe(ids[i],depth+1,budget);
    }
    QString poll(QJsonObject &sample) {
        if (!connect()) return "unavailable";
        Window w=property(root,activeAtom,XCB_ATOM_WINDOW);
        const auto pid=w ? property(w,pidAtom,XCB_ATOM_CARDINAL) : 0;
        if (active && (w!=active || pid!=activePid)) {close();return "focus_changed";}
        if (!active) {
            if (!w || !isPoe(w,pid)) return "no_focused_poe2";
            int budget=windowBudget;
            subscribe(w,0,budget);
            active=w;
            activePid=pid;
            clock.start();
            return "attached";
        }
        const auto elapsed=clock.nsecsElapsed();
        if (elapsed<=0) return "no_events";
        clock.restart();
        int frames=0,skipped=0;
        quint64 worst=0;
        while (auto event=owner(xcb_poll_for_event(conn))) {
            const auto v=complete(*event,opcode);
            if (!v || !subscribed.contains(v->window)) continue;
            if (!renderer && v->mode!=XCB_PRESENT_COMPLETE_MODE_SKIP) renderer=v->window;
            if (renderer!=v->window) continue;
            if (v->mode==XCB_PRESENT_COMPLETE_MODE_SKIP) {++skipped;continue;}
            if (prevUst && v->ust>prevUst) worst=std::max<quint64>(worst,v->ust-prevUst);
            prevUst=v->ust;
            ++frames;
        }
        if (xcb_connection_has_error(conn)) { close();return "unavailable"; }
        if (!frames) {
            ++missing;
            if (renderer) {
                missingMs+=static_cast<double>(elapsed)/nanosecondsPerMillisecond;
                sample["no_event_intervals"]=missing;
                sample["no_event_ms"]=missingMs;
                sample["skipped"]=skipped;
            }
            if (missing%staleIntervals==0) {
                // Keep the last valid UST across a stall. Only reattach when
                // the original renderer is gone, hidden or not yet confirmed.
                if (!renderer) {close();return "no_events";}
                const auto req=xcb_get_window_attributes(conn,renderer);
                auto attr=owner(xcb_get_window_attributes_reply(conn,req,nullptr));
                if (!attr || attr->map_state!=XCB_MAP_STATE_VIEWABLE) close();
            }
            return "no_events";
        }
        missing=0;
        missingMs=0;
        sample["no_event_intervals"]=0;
        sample["no_event_ms"]=0;
        sample["fps"]=frames*nanosecondsPerSecond/static_cast<double>(elapsed);
        sample["frames"]=frames;
        sample["skipped"]=skipped;
        if (worst) sample["worst_ms"]=double(worst)/timeUnitUs;
        return "measured";
    }
};
#else
struct Connection { QString poll(QJsonObject &) {return "not_built";} };
#endif
int presentWorker() {
    if (!detail::isWorkerChannel()) return EXIT_FAILURE;
    Connection connection;
    return detail::serveFrames([&](QJsonObject &reply) {
        const auto state=connection.poll(reply);
        reply["present"]=state;
    });
}
}
