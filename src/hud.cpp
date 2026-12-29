#include "hud.hpp"
#include "sampleclock.hpp"

#include <QJsonObject>
#include <QJsonArray>

#include <cerrno>
#include <cstdio>
#include <sys/file.h>

namespace ktc {
namespace {
using namespace hud;
constexpr auto lockName = "ktc-hud-v1.lock";
constexpr auto privateMode = 0600;

std::string_view codeFor(const QJsonObject &sample) {
    const auto notes=sample.value("diagnoses").toArray();
    for (const auto &label:labels)
        for (const auto &note:notes)
            if (note.toObject().value("kind").toString()==QLatin1StringView(label.code.data()))
                return label.code;
    const auto quality=sample.value("quality").toObject();
    for (const auto *key:{"cpu_c","gpu_c","cpu_mhz"})
        if (sample.value(key).isDouble() &&
            quality.value(key).toObject().value("state")=="valid") return "live";
    return "missing";
}
} // namespace

struct HudPublisher::Impl {
    const int dir=directory();
    int lock=-1;
    bool active=false;
    struct stat own{};
    std::string_view last;
    Time lastTime=0;

    Impl() {
        if (dir<0) return;
        lock=openat(dir,lockName,O_RDWR|O_CREAT|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK,privateMode);
        if (lock<0) return;
        struct stat st{};
        if (fstat(lock,&st)!=0 || !privateFile(st) || flock(lock,LOCK_EX|LOCK_NB)!=0) return;
        // Another launch after a crash may only replace a private protocol file.
        int file=openat(dir,filename,O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);
        if (file>=0) {
            char magic[prefix.size()];
            const bool known=fstat(file,&st)==0 && privateFile(st) &&
                read(file,magic,sizeof(magic))==ssize_t(sizeof(magic)) &&
                std::string_view(magic,sizeof(magic))==prefix;
            close(file);
            if (!known) return;
            own=st;
        } else if (errno!=ENOENT) return;
        active=replace("missing",micros(CLOCK_BOOTTIME));
        if (!active) own={};
    }

    bool sameFile() const {
        struct stat st{};
        if (fstatat(dir,filename,&st,AT_SYMLINK_NOFOLLOW)<0)
            return own.st_ino==0 && errno==ENOENT;
        return st.st_ino==own.st_ino && st.st_dev==own.st_dev && privateFile(st);
    }

    ~Impl() {
        if (own.st_ino!=0 && sameFile()) unlinkat(dir,filename,0);
        if (lock>=0) close(lock);
        if (dir>=0) close(dir);
    }

    bool replace(std::string_view code,Time stamp) {
        char tmp[maxBytes], line[maxBytes];
        const int count=std::snprintf(line,sizeof(line),"KTC1 %lld %.*s\n",
            static_cast<long long>(stamp),int(code.size()),code.data());
        if (count<=0 || static_cast<size_t>(count)>=sizeof(line)) return false;
        std::snprintf(tmp,sizeof(tmp),".ktc-hud-%ld-%lld",
                      static_cast<long>(getpid()),static_cast<long long>(stamp));
        const int file=openat(dir,tmp,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,privateMode);
        if (file<0) return false;
        struct stat st{};
        const bool written=fstat(file,&st)==0 && privateFile(st) &&
            write(file,line,static_cast<size_t>(count))==count;
        const bool closed=close(file)==0;
        if (!written || !closed || !sameFile() || renameat(dir,tmp,dir,filename)!=0) {
            unlinkat(dir,tmp,0);
            return false;
        }
        own=st;
        last=code;
        lastTime=stamp;
        return true;
    }
};

HudPublisher::HudPublisher():impl_(std::make_unique<Impl>()) {}
HudPublisher::~HudPublisher()=default;
bool HudPublisher::ready() const { return impl_->active; }

void HudPublisher::publish(const QJsonObject &sample,Time recordedBootUs) {
    if (!ready()) return;
    const auto published=sample_clock::currentStamp();
    const Time now=published.bootUs;
    const Time stamp=sample.value("mono_us").toInteger(-1);
    const Time elapsed=recordedBootUs ? sample_clock::ageUs({stamp,recordedBootUs},published)
                                      : stamp>0 ? published.monoUs-stamp : -1;
    const bool fresh=now>0 && stamp>0 && elapsed>=0 && elapsed<=maxAge;
    const auto code=fresh ? codeFor(sample) : std::string_view("missing");
    if (code==impl_->last && now>=impl_->lastTime && now-impl_->lastTime<usPerSecond)
        return;
    impl_->active=impl_->replace(code,fresh ? now-elapsed : now);
}
} // namespace ktc
