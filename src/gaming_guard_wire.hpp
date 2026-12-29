#pragma once
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string_view>
#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

namespace ktc::gaming::guard {
// One slot per whole boottime second. A lease is current for the remaining
// fraction and two more seconds, including any time spent asleep.
inline constexpr std::int64_t leaseSlots = 3;
// Zero length would mean "to EOF". Encode boot second zero as one byte.
inline constexpr off_t offset = 1;
// The rule accepts only this exact response from the trusted helper.
inline constexpr char held[] = "held-v1";
// Enough for a fixed path and a Linux decimal UID.
inline constexpr std::size_t pathBytes = 64;
// Disallow untrusted writers and privilege-bearing installations.
inline constexpr mode_t unsafeMode = S_IWGRP|S_IWOTH|S_ISUID|S_ISGID;

#ifdef KTC_GUARD_TEST
// Targets a private test tree and uses a deterministic suspend-aware clock.
inline const char *path(const char *absolute) noexcept {return absolute+1;}
inline uid_t owner() noexcept {return ::getuid();}
std::int64_t nowSlot() noexcept;
#else
inline const char *path(const char *absolute) noexcept {return absolute;}
inline uid_t owner() noexcept {return 0;}
inline std::int64_t nowSlot() noexcept {
    timespec ts{};
    if (::clock_gettime(CLOCK_BOOTTIME,&ts)!=0) return -1;
    return ts.tv_sec;
}
#endif

inline bool parseUid(std::string_view text, uid_t &uid) noexcept {
    if (text.empty() || text.front()=='0') return false;
    uid_t parsed{};
    const auto result=std::from_chars(text.data(),text.data()+text.size(),parsed);
    if (result.ec!=std::errc{} || result.ptr!=text.data()+text.size() ||
        parsed==std::numeric_limits<uid_t>::max()) return false;
    uid=parsed;
    return true;
}

inline bool trusted(const struct stat &s) noexcept {
    return s.st_uid==owner() && !(s.st_mode & unsafeMode);
}

// No content, write access or application-created files. Only the installed
// account and polkitd have read ACLs on this root-managed, per-UID inode.
inline int openLease(uid_t uid) noexcept {
    struct stat s{};
    if (::lstat(path("/run"),&s)!=0 || !trusted(s) || !S_ISDIR(s.st_mode)) return -1;
    char name[pathBytes]{};
    const int n=std::snprintf(name,sizeof(name),"/run/ktc-gaming-scan-%u",unsigned(uid));
    if (n<=0 || std::size_t(n)>=sizeof(name)) return -1;
    const int fd=::open(path(name),O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
    if (fd<0) return -1;
    if (::fstat(fd,&s)==0 && trusted(s) && S_ISREG(s.st_mode) && s.st_size==0 &&
        s.st_nlink==1 && s.st_mode==(S_IFREG|S_IRUSR|S_IWUSR|S_IRGRP)) return fd;
    ::close(fd);
    return -1;
}

// GETLK only asks about conflicts, it never acquires the hypothetical write
// lock. Linux reports the entire range of the existing OFD read lock.
inline bool active(uid_t uid) noexcept {
    const auto started=nowSlot();
    if (started<0) return false;
    const int fd=openLease(uid);
    if (fd<0) return false;
    struct flock range{};
    range.l_type=F_WRLCK;
    range.l_whence=SEEK_SET;
    range.l_len=offset;
    const bool match=::fcntl(fd,F_OFD_GETLK,&range)==0 && range.l_type==F_RDLCK &&
        range.l_pid==-1 && range.l_start==0 && range.l_len>=offset;
    ::close(fd);
    if (!match) return false;
    const auto now=nowSlot();
    const auto slot=range.l_len-offset;
    return now>=started && now>=slot && now-slot<leaseSlots;
}
}
