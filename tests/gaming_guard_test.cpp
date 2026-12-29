#include "gaming_guard.hpp"
#include "gaming_guard_wire.hpp"

#include <fcntl.h>
#include <cassert>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>

#ifndef KTC_GUARD_TEST
#error "Only use the isolated scan-guard test protocol"
#endif

namespace {
namespace fs=std::filesystem;
namespace protocol=ktc::gaming::guard;
using ktc::gaming::ScanGuard;
// Return code recognized as skipped by CTest for isolated sandboxes.
constexpr int skipped=77;
// Synthetic boottime, in seconds since boot.
std::int64_t second=100;
std::int64_t clockStep=0;
// The paths in this fixture are relative to the private test directory.
constexpr auto helper="usr/libexec/ktc-scan-probe";
constexpr auto rule="usr/share/polkit-1/rules.d/35-ktc-gaming-scan.rules";

struct Fixture {
    const fs::path original=fs::current_path();
    fs::path dir;
    Fixture() {
        auto pattern=(fs::temp_directory_path()/"ktc-guard-test-XXXXXX").string();
        assert(::mkdtemp(pattern.data()));
        dir=fs::absolute(pattern);
        fs::current_path(dir);
        fs::create_directories(fs::path(rule).parent_path());
        fs::create_directories(fs::path(helper).parent_path());
        fs::create_directory("run");
        file("run/ktc-gaming-scan-"+std::to_string(::getuid()),"",0640);
    }
    ~Fixture() {
        fs::current_path(original);
        fs::remove_all(dir);
    }
    static void file(const fs::path &where,const std::string &text,mode_t mode) {
        std::ofstream out(where);
        out<<text;
        out.close();
        assert(out && ::chmod(where.c_str(),mode)==0);
    }
    static void activate(uid_t uid) {
        file(rule,"// ktc-scan-v1 "+std::to_string(uid)+"\nexample\n",0644);
        file(helper,"fixture",0755);
    }
};

void arguments() {
    uid_t parsed=123;
    for (const char *bad:{"","0","00","0999","+999","-2","42x","42\n"," 2","4294967295","4294967296"})
        assert(!protocol::parseUid(bad,parsed) && parsed==123);
    assert(protocol::parseUid("1000",parsed) && parsed==1000);
}

void trust(uid_t uid) {
    ScanGuard g;
    assert(!g.refresh());
    Fixture::activate(uid+1);
    assert(!g.refresh());
    Fixture::activate(uid);
    assert(::chmod(helper,0777)==0 && !g.refresh());
    assert(::chmod(helper,0644)==0 && !g.refresh());
    assert(::chmod(helper,0755)==0);
    assert(::chmod(rule,0664)==0 && !g.refresh());
    assert(::chmod(rule,0644)==0);
    assert(::chmod("usr/share",0777)==0 && !g.refresh());
    assert(::chmod("usr/share",0755)==0);
    fs::rename(rule,"old");
    fs::create_symlink(fs::absolute("old"),rule);
    assert(!g.refresh());
    fs::remove(rule);
    fs::rename("old",rule);
    assert(g.refresh() && protocol::active(uid));
    fs::remove(helper);
    assert(!g.refresh() && !protocol::active(uid));
    Fixture::activate(uid);
    assert(g.refresh());
    fs::remove(rule);
    assert(!g.refresh() && !protocol::active(uid));
}

void lease(uid_t uid) {
    Fixture::activate(uid);
    ScanGuard other;
    {
        ScanGuard g;
        assert(!protocol::active(uid));
        assert(g.refresh() && g.refresh() && protocol::active(uid));
        assert(!protocol::active(uid+1));
        assert(!other.refresh());
        ++second;
        assert(!other.refresh());
        assert(g.refresh() && protocol::active(uid));
        second+=protocol::leaseSlots-1;
        assert(protocol::active(uid));
        ++second;
        assert(!protocol::active(uid));
        assert(g.refresh());
        g.release();
        g.release();
        assert(!protocol::active(uid));
        assert(g.refresh() && protocol::active(uid));
    }
    assert(!protocol::active(uid));
    assert(other.refresh() && protocol::active(uid));
    clockStep=protocol::leaseSlots;
    assert(!protocol::active(uid));
    assert(!other.refresh());
    clockStep=0;
    assert(!protocol::active(uid));
    assert(other.refresh());
    second=-1;
    assert(!other.refresh() && !protocol::active(uid));
    second=200;
    assert(!protocol::active(uid));
}

void abruptExit(uid_t uid) {
    // The test process and the child use different open file descriptions,
    // just like polkit and the application. No timer or scheduler dependency.
    int ready[2]{},done[2]{};
    assert(::pipe(ready)==0 && ::pipe(done)==0);
    const auto pid=::fork();
    assert(pid>=0);
    if (!pid) {
        ::close(ready[0]);
        ::close(done[1]);
        ScanGuard g;
        char reply=g.refresh()?'Y':'N';
        if (::write(ready[1],&reply,sizeof(reply))!=sizeof(reply) ||
            ::read(done[0],&reply,sizeof(reply))!=sizeof(reply)) ::_exit(EXIT_FAILURE);
        // Deliberately skip C++ destruction. Only kernel cleanup can release.
        ::_exit(EXIT_SUCCESS);
    }
    ::close(ready[1]);
    ::close(done[0]);
    char reply{};
    assert(::read(ready[0],&reply,sizeof(reply))==sizeof(reply) && reply=='Y');
    assert(protocol::active(uid));
    ScanGuard competing;
    assert(!competing.refresh());
    assert(::write(done[1],&reply,sizeof(reply))==sizeof(reply));
    ::close(ready[0]);
    ::close(done[1]);
    int status{};
    assert(::waitpid(pid,&status,0)==pid && WIFEXITED(status) && WEXITSTATUS(status)==0);
    assert(!protocol::active(uid));
    assert(competing.refresh());
}

void replaced(uid_t uid) {
    ScanGuard g;
    const auto name="run/ktc-gaming-scan-"+std::to_string(uid);
    assert(g.refresh() && protocol::active(uid));
    fs::rename(name,"stale");
    Fixture::file(name,"",0640);
    assert(!protocol::active(uid) && !g.refresh());
    assert(g.refresh() && protocol::active(uid));
    assert(::chmod(name.c_str(),0644)==0 && !protocol::active(uid) && !g.refresh());
    Fixture::file(name,"spoofed",0640);
    assert(!g.refresh());
    fs::remove(name);
    fs::create_symlink(fs::absolute("stale"),name);
    assert(!g.refresh() && !protocol::active(uid));
}
}

std::int64_t ktc::gaming::guard::nowSlot() noexcept {
    const auto now=second;
    second+=clockStep;
    return now;
}

int main() {
    ::umask(0077);
    arguments();
    const auto uid=::getuid();
    if (uid==0) return skipped;
    const Fixture fixture;
    trust(uid);
    lease(uid);
    abruptExit(uid);
    replaced(uid);
    return EXIT_SUCCESS;
}
