#pragma once

#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <fcntl.h>
#include <memory>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>

class QJsonObject;
namespace ktc {

// No Qt, device access, shell or journal in the short-lived overlay reader.
namespace hud {
using Time = std::int64_t;
constexpr Time usPerSecond = 1'000'000;
constexpr Time maxAge = 3*usPerSecond;
constexpr size_t maxBytes = 64;
constexpr auto filename = "ktc-hud-v1";
constexpr auto unavailable = "DIAGNOSE NICHT AKTUELL";
constexpr std::string_view prefix = "KTC1 ";
struct Label { std::string_view code; const char *text; };
constexpr Label labels[]{
    {"thermal","WARNUNG Temperaturgrenze"},
    {"external","WARNUNG Externes GPU-Bremssignal"},
    {"signal","WARNUNG AMD PROCHOT"},
    {"low_clock","HINWEIS CPU unter 1 GHz, Ursache offen"},
    {"warm","HINWEIS Hohe Temperatur"},
    {"power","HINWEIS Leistungsgrenze"},
    {"current","HINWEIS Stromgrenze"},
    {"live","DIAGNOSE AKTIV"},
    {"missing",unavailable}
};

inline Time micros(clockid_t clock) {
    constexpr Time nsPerUs = 1000;
    timespec t{};
    if (clock_gettime(clock,&t)!=0) return -1;
    return t.tv_sec*usPerSecond+t.tv_nsec/nsPerUs;
}

inline int directory() {
    const char *path=std::getenv("XDG_RUNTIME_DIR");
    if (!path || path[0]!='/') return -1;
    int fd=open(path,O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC|O_RDONLY);
    if (fd<0) return -1;
    struct stat st{};
    if (fstat(fd,&st)!=0 || st.st_uid!=getuid() || (st.st_mode&0777)!=0700) {
        close(fd);
        return -1;
    }
    return fd;
}

inline bool privateFile(const struct stat &st) {
    return S_ISREG(st.st_mode) && st.st_uid==getuid() && st.st_nlink==1 &&
           (st.st_mode&0777)==0600;
}

inline const char *decode(std::string_view record,Time now) {
    if (record.size()>maxBytes || !record.starts_with(prefix) || record.back()!='\n')
        return unavailable;
    record.remove_prefix(prefix.size());
    record.remove_suffix(1);
    Time stamp{};
    const char *end=record.data()+record.size();
    const auto result=std::from_chars(record.data(),end,stamp);
    if (result.ec!=std::errc{} || result.ptr==end || *result.ptr!=' ' ||
        stamp<=0 || stamp>now || now-stamp>maxAge) return unavailable;
    const std::string_view code(result.ptr+1,end);
    for (const auto &entry:labels)
        if (entry.code==code) return entry.text;
    return unavailable;
}

inline const char *readStatus() {
    const int dir=directory();
    if (dir<0) return unavailable;
    const int file=openat(dir,filename,O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);
    close(dir);
    if (file<0) return unavailable;
    char bytes[maxBytes];
    struct stat st{};
    const char *result=unavailable;
    if (fstat(file,&st)==0 && privateFile(st) && st.st_size>0 &&
        st.st_size<=static_cast<off_t>(maxBytes)) {
        const auto n=read(file,bytes,sizeof(bytes));
        if (n==st.st_size)
            result=decode({bytes,static_cast<size_t>(n)},micros(CLOCK_BOOTTIME));
    }
    close(file);
    return result;
}
} // namespace hud

class HudPublisher final {
public:
    HudPublisher();
    ~HudPublisher();
    [[nodiscard]] bool ready() const;
    void publish(const QJsonObject &sample,hud::Time recordedBootUs=0);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace ktc
