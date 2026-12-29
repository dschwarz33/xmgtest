#include "gaming_guard.hpp"
#include "gaming_guard_wire.hpp"

#include <array>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>

namespace ktc::gaming {
namespace {
using guard::path;
using guard::trusted;
// Sufficient for the protocol marker, decimal UID and terminating newline.
constexpr std::size_t markerBytes=48;
// All path components are literal and must belong to the system administrator.
constexpr std::array directories={"/usr","/usr/libexec","/usr/share",
                                  "/usr/share/polkit-1","/usr/share/polkit-1/rules.d"};
// The two system-wide files are not part of the ordinary user installation.
constexpr char helper[]="/usr/libexec/ktc-scan-probe";
constexpr char rule[]="/usr/share/polkit-1/rules.d/35-ktc-gaming-scan.rules";

bool installed(uid_t uid) noexcept {
    struct stat s{};
    for (const auto *dir:directories) {
        if (::lstat(path(dir),&s)!=0 || !trusted(s) || !S_ISDIR(s.st_mode)) return false;
    }
    if (::lstat(path(helper),&s)!=0 || !trusted(s) || !S_ISREG(s.st_mode) ||
        !(s.st_mode & S_IXOTH) || s.st_size<=0) return false;
    const int fd=::open(path(rule),O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
    if (fd<0) return false;
    std::array<char,markerBytes> expected{},actual{};
    const int n=std::snprintf(expected.data(),expected.size(),"// ktc-scan-v1 %u\n",unsigned(uid));
    const bool ready=::fstat(fd,&s)==0 && trusted(s) && S_ISREG(s.st_mode) &&
        (s.st_mode & S_IROTH) && n>0 && std::size_t(n)<expected.size() && s.st_size>n &&
        ::read(fd,actual.data(),std::size_t(n))==n && expected==actual;
    ::close(fd);
    return ready;
}

bool sameInode(int first,int second) noexcept {
    struct stat a{},b{};
    return ::fstat(first,&a)==0 && ::fstat(second,&b)==0 &&
           a.st_dev==b.st_dev && a.st_ino==b.st_ino;
}
}

ScanGuard::~ScanGuard() {release();}

bool ScanGuard::refresh() noexcept {
    const auto uid=::getuid();
    const auto slot=guard::nowSlot();
    if (slot<0 || slot<slot_ || slot>std::numeric_limits<off_t>::max()-guard::offset ||
        uid==0 || uid!=::geteuid() || !installed(uid)) {
        release();
        return false;
    }
    const int current=guard::openLease(uid);
    if (current<0) {
        release();
        return false;
    }
    if (fd_<0) {
        // Linux tmpfs treats flock and OFD locks independently. A second
        // controller must not be able to renew or cancel the first owner.
        if (::flock(current,LOCK_EX|LOCK_NB)!=0) {
            ::close(current);
            return false;
        }
        fd_=current;
    } else {
        const bool same=sameInode(fd_,current);
        ::close(current);
        if (!same) {
            release();
            return false;
        }
    }
    // Extending the same OFD read lock is atomic. No bytes are written,
    // no worker is created and there is no listener in polkit's private netns.
    struct flock range{};
    range.l_type=F_RDLCK;
    range.l_whence=SEEK_SET;
    range.l_len=static_cast<off_t>(slot)+guard::offset;
    const bool set=::fcntl(fd_,F_OFD_SETLK,&range)==0;
    const auto finished=guard::nowSlot();
    if (!set || finished<slot || finished-slot>=guard::leaseSlots) {
        release();
        return false;
    }
    slot_=slot;
    return true;
}

void ScanGuard::release() noexcept {
    if (fd_<0) return;
    struct flock range{};
    range.l_type=F_UNLCK;
    range.l_whence=SEEK_SET;
    ::fcntl(fd_,F_OFD_SETLK,&range);
    ::flock(fd_,LOCK_UN);
    ::close(fd_);
    fd_=-1;
    slot_=-1;
}
}
