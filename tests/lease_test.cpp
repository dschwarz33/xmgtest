// SPDX-License-Identifier: GPL-2.0-only
// Compile the real ioctl, WMI/EC dispatch, watchdog and removal code against
// deterministic stand-ins. No kernel module, hardware or wall-clock sleeps.
#include "../driver/ktc_policy.h"
#include <atomic>
#include <cassert>
#include <mutex>
#include <semaphore>
#include <thread>
#include <climits>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <vector>

namespace {
using u8=std::uint8_t;
using u32=std::uint32_t;
constexpr int profile=0x15;
constexpr ktc_step stepRequest{KTC_ABI,85,90};
enum class Event { none, lock, cpu, gpu, rpm, mode, dutyA, dutyB, settle, prepare, setMode, setA, setB };
struct Delay {
    Event at{};
    unsigned long ms{};
    unsigned occurrence=1;
};
struct Write {
    ktc_field field;
    unsigned value;
    bool operator==(const Write &) const=default;
};
struct Firmware {
    int mode=profile;
    u32 a=120,b=140;
    int cpu=52;
    Delay delay{};
    bool ignoreRelease=false;
    int pins=0;
    unsigned reads=0;
    bool removing=false;
    bool cancelled=false;
    std::vector<Write> writes;
};
Firmware ec;
unsigned long jiffies;
void advance(Event event) {
    if (event!=ec.delay.at || --ec.delay.occurrence) return;
    jiffies+=ec.delay.ms;
    ec.delay={};
}
constexpr bool time_after_eq(unsigned long a,unsigned long b) { return static_cast<long>(a-b)>=0; }
constexpr bool time_before(unsigned long a,unsigned long b) { return !time_after_eq(a,b); }
constexpr unsigned long msecs_to_jiffies(unsigned long ms) { return ms; }
void usleep_range(int,int) {} // Only the injected firmware latency matters.
void msleep(unsigned long ms) { jiffies+=ms; advance(Event::settle); }

using s64=std::int64_t;
using atomic64_t=std::atomic<s64>;
#define ATOMIC64_INIT(val) (val)
void atomic64_inc(atomic64_t *v) { ++*v; }

// Stop a single caller at its first generation read, at the lock, or
// inside a mode write. Never assume a particular scheduling order.
enum class Pause { none, snapshot, entry, mode };
thread_local Pause pauseAt=Pause::none;
std::binary_semaphore arrived{0},resume{0};
void checkpoint(Pause at) {
    if (pauseAt!=at) return;
    pauseAt=Pause::none;
    arrived.release();
    resume.acquire();
}
s64 atomic64_read(const atomic64_t *v) {
    const auto snapshot=v->load();
    checkpoint(Pause::snapshot);
    return snapshot;
}
thread_local bool ktc_lock=false;
std::mutex controller;
void mutex_lock(bool *lock) {
    assert(!*lock);
    checkpoint(Pause::entry);
    controller.lock();
    advance(Event::lock);
    *lock=true;
}
bool mutex_trylock(bool *lock) {
    checkpoint(Pause::entry);
    if (*lock || !controller.try_lock()) return false;
    advance(Event::lock);
    *lock=true;
    return true;
}
void mutex_unlock(bool *lock) { assert(*lock); *lock=false; controller.unlock(); }
#define lockdep_assert_held(lock) assert(*(lock))
#define __user
#define READ_ONCE(val) (val)
#define ARRAY_SIZE(array) (sizeof(array)/sizeof((array)[0]))
#define pr_warn_ratelimited(...) ((void)0)
#define pr_err_ratelimited(...) ((void)0)
#define pr_warn(...) ((void)0)
constexpr int THIS_MODULE=1,MISC_DYNAMIC_MINOR=1,FMODE_WRITE=2,system_dfl_wq=1;
bool try_module_get(int) { assert(!ec.pins); ++ec.pins; return true; }
void module_put(int) {
    assert(ec.pins==1 && (!ec.removing || ec.cancelled));
    --ec.pins;
}
struct work_struct {};
struct Delayed { void (*run)(work_struct *); bool queued=false; };
#define DECLARE_DELAYED_WORK(name,fn) Delayed name{fn}
void mod_delayed_work(int,Delayed *item,unsigned long) { assert(ktc_lock); item->queued=true; }
void cancel_delayed_work_sync(Delayed *item) {
    assert(!ktc_lock);
    if (item->queued) {
        item->queued=false;
        item->run(nullptr); // Already dispatched when shutdown or removal began.
        assert(!item->queued);
    }
    ec.cancelled=true;
}
struct inode {};
struct file { int f_mode,f_flags; };
struct file_operations {
    int owner;
    long (*unlocked_ioctl)(file *,unsigned,unsigned long);
    int (*release)(inode *,file *);
};
struct miscdevice { int minor; const char *name; const file_operations *fops; int mode; };
int misc_register(miscdevice *) { return 0; }
void misc_deregister(miscdevice *) { ec.removing=true; }
int copy_to_user(void *dst,const void *src,std::size_t size) {
    assert(!ktc_lock && dst && src);
    std::memcpy(dst,src,size);
    return 0;
}
#define copy_from_user copy_to_user

struct ktc_device { int handle; };
struct device { ktc_device *sensor; };
struct platform_device { device dev; };
ktc_device *dev_get_drvdata(device *dev) { return dev->sensor; }
void ktc_clear_cache_locked(ktc_device *sensor) { assert(ktc_lock && sensor); }
#define DEFINE_SIMPLE_DEV_PM_OPS(name,pause,resume) static_assert(true)
constexpr int KTC_EC_DELAY_MIN_US=0,KTC_EC_DELAY_MAX_US=0,U8_MAX=UINT8_MAX,ACPI_TYPE_INTEGER=1;
using acpi_status=int;
union acpi_object { struct { int type; unsigned value; } integer; };
struct acpi_object_list { std::size_t count; acpi_object *pointer; };
bool acpi_has_method(int,const char *) { return true; }
#define ACPI_FAILURE(result) ((result)!=0)
int ktc_ec_read(ktc_device *,ktc_field field) {
    assert(ktc_lock);
    ++ec.reads;
    switch (field) {
    case KTC_MODE: advance(Event::mode); return ec.mode;
    case KTC_CPU_C: advance(Event::cpu); return ec.cpu;
    case KTC_GPU_C: advance(Event::gpu); return 48;
    default: assert(false); return -EINVAL;
    }
}
int ktc_rpm_locked(ktc_device *,int,ktc_rpm_access) {
    assert(ktc_lock);
    ++ec.reads;
    advance(Event::rpm);
    return 2200;
}
int acpi_evaluate_object(int,const char *,acpi_object_list *,void *);
struct wmi_device {} testBridge;
struct wmi_buffer { std::size_t length; void *data; };
struct wmi_device_id { const char *guid_string; };
struct wmi_driver {
    struct { const char *name; bool suppress_bind_attrs; } driver;
    const wmi_device_id *id_table;
    bool no_singleton;
    int (*probe)(wmi_device *,const void *);
    void (*remove)(wmi_device *);
    void (*shutdown)(wmi_device *);
};
int wmi_driver_register(wmi_driver *driver) { return driver->probe(&testBridge,nullptr); }
void wmi_driver_unregister(wmi_driver *driver) { driver->remove(&testBridge); }
int wmidev_invoke_method(wmi_device *,int,int,wmi_buffer *,wmi_buffer *,std::size_t);
void put_unaligned_le16(std::uint16_t field,u8 *data) {
    std::memcpy(data,&field,sizeof(field));
    advance(Event::prepare);
}
u32 get_unaligned_le32(void *data) { return *static_cast<u32 *>(data); }
void kfree(void *) {}

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "../driver/ktc_control.c"
#pragma GCC diagnostic pop

void dispatch(ktc_field field,unsigned value) {
    assert(ktc_lock && board && !ktc_expired());
    assert(applying || (field==KTC_MODE ? !(value&KTC_FULL) : value==KTC_PWM_MAX));
    ec.writes.push_back({field,value});
}
int acpi_evaluate_object(int,const char *name,acpi_object_list *args,void *) {
    assert(std::strcmp(name,"ECRW")==0 && args->count==2 && args->pointer[0].integer.value==KTC_MODE);
    const auto value=args->pointer[1].integer.value;
    checkpoint(Pause::mode);
    dispatch(KTC_MODE,value);
    if ((value&KTC_FULL) || !ec.ignoreRelease) ec.mode=static_cast<int>(value);
    advance(Event::setMode);
    return 0;
}
int wmidev_invoke_method(wmi_device *,int,int,wmi_buffer *input,wmi_buffer *output,std::size_t) {
    assert(ktc_lock && board && bridge);
    std::uint16_t field;
    const auto *data=static_cast<u8 *>(input->data);
    std::memcpy(&field,data,sizeof(field));
    assert(field==KTC_PWM_A || field==KTC_PWM_B);
    const bool first=field==KTC_PWM_A;
    auto &raw=first ? ec.a : ec.b;
    if (data[KTC_WMI_OPCODE]==KTC_WMI_WRITE) {
        dispatch(static_cast<ktc_field>(field),data[KTC_WMI_DATA]);
        raw=data[KTC_WMI_DATA];
        advance(first ? Event::setA : Event::setB);
    } else {
        ++ec.reads;
        advance(first ? Event::dutyA : Event::dutyB);
    }
    output->data=&raw;
    return 0;
}

file writer{FMODE_WRITE,O_RDWR|O_NONBLOCK},reader{0,O_RDONLY},observer{0,O_RDONLY|O_NONBLOCK};
long command(unsigned cmd,file &fd=writer) {
    return ktc_ioctl(&fd,cmd,reinterpret_cast<unsigned long>(&stepRequest));
}
ktc_status query(unsigned cmd,file &fd=writer) {
    ktc_status result{};
    assert(ktc_ioctl(&fd,cmd,reinterpret_cast<unsigned long>(&result))==0);
    assert(result.abi==KTC_ABI);
    return result;
}
void unavailable(const ktc_status &status,int error) {
    assert(status.error==error);
    assert(status.cpu_c==-1 && status.gpu_c==-1 && status.pwm1==-1 && status.pwm2==-1);
}
constexpr Write acquire{KTC_MODE,profile|KTC_FULL},release{KTC_MODE,profile};
constexpr Write maxA{KTC_PWM_A,KTC_PWM_MAX},maxB{KTC_PWM_B,KTC_PWM_MAX};
constexpr Write stepA{KTC_PWM_A,stepRequest.fan1*KTC_PWM_SCALE},stepB{KTC_PWM_B,stepRequest.fan2*KTC_PWM_SCALE};
struct Fixture {
    ktc_device sensor{};
    platform_device platform{&sensor};
    Fixture() {
        assert(!owner && !board && !policy.claimed && !applying && !ktc_lock);
        ec={};
        last_error=0;
        jiffies=0;
        assert(ktc_control_register(&sensor)==0 && board==&sensor && bridge==&testBridge);
    }
    ~Fixture() {
        if (board) ktc_control_remove(&platform);
        assert(ec.cancelled && !ec.pins && !recovery_pinned && !watchdog.queued && !bridge);
    }
    void start(unsigned cmd=KTC_START_QUIET) {
        assert(command(cmd)==0 && owner==&writer && watchdog.queued);
        assert((ec.writes==std::vector<Write>{acquire,maxA,maxB}));
        ec.writes.clear();
    }
    void released() const {
        assert(!owner && !applying && !policy.claimed && ec.mode==profile);
        auto state=query(KTC_GET);
        assert(!state.owner && state.mode==KTC_MAINBOARD);
        unavailable(state,-ETIMEDOUT);
    }
};

void startExpiry() {
    constexpr unsigned long budget=KTC_START_TIMEOUT_MS;
    static_assert(KTC_START_SETTLE_MS<budget && budget<KTC_WATCHDOG_MS);
    // Third mode read is the final check in ktc_field_write, after both
    // sample boundary reads. Never release a bit we didn't attempt to set.
    for (auto cmd:{KTC_START,KTC_START_QUIET}) {
        for (Delay delay: {Delay{Event::lock,budget},Delay{Event::cpu,2*budget},
                           Delay{Event::rpm,budget},Delay{Event::mode,budget,3}}) {
            Fixture trial;
            ec.delay=delay;
            assert(command(cmd)==-ETIMEDOUT && ec.writes.empty() && !watchdog.queued);
            trial.released();
        }
        for (Event event:{Event::setMode,Event::settle}) {
            Fixture trial;
            ec.delay={event,budget};
            assert(command(cmd)==-ETIMEDOUT);
            assert((ec.writes==std::vector<Write>{acquire,release}));
            trial.released();
        }
        for (Event event:{Event::setA,Event::setB}) {
            Fixture trial;
            ec.delay={event,budget};
            assert(command(cmd)==-ETIMEDOUT);
            std::vector<Write> expected{acquire,maxA};
            if (event==Event::setB) expected.push_back(maxB);
            expected.push_back(release);
            assert(ec.writes==expected);
            trial.released();
        }
        Fixture trial;
        ec.delay={Event::cpu,budget-KTC_START_SETTLE_MS-1};
        trial.start(cmd);
        assert(deadline==jiffies+KTC_WATCHDOG_MS);
    }
}

void stepExpiry() {
    struct Case { unsigned long left,delay; };
    constexpr Case cases[]={{5,0},{5,4},{5,5},{5,80},{25,80},{80,25},{80,80},
                            {2000,1999},{2000,2000},{2000,2100}};
    for (auto [left,delay]:cases) {
        Fixture trial;
        trial.start();
        jiffies=deadline-left;
        ec.delay={Event::cpu,delay};
        if (delay<left) {
            assert(command(KTC_STEP)==0 && deadline==jiffies+KTC_WATCHDOG_MS);
            assert((ec.writes==std::vector<Write>{stepA,stepB}));
        } else {
            assert(command(KTC_STEP)==-ETIMEDOUT);
            assert(ec.writes==std::vector<Write>{release});
            trial.released();
        }
    }
    // The first two prepare events are WMI reads of the previous pair.
    struct Stall { Event event; unsigned nth; unsigned writes; };
    constexpr Stall stalls[]={{Event::lock,1,0},{Event::rpm,2,0},{Event::mode,1,0},
                              {Event::prepare,3,0},{Event::setA,1,1},{Event::mode,2,1},
                              {Event::prepare,4,1},{Event::setB,1,2},{Event::dutyB,2,2},
                              {Event::mode,3,2}};
    for (auto [event,nth,writes]:stalls) {
        Fixture trial;
        trial.start();
        ec.delay={event,KTC_WATCHDOG_MS,nth};
        assert(command(KTC_STEP)==-ETIMEDOUT);
        std::vector<Write> expected{stepA,stepB};
        expected.resize(writes);
        expected.push_back(release);
        assert(ec.writes==expected);
        trial.released();
    }
    Fixture wrap;
    jiffies=ULONG_MAX-KTC_START_SETTLE_MS-KTC_WATCHDOG_MS+1;
    wrap.start();
    assert(!deadline);
    jiffies=ULONG_MAX;
    ec.delay={Event::mode,1};
    assert(command(KTC_STEP)==-ETIMEDOUT && ec.writes==std::vector<Write>{release});
    wrap.released();
}

void checkExpiry() {
    // One timed operation exhausts the remaining lease. Count the reads
    // actually issued, including the one already in flight, before handoff.
    struct Stall { Event event; unsigned occurrence,reads; };
    constexpr Stall stalls[]={{Event::lock,1,0},{Event::mode,1,1},{Event::cpu,1,2},
                              {Event::gpu,1,3},{Event::rpm,1,4},{Event::rpm,2,5},
                              {Event::prepare,1,5},{Event::dutyA,1,6},
                              {Event::prepare,2,6},{Event::dutyB,1,7},{Event::mode,2,8}};
    constexpr unsigned long stallMs=90; // Injected controller latency in milliseconds.
    for (auto cmd:{KTC_START,KTC_START_QUIET}) {
        for (auto [event,occurrence,reads]:stalls) {
            Fixture trial;
            trial.start(cmd);
            const auto leaseEnd=deadline;
            jiffies=leaseEnd-1;
            ec.delay={event,stallMs,occurrence};
            ec.reads=0;
            unavailable(query(KTC_CHECK,reader),-ETIMEDOUT);
            unavailable(query(KTC_CHECK),-ETIMEDOUT);
            unavailable(query(KTC_GET),-ETIMEDOUT);
            assert(ec.reads==reads && ec.writes.empty() && deadline==leaseEnd);
            assert(policy.recovery_mode && !last_error);
            // CHECK must not write. The waiting watchdog can hand over immediately.
            assert(watchdog.queued);
            watchdog.queued=false;
            watchdog.run(nullptr);
            assert(!watchdog.queued && ec.writes==std::vector<Write>{release});
            trial.released();
        }
    }
    {
        Fixture trial;
        jiffies=ULONG_MAX-KTC_START_SETTLE_MS-KTC_WATCHDOG_MS+1;
        trial.start();
        assert(!deadline);
        jiffies=ULONG_MAX-stallMs;
        ec.delay={Event::cpu,stallMs};
        auto before=query(KTC_CHECK,reader);
        assert(!before.error && before.mode==KTC_PROGRAM && jiffies==ULONG_MAX);
        ec.delay={Event::cpu,1};
        unavailable(query(KTC_CHECK,reader),-ETIMEDOUT);
        assert(jiffies==deadline && ec.writes.empty());
    }
    {
        Fixture trial;
        trial.start();
        ec.mode=profile;
        ec.delay={Event::mode,KTC_WATCHDOG_MS};
        unavailable(query(KTC_CHECK,reader),-EPIPE);
        assert(!owner && !policy.claimed && ec.writes.empty());
    }
    {
        Fixture trial;
        trial.start();
        ++ec.a;
        unavailable(query(KTC_CHECK,reader),-ESTALE);
        jiffies=deadline;
        ec.reads=0;
        unavailable(query(KTC_CHECK,reader),-ESTALE);
        assert(!ec.reads && ec.writes.empty());
    }
}

void stickyConflict() {
    for (auto cmd:{KTC_START,KTC_START_QUIET}) {
        for (int fault:{-ESTALE,-EIO}) {
            Fixture trial;
            trial.start(cmd);
            assert(command(KTC_STEP)==0);
            auto good=query(KTC_GET);
            assert(good.owner && !good.error && good.pwm1==static_cast<int>(stepRequest.fan1));
            ec.writes.clear();
            if (fault==-ESTALE) ++ec.a; // A half-step lost by integer rounding
            else ec.mode=KTC_MODE_INVALID;
            unavailable(query(KTC_CHECK,reader),fault);
            ec.a=stepA.value;
            ec.mode=acquire.value;
            for (file *fd:{&writer,&reader,&observer}) {
                auto stale=query(KTC_GET,*fd);
                assert(stale.mode==KTC_PROGRAM && stale.owner==(fd==&writer));
                unavailable(stale,fault);
            }
            unavailable(query(KTC_CHECK,reader),fault);
            unavailable(query(KTC_GET),fault);
            assert(ec.writes.empty() && owner==&writer);
            if (fault==-ESTALE) {
                assert(command(KTC_STOP)==0 && ec.writes==std::vector<Write>{release});
            } else {
                ec.mode=profile;
                unavailable(query(KTC_CHECK,reader),-EPIPE);
                assert(!owner && !policy.claimed && ec.writes.empty());
            }
            ec.writes.clear();
            trial.start(cmd);
            assert(!query(KTC_GET).error);
        }
    }
    Fixture transient;
    transient.start();
    assert(command(KTC_CHECK,observer)==-EBUSY);
    mutex_lock(&ktc_lock);
    assert(command(KTC_GET,observer)==-EAGAIN && command(KTC_CHECK,observer)==-EAGAIN);
    assert(ktc_close(nullptr,&observer)==0);
    mutex_unlock(&ktc_lock);
    ec.cpu=KTC_EC_MAX_C+1;
    unavailable(query(KTC_CHECK,reader),-ENODATA);
    assert(!query(KTC_GET).error && policy.recovery_mode);
    jiffies=deadline;
    unavailable(query(KTC_GET),-ETIMEDOUT);
    assert(ec.writes.empty());
}

void recovery() {
    for (bool remove:{false,true}) {
        Fixture trial;
        trial.start();
        assert(command(KTC_STEP)==0);
        ec.writes.clear();
        ec.ignoreRelease=true;
        ec.delay={Event::cpu,KTC_WATCHDOG_MS};
        assert(command(KTC_STEP)==-ETIMEDOUT);
        assert(!owner && policy.claimed && ec.pins==1 && recovery_pinned && watchdog.queued);
        // Expiry must not gate recovery cooling after a verified, ignored handoff.
        std::vector<Write> expected{release,maxA,maxB};
        expected.insert(expected.end(),KTC_RELEASE_ATTEMPTS-1,release);
        assert(ec.writes==expected);
        auto state=query(KTC_GET);
        assert(state.mode==KTC_RECOVERY && !state.owner);
        unavailable(state,-EIO);
        ktc_disconnect(&testBridge);
        assert(ec.pins==1 && policy.claimed && watchdog.queued);
        assert(ktc_connect(&testBridge,nullptr)==0);
        if (remove) {
            ktc_control_remove(&trial.platform);
            assert(!board && !bridge && !owner && !policy.claimed && !ec.pins);
            assert(!watchdog.queued && !recovery_pinned && ec.cancelled && last_error==-EIO);
            assert(command(KTC_STEP)==-ENODEV);
            assert(ktc_close(nullptr,&writer)==0);
        } else {
            ec.ignoreRelease=false;
            watchdog.queued=false;
            watchdog.run(nullptr);
            assert(!watchdog.queued && !ec.pins && !policy.claimed && ec.mode==profile);
        }
    }
    // No verified pair after a mid-write timeout. If firmware refuses
    // handoff, never write channel B or assume the previous pair survived.
    Fixture partial;
    partial.start();
    ec.ignoreRelease=true;
    ec.delay={Event::setA,KTC_WATCHDOG_MS};
    assert(command(KTC_STEP)==-ETIMEDOUT && ec.pins==1);
    std::vector<Write> expected{stepA};
    expected.insert(expected.end(),KTC_RELEASE_ATTEMPTS,release);
    assert(ec.writes==expected);
    ec.ignoreRelease=false;
    ktc_control_remove(&partial.platform);
    expected.push_back(release);
    assert(ec.writes==expected && ec.mode==profile && ec.cancelled && !ec.pins);
}

void shutdownBoundaries() {
    enum class Session { running, rejectedRelease, recovering };
    for (bool bridgeFirst:{false,true}) {
        for (auto state:{Session::running,Session::rejectedRelease,Session::recovering}) {
            Fixture trial;
            trial.start();
            assert(command(KTC_STEP)==0);
            ec.ignoreRelease=state!=Session::running;
            if (state==Session::recovering) {
                assert(command(KTC_STOP)==-EIO);
                assert(ec.pins==1 && watchdog.queued);
            }
            ec.writes.clear();
            auto shutdown=[&](bool wmi) {
                if (wmi) ktc_wmi.shutdown(&testBridge);
                else ktc_shutdown(&trial.platform);
            };
            shutdown(bridgeFirst);
            // Finish while the EC and WMI are both accessible. A rejected
            // release allows at most one verified fallback to full duty.
            std::vector<Write> expected{release};
            if (state==Session::rejectedRelease) {
                expected.push_back(maxA);
                expected.push_back(maxB);
            }
            if (ec.ignoreRelease) expected.insert(expected.end(),KTC_RELEASE_ATTEMPTS-1,release);
            assert(ec.writes==expected);
            assert(ec.cancelled && !watchdog.queued && !ec.pins && !owner);
            ec.writes.clear();
            ec.reads=0;
            ec.ignoreRelease=false;
            watchdog.run(nullptr);
            assert(command(KTC_START)<0);
            shutdown(!bridgeFirst);
            assert(!bridge && ktc_connect(&testBridge,nullptr)<0);
            (void)ktc_resume(&trial.platform.dev);
            assert(command(KTC_START_QUIET)<0);
            assert(command(KTC_STEP)<0);
            assert(ktc_close(nullptr,&writer)==0);
            for (auto cmd:{KTC_CHECK,KTC_GET}) {
                auto status=query(cmd,reader);
                assert(status.mode==KTC_UNAVAILABLE && !status.owner);
                unavailable(status,state==Session::running?-ESHUTDOWN:-EIO);
            }
            mutex_lock(&ktc_lock);
            assert(ktc_observer_rpm_locked(&trial.sensor,0)<0);
            mutex_unlock(&ktc_lock);
            ktc_control_remove(&trial.platform);
            assert(!watchdog.queued && ec.writes.empty() && !ec.reads && !ec.pins);
        }
    }

    // Failed suspend is reversible. Keep the retry alive until handoff.
    Fixture trial;
    trial.start();
    ec.ignoreRelease=true;
    assert(ktc_pause(&trial.platform.dev)==-EIO);
    assert(watchdog.queued && recovery_pinned && ec.pins==1);
    ec.ignoreRelease=false;
    watchdog.queued=false;
    watchdog.run(nullptr);
    assert(!watchdog.queued && !ec.pins && !policy.claimed);
    ec.writes.clear();
    trial.start();
    assert(ktc_pause(&trial.platform.dev)==0 && ec.writes==std::vector<Write>{release});
    assert(command(KTC_START)<0);
    assert(ktc_resume(&trial.platform.dev)==0);
    ec.writes.clear();
    trial.start();
}

void supersededCommands(Pause point) {
    for (bool same:{false,true}) {
        for (unsigned op:{unsigned(KTC_STOP),unsigned(KTC_STEP)}) {
            Fixture trial;
            trial.start(KTC_START);
            file other{FMODE_WRITE,O_RDWR|O_NONBLOCK};
            auto &next=same?writer:other;
            long result=0;
            std::jthread delayed([&]{pauseAt=point;result=command(op);});
            arrived.acquire();
            assert(command(KTC_STOP)==0 && !owner);
            jiffies+=KTC_WATCHDOG_MS+1;
            assert(command(KTC_START_QUIET,next)==0 && owner==&next);
            ec.writes.clear();
            resume.release();
            delayed.join();
            assert(result==-ESTALE && ec.writes.empty() && owner==&next);
            assert(command(KTC_STOP,next)==0 && ec.writes==std::vector<Write>{release});
        }
    }
}

void overtakenByStep(Pause point, int percent) {
    for (unsigned op:{unsigned(KTC_STEP),unsigned(KTC_STOP)}) {
        Fixture trial;
        trial.start();
        long result=0;
        std::jthread delayed([&]{pauseAt=point;result=command(op);});
        arrived.acquire();
        ktc_step newer{KTC_ABI,unsigned(percent),unsigned(percent)};
        assert(ktc_ioctl(&writer,KTC_STEP,reinterpret_cast<unsigned long>(&newer))==0);
        assert(ec.writes.size()==(percent==KTC_PERCENT_MAX ? 0 : KTC_FAN_COUNT));
        ec.writes.clear();
        resume.release();
        delayed.join();
        if (op==KTC_STEP) {
            assert(result==-ESTALE && ec.writes.empty() && owner==&writer);
            auto confirmed=query(KTC_GET);
            assert(confirmed.pwm1==percent && confirmed.pwm2==percent);
            assert(command(KTC_STOP)==0);
        } else {
            assert(!result && !owner && ec.writes==std::vector<Write>{release});
        }
    }
}
void leaseBoundaries() {
    for (auto point:{Pause::snapshot,Pause::entry}) {
        supersededCommands(point);
        // A renewed lease supersedes previous requests even at unchanged duty.
        overtakenByStep(point,KTC_PERCENT_MAX);
        overtakenByStep(point,KTC_PERCENT_MAX-1);
    }
    for (bool stop:{false,true}) {
        Fixture trial;
        if (stop) trial.start(KTC_START);
        file other{FMODE_WRITE,O_RDWR|O_NONBLOCK};
        std::jthread first([&] {
            pauseAt=Pause::mode;
            assert(command(stop?KTC_STOP:KTC_START)==0);
        });
        arrived.acquire();
        assert(command(KTC_START,other)==-EBUSY);
        assert(command(KTC_START_QUIET)==-EBUSY);
        assert(command(KTC_GET,observer)==-EAGAIN);
        resume.release();
        first.join();
        if (stop) {
            assert(!owner && ec.writes==std::vector<Write>{release});
        } else {
            assert((owner==&writer && ec.writes==std::vector<Write>{acquire,maxA,maxB}));
            assert(command(KTC_STOP)==0);
        }
    }
    // A START already inside ioctl must not observe a new idle window.
    Fixture trial;
    std::jthread delayed([]{pauseAt=Pause::entry;assert(command(KTC_START)==-EBUSY);});
    arrived.acquire();
    trial.start();
    assert(command(KTC_STOP)==0);
    ec.writes.clear();
    resume.release();
    delayed.join();
    assert(ec.writes.empty() && !owner);
}
}

int main() {
    leaseBoundaries();
    startExpiry();
    stepExpiry();
    checkExpiry();
    stickyConflict();
    recovery();
    shutdownBoundaries();
}
