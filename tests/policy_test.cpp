// SPDX-License-Identifier: GPL-2.0-only
// Offline conformance checks for the shared EC policy. No device files,
// kernel ioctls or actual controller access.
#include "../driver/ktc_policy.h"
#include <array>
#include <cassert>
#include <climits>
#include <cstdlib>
#include <optional>
#include <vector>

namespace {
constexpr int initialFlags=0x95,changedFlags=0x26;
constexpr int invalidMode=0xff;
constexpr ktc_step normal{KTC_ABI,72,84};
static_assert((initialFlags & KTC_FULL)==0 && (changedFlags & KTC_FULL)==0);
static_assert(KTC_PWM_MAX==200 && KTC_FULL==0x40);
static_assert(KTC_ABI==1 && KTC_PERCENT_MIN==60 && KTC_QUIET_MIN==30);
static_assert(KTC_START_QUIET!=KTC_START && KTC_QUIET_V1==1U);
static_assert(KTC_QUIET_RECOVERY==2U && (KTC_QUIET_V1 & KTC_QUIET_RECOVERY)==0);
static_assert(_IOC_DIR(KTC_QUIET_CAPS)==_IOC_READ && _IOC_SIZE(KTC_QUIET_CAPS)==sizeof(__u32));

enum class Fault { none, rejected, ignored, lostAck, raced };
struct Write {
    ktc_field field;
    int value;
    bool operator==(const Write &) const=default;
};
struct Register {
    int value;
    int reads=0;
    Fault fault=Fault::none;
    // A bounded series of read overrides models a delayed EC or a race.
    int overrideAt=0;
    int remaining=0;
    int overrideValue=0;
    void after(int count,int reply,int duration=1) {
        overrideAt=reads+count;
        remaining=duration;
        overrideValue=reply;
    }
};
struct Fake {
    std::array<unsigned,KTC_RPM_CACHE_ONLY+1> readsByAccess{};
    Register cpu{67},gpu{62},mode{initialFlags},pwmA{130},pwmB{142};
    std::array<int,KTC_FAN_COUNT> rpm{4300,4500};
    std::vector<Write> writes;
    struct Failure { ktc_field channel; int reason, expected, observed; };
    std::vector<Failure> errors;
    bool settled=false;
    std::optional<ktc_field> dropModeAfterWrite;
    Register &reg(ktc_field field) {
        switch (field) {
        case KTC_MODE: return mode;
        case KTC_CPU_C: return cpu;
        case KTC_GPU_C: return gpu;
        case KTC_PWM_A: return pwmA;
        case KTC_PWM_B: return pwmB;
        }
        std::abort();
    }
};
Fake ec;
int readField(ktc_field field) {
    auto &r=ec.reg(field);
    if (++r.reads>=r.overrideAt && r.remaining>0) {
        --r.remaining;
        return r.overrideValue;
    }
    return r.value;
}
int writeField(ktc_field field,unsigned value) {
    assert(field==KTC_MODE || field==KTC_PWM_A || field==KTC_PWM_B);
    auto &r=ec.reg(field);
    if (field==KTC_MODE) {
        int observed=r.value;
        if (r.fault==Fault::raced) {
            observed=changedFlags|int(value&KTC_FULL);
            r.value=changedFlags|KTC_FULL; // another owner before the next read
        }
        if (int error=ktc_mode_transition(observed,value)) return error;
    }
    ec.writes.push_back({field,int(value)});
    if (r.fault==Fault::rejected) return -EIO;
    if (r.fault==Fault::ignored) return 0;
    r.value=int(value);
    if (ec.dropModeAfterWrite==field) ec.mode.value=changedFlags;
    return r.fault==Fault::lostAck ? -EIO : 0;
}
int tachometer(int channel,ktc_rpm_access access) {
    ec.readsByAccess.at(access)++;
    return ec.rpm.at(channel);
}
void fault(ktc_field field,int reason,int expected,int observed) {
    ec.errors.push_back({field,reason,expected,observed});
}
void settleStart() {
    assert(!ec.settled && (ec.mode.value&KTC_FULL));
    assert(ec.writes.size()==1 && ec.writes.front().field==KTC_MODE);
    ec.settled=true;
}
constexpr ktc_io io{readField,writeField,tachometer,fault,settleStart,[]{ return false; }};
ktc_policy fresh() {
    ec=Fake{};
    return {&io,false,-1,-1,false,-1,-1,0};
}
void assertTemperatures(const ktc_policy &policy,bool owner,int cpu=-1,int gpu=-1) {
    ktc_status status{};
    status.owner=owner;
    ktc_step_temperatures(&policy,&status);
    assert(status.cpu_c==cpu && status.gpu_c==gpu);
}
ktc_policy acquired(bool quiet=false) {
    auto p=fresh();
    assert(ktc_take(&p,quiet)==0 && p.claimed && p.quiet==quiet);
    assertTemperatures(p,true);
    assertTemperatures(p,false);
    const std::vector<Write> expected{{KTC_MODE,initialFlags|KTC_FULL},
                                       {KTC_PWM_A,KTC_PWM_MAX},{KTC_PWM_B,KTC_PWM_MAX}};
    assert(ec.writes==expected);
    assert(p.pwm1==KTC_PERCENT_MAX && p.pwm2==KTC_PERCENT_MAX);
    ec.writes.clear();
    return p;
}
// The kernel's watchdog, release and failed-step handlers use this operation.
// This exercises the handback policy, not the kernel timer or scheduler.
void handback(ktc_policy &p,int expected=initialFlags) {
    assert(ktc_give_back(&p)==0);
    assert(!p.claimed && !p.quiet && !p.recovery_mode && ec.mode.value==expected);
    assert(p.step_cpu_c==-1 && p.step_gpu_c==-1);
    assertTemperatures(p,true);
    assert(p.pwm1==-1 && p.pwm2==-1);
    ec.writes.clear();
    assert(ktc_give_back(&p)==0 && ec.writes.empty());
}

void accessModes() {
    for (bool quiet : {false,true}) {
        auto p=fresh();
        ktc_status state{};
        assert(ktc_inspect(&p,&state)==0);
        assert(ec.readsByAccess[KTC_RPM_OBSERVE]==KTC_FAN_COUNT);
        assert(ec.readsByAccess[KTC_RPM_CONTROL]==0);
        assert(ktc_take(&p,quiet)==0);
        assert(ec.readsByAccess[KTC_RPM_CONTROL]==KTC_FAN_COUNT);
        assert(ktc_feed(&p,&normal)==0);
        assert(ec.readsByAccess[KTC_RPM_CONTROL]==2*KTC_FAN_COUNT);
        assert(ktc_inspect(&p,&state)==0);
        assert(ec.readsByAccess[KTC_RPM_OBSERVE]==2*KTC_FAN_COUNT);
        assert(ec.readsByAccess[KTC_RPM_CACHE_ONLY]==0);
        assert(ktc_give_back(&p)==0);
    }
}

void preflight() {
    auto p=fresh();
    ktc_status status{};
    assert(ktc_inspect(&p,&status)==0 && !p.claimed);
    assert(status.cpu_c==67 && status.gpu_c==62 && status.pwm1==65 && status.pwm2==71);
    assert(ktc_feed(&p,&normal)==-EPERM);
    assert(ktc_program_pair(&p,normal.fan1,normal.fan2)==-EPIPE);
    assert(ec.writes.empty());

    auto deny=[&](int reason) {
        assert(ktc_inspect(&p,&status)==reason && ktc_take(&p,false)==reason);
        assert(status.cpu_c==-1 && status.gpu_c==-1 && status.pwm1==-1 && status.pwm2==-1);
        assert(!p.claimed && ktc_give_back(&p)==0 && ec.writes.empty());
    };
    for (auto field:{KTC_CPU_C,KTC_GPU_C})
        for (int value:{-EIO,KTC_EC_MIN_C-1,KTC_EC_MAX_C+1}) {
            p=fresh();
            ec.reg(field).value=value;
            deny(-ENODATA);
        }
    for (int channel=0;channel<KTC_FAN_COUNT;++channel)
        for (int value:{-EIO,0,KTC_FAN_MIN_RPM-1,KTC_MAX_RPM+1}) {
            p=fresh();
            ec.rpm[channel]=value;
            deny(-ENODATA);
        }
    for (auto field:{KTC_PWM_A,KTC_PWM_B})
        for (int value:{-ETIMEDOUT,0,KTC_PWM_MAX+1}) {
            p=fresh();
            ec.reg(field).value=value;
            deny(-EPROTO);
        }
    for (int mode:{-EIO,invalidMode,invalidMode+1}) {
        p=fresh();
        ec.mode.value=mode;
        deny(-EIO);
    }
    p=fresh();
    ec.mode.value|=KTC_FULL;
    deny(-EBUSY);
    p=fresh();
    ec.mode.after(2,initialFlags|KTC_FULL); // another owner just before takeover
    assert(ktc_take(&p,false)<0 && !p.claimed && ec.writes.empty());
}
void modeBytes() {
    for (int value=0;value<=invalidMode;++value) {
        auto p=fresh();
        ec.mode.value=value;
        if ((value & KTC_FULL) || (value | KTC_FULL)==invalidMode) {
            // Never write 0xff. That sentinel would make release impossible.
            assert(ktc_take(&p,false)<0 && !p.claimed && ec.writes.empty());
            continue;
        }
        assert(ktc_take(&p,false)==0 && ec.mode.value==(value|KTC_FULL));
        handback(p,value);
    }
    auto p=acquired();
    assert(ktc_take(&p,false)==-EBUSY && ec.writes.empty());
    ec.mode.value=changedFlags|KTC_FULL;
    assert(ktc_give_back(&p)==0 && ec.mode.value==changedFlags);
    assert((ec.writes==std::vector<Write>{{KTC_MODE,changedFlags}}));
}
void setpoints() {
    auto p=acquired();
    assert(ktc_feed(&p,&normal)==0);
    assert((ec.writes==std::vector<Write>{{KTC_PWM_A,144},{KTC_PWM_B,168}}));
    ec.writes.clear();
    auto aReads=ec.pwmA.reads,bReads=ec.pwmB.reads;
    assert(ktc_feed(&p,&normal)==0 && ec.writes.empty());
    assert(ec.pwmA.reads>aReads && ec.pwmB.reads>bReads);
    const ktc_step right{KTC_ABI,normal.fan1,92};
    assert(ktc_feed(&p,&right)==0);
    assert((ec.writes==std::vector<Write>{{KTC_PWM_B,184}}));
    ec.writes.clear();
    const ktc_step left{KTC_ABI,67,right.fan2};
    assert(ktc_feed(&p,&left)==0);
    assert((ec.writes==std::vector<Write>{{KTC_PWM_A,134}}));
    for (unsigned duty=KTC_PERCENT_MIN;duty<=KTC_PERCENT_MAX;++duty) {
        const ktc_step step{KTC_ABI,duty,KTC_PERCENT_MAX-(duty-KTC_PERCENT_MIN)};
        assert(ktc_feed(&p,&step)==0);
        assert(p.pwm1==int(step.fan1) && p.pwm2==int(step.fan2));
        assert(ec.pwmA.value==p.pwm1*KTC_PWM_SCALE && ec.pwmB.value==p.pwm2*KTC_PWM_SCALE);
    }
    handback(p);
    for (auto field:{KTC_CPU_C,KTC_GPU_C}) {
        p=acquired();
        ec.reg(field).value=KTC_EC_FULL_C-1;
        assert(ktc_feed(&p,&normal)==0 && p.pwm1==int(normal.fan1));
        ec.reg(field).value=KTC_EC_FULL_C;
        assert(ktc_feed(&p,&normal)==0 && p.pwm1==KTC_PERCENT_MAX && p.pwm2==KTC_PERCENT_MAX);
        assert(ec.pwmA.value==KTC_PWM_MAX && ec.pwmB.value==KTC_PWM_MAX);
        ec.writes.clear();
        ec.reg(field).value=KTC_EC_MAX_C;
        assert(ktc_feed(&p,&normal)==0 && ec.writes.empty());
        handback(p);
    }
}
void quietTemperatures() {
    // Exercise both sides of every threshold, independently of the user curve.
    struct Range { int from,through; unsigned lowest; };
    constexpr Range cases[]{
        {KTC_EC_MIN_C,54,30}, {55,59,35}, {60,64,40}, {65,69,50},
        {70,74,60}, {75,79,80}, {80,84,95}, {85,KTC_EC_MAX_C,100}
    };
    for (auto source:{KTC_CPU_C,KTC_GPU_C}) {
        auto p=acquired(true);
        ec.cpu.value=ec.gpu.value=KTC_EC_MIN_C;
        for (const auto &range:cases) {
            for (int c=range.from;c<=range.through;++c) {
                ec.reg(source).value=c;
                const ktc_step atFloor{KTC_ABI,range.lowest,range.lowest};
                assert(ktc_feed(&p,&atFloor)==0);
                assert(p.pwm1==int(range.lowest) && p.pwm2==int(range.lowest));
                assert(ec.pwmA.value==p.pwm1*KTC_PWM_SCALE && ec.pwmB.value==p.pwm2*KTC_PWM_SCALE);
                assertTemperatures(p,true,ec.cpu.value,ec.gpu.value);
                assertTemperatures(p,false);
                // A single channel just below the floor must not force its
                // partner to full speed, except at the 85 °C override.
                for (bool left:{false,true}) {
                    const unsigned lower=range.lowest>KTC_QUIET_MIN ? range.lowest-1 : KTC_QUIET_MIN;
                    const unsigned higher=range.lowest<KTC_PERCENT_MAX ? range.lowest+1 : KTC_PERCENT_MAX;
                    const ktc_step request{KTC_ABI,left?lower:higher,left?higher:lower};
                    const int expected1=int(left?range.lowest:higher);
                    const int expected2=int(left?higher:range.lowest);
                    assert(ktc_feed(&p,&request)==0);
                    assert(p.pwm1==expected1 && p.pwm2==expected2);
                    assert(ec.pwmA.value==expected1*KTC_PWM_SCALE && ec.pwmB.value==expected2*KTC_PWM_SCALE);
                    ec.writes.clear();
                    assert(ktc_feed(&p,&request)==0 && ec.writes.empty());
                }
                const ktc_step lowestPair{KTC_ABI,KTC_QUIET_MIN,KTC_QUIET_MIN};
                assert(ktc_feed(&p,&lowestPair)==0);
                assert(p.pwm1==int(range.lowest) && p.pwm2==int(range.lowest));
            }
        }
        handback(p);
    }
}
void quietReply() {
    auto p=acquired(true);
    const ktc_step request{KTC_ABI,34,57};
    ec.cpu.value=54;
    ec.gpu.value=45;
    assert(ktc_feed(&p,&request)==0 && p.pwm1==34 && p.pwm2==57);
    assertTemperatures(p,true,54,45);
    // CHECK samples live EC values. It must leave the prior confirmed pair intact.
    ec.cpu.value=55;
    ktc_status current{};
    assert(ktc_inspect(&p,&current)==0 && current.cpu_c==55);
    assertTemperatures(p,true,54,45);
    assert(ktc_feed(&p,&request)==0 && p.pwm1==35 && p.pwm2==57);
    assertTemperatures(p,true,55,45);
    assertTemperatures(p,false);
    ec.gpu.value=65;
    ec.pwmA.fault=Fault::ignored;
    assert(ktc_feed(&p,&request)==-EBADMSG);
    assertTemperatures(p,true,55,45);
    handback(p);
    p=acquired();
    assert(ktc_feed(&p,&normal)==0);
    assertTemperatures(p,true);
    handback(p);
}
void quietLease() {
    const ktc_step low{KTC_ABI,KTC_QUIET_MIN,KTC_QUIET_MIN};
    auto p=acquired();
    ec.cpu.value=ec.gpu.value=50;
    assert(ktc_take(&p,true)==-EBUSY && !p.quiet);
    assert(ktc_feed(&p,&low)==-EINVAL && ec.writes.empty());
    assert(ktc_program_pair(&p,low.fan1,low.fan2)==-ERANGE && ec.writes.empty());
    handback(p);
    p=acquired(true);
    ec.cpu.value=ec.gpu.value=50;
    assert(ktc_take(&p,false)==-EBUSY && p.quiet);
    assert(ktc_feed(&p,&low)==0 && p.pwm1==KTC_QUIET_MIN && p.pwm2==KTC_QUIET_MIN);
    handback(p);
    // A fresh standard session on the same device must not inherit quiet.
    ec.settled=false;
    assert(ktc_take(&p,false)==0 && !p.quiet);
    assert(ktc_feed(&p,&low)==-EINVAL);
    handback(p);

    for (unsigned invalid:{0U,unsigned(KTC_QUIET_MIN-1),unsigned(KTC_PERCENT_MAX+1),UINT_MAX}) {
        for (bool left:{false,true}) {
            p=acquired(true);
            auto bad=low;
            (left ? bad.fan1 : bad.fan2)=invalid;
            assert(ktc_feed(&p,&bad)==-EINVAL && ec.writes.empty());
            assert(ktc_program_pair(&p,bad.fan1,bad.fan2)==-ERANGE && ec.writes.empty());
            handback(p);
        }
    }
    p=fresh();
    ec.pwmB.fault=Fault::ignored;
    assert(ktc_take(&p,true)==-EBADMSG && !p.quiet);
    handback(p);
    p=acquired(true);
    ec.rpm[0]=KTC_FAN_MIN_RPM-1;
    assert(ktc_feed(&p,&low)==-ENODATA && ec.writes.empty());
    handback(p);
    p=acquired(true);
    ec.gpu.value=-EIO;
    assert(ktc_feed(&p,&low)==-ENODATA && ec.writes.empty());
    handback(p);
    p=acquired(true);
    ec.cpu.value=ec.gpu.value=50;
    ec.dropModeAfterWrite=KTC_PWM_A;
    assert(ktc_feed(&p,&low)==-EPIPE && !p.claimed && !p.quiet);
    assert(ec.writes.size()==1 && ec.writes.front().field==KTC_PWM_A);
    p=acquired(true);
    ec.mode.fault=Fault::ignored;
    assert(ktc_give_back(&p)==-EIO && p.claimed && !p.quiet);
    ec.mode.fault=Fault::none;
    handback(p);
}
void rejectedSteps() {
    for (const auto &bad:std::array<ktc_step,5>{{
        {KTC_ABI+1,75,75},{KTC_ABI,KTC_PERCENT_MIN-1,75},{KTC_ABI,75,0},
        {KTC_ABI,UINT_MAX,75},{KTC_ABI,75,KTC_PERCENT_MAX+1}}}) {
        auto p=acquired();
        assert(ktc_feed(&p,&bad)==-EINVAL && ec.writes.empty());
        handback(p);
    }
    auto p=acquired();
    assert(ktc_program_pair(&p,0,80)==-ERANGE && ec.writes.empty());
    ec.rpm.back()=0;
    assert(ktc_feed(&p,&normal)==-ENODATA && ec.writes.empty());
    handback(p);
    p=acquired();
    ec.cpu.value=-EIO;
    assert(ktc_feed(&p,&normal)==-ENODATA && ec.writes.empty());
    handback(p);
    p=acquired();
    ec.mode.value=changedFlags; // firmware took control already
    assert(ktc_feed(&p,&normal)==-EPIPE);
    assert(ktc_give_back(&p)==0 && !p.claimed && ec.writes.empty());
    p=acquired();
    ec.dropModeAfterWrite=KTC_PWM_B; // control lost before final acknowledgement
    assert(ktc_feed(&p,&normal)==-EPIPE && !p.claimed && p.pwm1==-1 && p.pwm2==-1);
    // Even if a third party raises the bit immediately, handback must not clear it.
    ec.mode.value=changedFlags|KTC_FULL;
    ec.writes.clear();
    assert(ktc_give_back(&p)==0 && ec.writes.empty() && ec.mode.value==(changedFlags|KTC_FULL));
    p=acquired();
    ec.mode.after(1,-EIO); // ambiguous mode state still requires a verified handback
    assert(ktc_feed(&p,&normal)<0 && p.claimed && ec.writes.empty());
    handback(p);
}
void observedHandoff() {
    // CHECK may be issued by a second descriptor while a lease is active.
    // Reassert the bit before STEP or release, with or without new PWM values.
    constexpr int externalMode=changedFlags|KTC_FULL;
    for (bool quiet:{false,true}) {
        for (bool observerOwnsFile:{false,true}) {
            for (bool changedDuty:{false,true}) {
                auto p=acquired(quiet);
                constexpr ktc_step full{KTC_ABI,KTC_PERCENT_MAX,KTC_PERCENT_MAX};
                assert(ktc_feed(&p,&full)==0 && ec.writes.empty());
                if (quiet) assertTemperatures(p,true,ec.cpu.value,ec.gpu.value);
                ktc_status status{};
                status.owner=observerOwnsFile;
                status.pwm1=p.pwm1;
                status.pwm2=p.pwm2;
                ec.mode.value=changedFlags;
                assert(ktc_inspect(&p,&status)==-EPIPE);
                assert(!status.owner && status.pwm1==-1 && status.pwm2==-1);
                assert(status.cpu_c==-1 && status.gpu_c==-1);
                assert(!p.claimed && !p.quiet && !p.recovery_mode);
                assert(p.pwm1==-1 && p.pwm2==-1);
                assert(p.step_cpu_c==-1 && p.step_gpu_c==-1);
                ec.mode.value=externalMode;
                if (changedDuty) ec.pwmA.value-=KTC_PWM_SCALE;
                // A pending STEP, close and watchdog must all leave the EC alone.
                assert(ktc_feed(&p,&normal)==-EPERM);
                assert(ktc_give_back(&p)==0 && ktc_give_back(&p)==0);
                assert(ktc_inspect(&p,&status)==-EBUSY);
                assert(ktc_take(&p,quiet)==-EBUSY);
                assert(ec.mode.value==externalMode && ec.writes.empty());
                // A new explicit takeover is possible after external release.
                ec.mode.value=changedFlags;
                ec.settled=false;
                assert(ktc_take(&p,!quiet)==0 && p.claimed && p.quiet!=quiet);
                handback(p,changedFlags);
            }
        }
        // A failed or ambiguous read is not evidence of handoff.
        for (int invalid:{-EIO,invalidMode,invalidMode & ~KTC_FULL}) {
            auto p=acquired(quiet);
            ktc_status status{};
            ec.mode.after(1,invalid);
            assert(ktc_inspect(&p,&status)==-EIO && p.claimed && p.quiet==quiet);
            assert(ktc_inspect(&p,&status)==0 && ec.writes.empty());
            handback(p);
        }
        // The first mode acknowledgement on START must obey the same rule.
        auto p=fresh();
        constexpr int firstModeAck=3;
        ec.mode.after(firstModeAck,changedFlags);
        assert(ktc_take(&p,quiet)==-EIO && !p.claimed);
        assert(ec.writes.size()==1 && ec.writes.front().field==KTC_MODE);
        ec.writes.clear();
        ec.mode.value=externalMode;
        assert(ktc_give_back(&p)==0 && ec.writes.empty() && ec.mode.value==externalMode);
    }
}
void ambiguousWrites() {
    for (auto fault:{Fault::ignored,Fault::rejected,Fault::lostAck}) {
        auto p=fresh();
        ec.mode.fault=fault;
        assert(ktc_take(&p,false)<0);
        if (fault==Fault::lostAck) assert(p.claimed);
        assert(ec.writes.size()==1 && ec.writes.front().field==KTC_MODE);
        ec.mode.fault=Fault::none;
        handback(p);
        for (auto field:{KTC_PWM_A,KTC_PWM_B}) {
            p=fresh();
            ec.reg(field).fault=fault;
            assert(ktc_take(&p,false)<0 && p.claimed);
            handback(p);
            p=acquired();
            ec.reg(field).fault=fault;
            const int expected=fault==Fault::ignored ? -EBADMSG : -EREMOTEIO;
            assert(ktc_feed(&p,&normal)==expected && p.claimed);
            assert(ec.errors.size()==1 && ec.errors.front().channel==field &&
                   ec.errors.front().reason==expected);
            assert(p.pwm1==KTC_PERCENT_MAX && p.pwm2==KTC_PERCENT_MAX);
            handback(p);
        }
    }
    auto p=fresh();
    ec.mode.after(3,changedFlags|KTC_FULL); // reply doesn't match the whole requested byte
    assert(ktc_take(&p,false)==-EIO && p.claimed);
    handback(p);
    for (auto field:{KTC_PWM_A,KTC_PWM_B}) {
        p=acquired();
        assert(ktc_feed(&p,&normal)==0);
        ec.reg(field).value+=1; // external duty change including a fractional percentage
        ec.writes.clear();
        assert(ktc_feed(&p,&normal)<0 && ec.writes.empty());
        handback(p);
    }
}
void startupRamp() {
    constexpr int firmwareDuty=60, intermediate=75;
    constexpr int firstAck=2; // after the read-only inspection
    for (auto field:{KTC_PWM_A,KTC_PWM_B}) {
        // The initial raw duty may be a half-percent above its ABI readback.
        // A single controller unit backwards must reject either channel.
        constexpr int baseline=firmwareDuty*KTC_PWM_SCALE; // Raw EC units at 60%.
        for (bool quiet:{false,true}) {
            for (int raw:{baseline,baseline+1,baseline+2,KTC_PWM_MAX-1}) {
                for (int delta:{-1,0,1}) {
                    auto p=fresh();
                    ec.reg(field).value=raw;
                    ec.reg(field).after(firstAck,raw+delta);
                    assert(ktc_take(&p,quiet)==(delta<0?-EBADMSG:0));
                    if (delta<0) {
                        assert(ec.reg(field).reads==firstAck && !p.recovery_mode);
                        assert(p.pwm1==-1 && p.pwm2==-1);
                    } else {
                        assert(p.quiet==quiet && p.pwm1==KTC_PERCENT_MAX && p.pwm2==KTC_PERCENT_MAX);
                    }
                    handback(p);
                }
            }
        }
        for (int delay=0;delay<=KTC_START_READ_ATTEMPTS;++delay) {
            auto p=fresh();
            ec.reg(field).value=firmwareDuty*KTC_PWM_SCALE;
            ec.reg(field).after(firstAck,intermediate*KTC_PWM_SCALE,delay);
            const bool success=delay+KTC_START_FULL_CONFIRMATIONS<=KTC_START_READ_ATTEMPTS;
            assert(ktc_take(&p,false)==(success?0:-EBADMSG));
            assert(ec.settled && ec.writes.size()==3);
            assert(ec.reg(field).reads==1+(success?delay+KTC_START_FULL_CONFIRMATIONS:KTC_START_READ_ATTEMPTS));
            assert(p.pwm1==(success?KTC_PERCENT_MAX:-1) && p.pwm2==p.pwm1);
            handback(p);
        }
        for (int value:{-EIO,0,firmwareDuty*KTC_PWM_SCALE-1,KTC_PWM_MAX+1}) {
            auto p=fresh();
            ec.reg(field).after(firstAck,value);
            assert(ktc_take(&p,false)==(value<0?-EIO:-EBADMSG));
            assert(ec.reg(field).reads==firstAck && p.pwm1==-1 && p.pwm2==-1);
            handback(p);
        }
        auto p=fresh();
        ec.reg(field).after(firstAck+1,intermediate*KTC_PWM_SCALE);
        assert(ktc_take(&p,false)==-EBADMSG && ec.writes.size()==3);
        handback(p);
    }
    auto p=fresh();
    ec.dropModeAfterWrite=KTC_PWM_B;
    assert(ktc_take(&p,false)==-EPIPE && !p.claimed && ec.writes.size()==3);
    assert(ktc_give_back(&p)==0 && ec.writes.size()==3);
}
void delayedConfirmation() {
    constexpr int preflightReads=1;
    constexpr int firstAck=preflightReads+1;
    for (const auto field:{KTC_PWM_A,KTC_PWM_B}) {
        for (int delay=1;delay<=KTC_PWM_READ_ATTEMPTS;++delay) {
            auto p=acquired();
            auto &r=ec.reg(field);
            const int before=r.reads;
            r.after(firstAck,KTC_PWM_MAX,delay);
            const bool late=delay==KTC_PWM_READ_ATTEMPTS;
            assert(ktc_feed(&p,&normal)==(late?-EBADMSG:0));
            assert(r.reads-before==preflightReads+delay+int(!late));
            assert(ec.writes.size()==2); // each of the two writes exactly once
            if (late) {
                assert(p.pwm1==KTC_PERCENT_MAX && p.pwm2==KTC_PERCENT_MAX);
                assert(ec.errors.size()==1 && ec.errors[0].observed==KTC_PWM_MAX);
            } else {
                assert(ec.errors.empty() && p.pwm1==int(normal.fan1) && p.pwm2==int(normal.fan2));
            }
            handback(p);
        }
        for (int invalid:{-EIO,0,KTC_PWM_MAX-1,KTC_PWM_MAX+1}) {
            auto p=acquired();
            auto &r=ec.reg(field);
            const int before=r.reads;
            r.after(firstAck,invalid);
            assert(ktc_feed(&p,&normal)==(invalid<0?-EIO:-EBADMSG));
            assert(ec.errors.size()==1 && ec.errors[0].observed==invalid);
            assert(r.reads==before+firstAck && ec.writes.size()==2);
            handback(p);
        }
        auto p=acquired();
        ec.reg(field).after(1,KTC_PWM_MAX-1);
        assert(ktc_feed(&p,&normal)==-ESTALE && ec.writes.empty());
        assert(ec.errors.size()==1 && ec.errors.front().expected==KTC_PWM_MAX);
        handback(p);
    }
    auto p=acquired();
    ec.pwmB.after(firstAck,KTC_PWM_MAX);
    ec.pwmA.after(firstAck+1,KTC_PWM_MAX); // one channel regresses while the other settles
    assert(ktc_feed(&p,&normal)==-EBADMSG && ec.writes.size()==2);
    handback(p);
    p=acquired();
    ec.pwmA.after(firstAck,KTC_PWM_MAX);
    ec.dropModeAfterWrite=KTC_PWM_B;
    assert(ktc_feed(&p,&normal)==-EPIPE && !p.claimed && ec.writes.size()==2);
    assert(ktc_give_back(&p)==0 && ec.writes.size()==2);
}
void changedByFirmware() {
    for (auto field:{KTC_PWM_A,KTC_PWM_B}) {
        auto p=acquired();
        // External duty change and a new command arrive in the same interval.
        // A caller cannot turn a conflict into success by requesting that value.
        ec.reg(field).value=int(field==KTC_PWM_A ? normal.fan1 : normal.fan2)*KTC_PWM_SCALE;
        assert(ktc_feed(&p,&normal)<0 && ec.writes.empty());
        handback(p);
    }
    auto p=acquired();
    ec.dropModeAfterWrite=KTC_PWM_A;
    assert(ktc_feed(&p,&normal)<0 && !p.claimed);
    assert(ec.writes.size()==1 && ec.writes.front().field==KTC_PWM_A);
    assert(p.pwm1==-1 && p.pwm2==-1);
}
void contention() {
    auto p=fresh();
    ec.mode.fault=Fault::raced;
    assert(ktc_take(&p,false)<0 && !p.claimed && ec.writes.empty());
    assert(ktc_give_back(&p)==0 && ec.writes.empty());
    assert(ec.mode.value==(changedFlags|KTC_FULL));

    p=acquired();
    assert(ktc_feed(&p,&normal)==0);
    ec.writes.clear();
    ec.mode.fault=Fault::raced;
    assert(ktc_give_back(&p)==0 && !p.claimed && ec.writes.empty());
    ec.mode.fault=Fault::none;
    assert(ktc_give_back(&p)==0 && ec.writes.empty());
    assert(ec.mode.value==(changedFlags|KTC_FULL));
    assert(ktc_mode_transition(-EIO,initialFlags)==-EAGAIN);
    assert(ktc_mode_transition(invalidMode,initialFlags)==-EAGAIN);
    assert(ktc_mode_transition(changedFlags|KTC_FULL,initialFlags)==-EAGAIN);
}
void recovery() {
    auto p=acquired();
    ec.mode.after(1,-EIO);
    assert(ktc_give_back(&p)<0 && p.claimed && ec.writes.empty());
    ec.mode.fault=Fault::ignored;
    assert(ktc_give_back(&p)<0 && p.claimed);
    ec.mode.fault=Fault::rejected;
    assert(ktc_give_back(&p)<0 && p.claimed);
    ec.mode.fault=Fault::lostAck; // readback, not return code, confirms handback
    handback(p);
    p=acquired();
    ec.mode.after(2,-ETIMEDOUT);
    assert(ktc_give_back(&p)<0 && p.claimed && ec.mode.value==initialFlags);
    ec.writes.clear();
    assert(ktc_give_back(&p)==0 && !p.claimed && ec.writes.empty());
}

constexpr ktc_step lowest{KTC_ABI,KTC_QUIET_MIN,KTC_QUIET_MIN};
constexpr int coolC=50,hotC=90;
constexpr Write releaseMode{KTC_MODE,initialFlags};
constexpr Write fullA{KTC_PWM_A,KTC_PWM_MAX},fullB{KTC_PWM_B,KTC_PWM_MAX};

ktc_policy lowDuty() {
    auto p=acquired(true);
    ec.cpu.value=ec.gpu.value=coolC;
    assert(ktc_feed(&p,&lowest)==0 && p.pwm1==KTC_QUIET_MIN && p.pwm2==KTC_QUIET_MIN);
    ec.writes.clear();
    return p;
}

// Once fallback completed or became unsafe, retries may only release our bit.
void retryHandoff(ktc_policy &p) {
    assert(p.claimed && !p.quiet && !p.recovery_mode);
    assertTemperatures(p,true);
    assert(ktc_take(&p,true)==-EBUSY);
    ec.writes.clear();
    ec.mode.fault=Fault::ignored;
    assert(ktc_give_back(&p)==-EIO && p.claimed);
    assert(ec.writes==std::vector<Write>{releaseMode});
    ec.mode.fault=Fault::none;
    handback(p);
}

void recoveryCooling() {
    auto p=lowDuty();
    assert(ktc_give_back(&p)==0 && ec.writes==std::vector<Write>{releaseMode});
    for (bool quiet:{true,false}) {
        p=quiet ? lowDuty() : acquired();
        if (!quiet) {
            assert(ktc_feed(&p,&normal)==0);
            ec.writes.clear();
        }
        ec.mode.fault=Fault::ignored;
        ec.cpu.value=hotC;
        assert(ktc_give_back(&p)==-EIO);
        assert((ec.writes==std::vector<Write>{releaseMode,fullA,fullB}));
        assert(ec.pwmA.value==KTC_PWM_MAX && ec.pwmB.value==KTC_PWM_MAX);
        assert(p.pwm1==KTC_PERCENT_MAX && p.pwm2==KTC_PERCENT_MAX);
        retryHandoff(p);
    }
    // No temperature update can be expected after the owner's exit. Raise
    // the low channel once even when both sensors were cool at handoff.
    p=lowDuty();
    const ktc_step mixed{KTC_ABI,KTC_PERCENT_MAX,KTC_QUIET_MIN};
    assert(ktc_feed(&p,&mixed)==0);
    ec.writes.clear();
    ec.mode.fault=Fault::ignored;
    constexpr int afterPreflight=2;
    ec.pwmB.after(afterPreflight,KTC_QUIET_MIN*KTC_PWM_SCALE);
    assert(ktc_give_back(&p)==-EIO && p.pwm2==KTC_PERCENT_MAX);
    assert((ec.writes==std::vector<Write>{releaseMode,fullB}));
    retryHandoff(p);
}


void cachedReadings() {
    ktc_reading readings[KTC_FAN_COUNT]{{100,3000,true},{100,-EIO,true}};
    ktc_invalidate_readings(readings);
    for (auto channel:readings) assert(!channel.initialized);
}

void changeDuringCheck() {
    constexpr int finalModeRead=2;
    auto p=fresh();
    ktc_status state{};
    ec.mode.after(finalModeRead,changedFlags|KTC_FULL);
    assert(ktc_inspect(&p,&state)==-EBUSY && !p.claimed && ec.writes.empty());
    assert(state.cpu_c==-1 && state.gpu_c==-1 && state.pwm1==-1 && state.pwm2==-1);
    ec.mode.after(finalModeRead,changedFlags);
    assert(ktc_inspect(&p,&state)==-EAGAIN && ec.writes.empty());
    p=lowDuty();
    state.owner=1;
    ec.mode.after(finalModeRead,initialFlags);
    assert(ktc_inspect(&p,&state)==-EPIPE && !p.claimed && !state.owner);
    assert(ktc_give_back(&p)==0 && ec.writes.empty());
    p=lowDuty();
    ec.mode.after(finalModeRead,-EIO);
    assert(ktc_inspect(&p,&state)==-EIO && p.claimed && !p.recovery_mode);
    assert(state.cpu_c==-1 && state.gpu_c==-1 && state.pwm1==-1 && state.pwm2==-1);
    ec.mode.fault=Fault::ignored;
    assert(ktc_give_back(&p)==-EIO && ec.writes==std::vector<Write>{releaseMode});
    retryHandoff(p);
}

void inspectedConflicts() {
    // A READ from another descriptor may be the only observer of a
    // transient conflict. A later exact match must not revive PWM writes.
    struct Failure { ktc_field field; int raw; int error; };
    constexpr int low=KTC_QUIET_MIN*KTC_PWM_SCALE;
    constexpr Failure failures[]{
        {KTC_MODE,-EIO,-EIO}, {KTC_MODE,invalidMode,-EIO},
        {KTC_MODE,changedFlags|KTC_FULL,-ESTALE},
        {KTC_PWM_A,low+1,-ESTALE}, {KTC_PWM_B,low-1,-ESTALE},
        {KTC_PWM_A,0,-ESTALE}, {KTC_PWM_B,KTC_PWM_MAX+1,-ESTALE},
        {KTC_PWM_A,-ETIMEDOUT,-EIO}, {KTC_PWM_B,-EIO,-EIO}
    };
    for (auto [field,raw,error]:failures) {
        auto p=lowDuty();
        ec.reg(field).after(1,raw);
        ktc_status state{KTC_ABI,KTC_PROGRAM,0,p.pwm1,p.pwm2,50,42,0};
        assert(ktc_inspect(&p,&state)==error && p.claimed && !p.recovery_mode);
        assert(state.cpu_c==-1 && state.gpu_c==-1 && state.pwm1==-1 && state.pwm2==-1);
        assert(ktc_inspect(&p,&state)==0 && !p.recovery_mode);
        assert(ktc_feed(&p,&normal)==-ESTALE && ec.writes.empty());
        ec.mode.fault=Fault::ignored;
        assert(ktc_give_back(&p)==-EIO && ec.writes==std::vector<Write>{releaseMode});
        retryHandoff(p);
    }
    for (auto field:{KTC_CPU_C,KTC_GPU_C}) {
        auto p=lowDuty();
        ktc_status state{KTC_ABI,KTC_PROGRAM,1,p.pwm1,p.pwm2,50,42,0};
        ec.reg(field).after(1,invalidMode);
        assert(ktc_inspect(&p,&state)==-ENODATA && p.claimed);
        assert(state.cpu_c==-1 && state.gpu_c==-1 && state.pwm1==-1 && state.pwm2==-1);
        // A failed temperature read alone does not imply a different owner.
        assert(ktc_inspect(&p,&state)==0 && p.recovery_mode && ec.writes.empty());
        ec.mode.fault=Fault::ignored;
        assert(ktc_give_back(&p)==-EIO);
        assert((ec.writes==std::vector<Write>{releaseMode,fullA,fullB}));
        retryHandoff(p);
    }
}

void recoveryConflicts() {
    for (auto field:{KTC_PWM_A,KTC_PWM_B}) {
        for (int reply:{-EIO,KTC_QUIET_MIN*KTC_PWM_SCALE+1}) {
            auto p=lowDuty();
            ec.mode.fault=Fault::ignored;
            ec.reg(field).after(1,reply);
            assert(ktc_give_back(&p)==-EIO && ec.writes==std::vector<Write>{releaseMode});
            retryHandoff(p);
        }
        for (auto fault:{Fault::ignored,Fault::lostAck,Fault::rejected}) {
            auto p=lowDuty();
            ec.mode.fault=Fault::ignored;
            ec.reg(field).fault=fault;
            assert(ktc_give_back(&p)==-EIO && ec.errors.size()==1);
            assert(ec.errors.front().channel==field);
            assert(p.pwm1==(field==KTC_PWM_A ? KTC_QUIET_MIN : KTC_PERCENT_MAX));
            assert(p.pwm2==KTC_QUIET_MIN);
            if (field==KTC_PWM_A)
                assert((ec.writes==std::vector<Write>{releaseMode,fullA}));
            else
                assert((ec.writes==std::vector<Write>{releaseMode,fullA,fullB}));
            retryHandoff(p);
        }
    }
    // A conflict from the last regular STEP cannot be erased by a later match.
    auto p=lowDuty();
    ec.pwmA.after(1,KTC_PWM_MAX);
    assert(ktc_feed(&p,&lowest)==-ESTALE && ec.writes.empty());
    ec.mode.fault=Fault::ignored;
    assert(ktc_give_back(&p)==-EIO && ec.writes==std::vector<Write>{releaseMode});
    retryHandoff(p);

    // A conflicting duty after raising A must prevent a write to B.
    p=lowDuty();
    ec.mode.fault=Fault::ignored;
    ec.pwmB.after(2,KTC_PWM_MAX);
    assert(ktc_give_back(&p)==-EIO && ec.errors.size()==1);
    assert((ec.writes==std::vector<Write>{releaseMode,fullA}));
    retryHandoff(p);

    p=lowDuty();
    ec.mode.fault=Fault::rejected;
    assert(ktc_give_back(&p)==-EIO && ec.writes==std::vector<Write>{releaseMode});
    retryHandoff(p);

    // The mode must match takeover, release readback and each guarded write.
    constexpr int beforeRelease=1,afterRelease=2,beforeFirstDuty=3;
    for (int at:{beforeRelease,afterRelease,beforeFirstDuty}) {
        for (int reply:{-EIO,changedFlags|KTC_FULL}) {
            p=lowDuty();
            ec.mode.fault=Fault::ignored;
            ec.mode.after(at,reply);
            assert(ktc_give_back(&p)==-EIO);
            for (auto write:ec.writes) assert(write.field==KTC_MODE);
            retryHandoff(p);
        }
    }
    // Firmware takes ownership between the two duty writes. Never touch
    // the second fan, nor a new controller's subsequently asserted bit.
    p=lowDuty();
    ec.mode.fault=Fault::ignored;
    ec.dropModeAfterWrite=KTC_PWM_A;
    assert(ktc_give_back(&p)==0 && !p.claimed);
    assert((ec.writes==std::vector<Write>{releaseMode,fullA}));
    ec.mode.value=changedFlags|KTC_FULL;
    ec.writes.clear();
    assert(ktc_give_back(&p)==0 && ec.writes.empty());
}
}
int main() {
    accessModes();
    preflight();
    setpoints();
    rejectedSteps();
    observedHandoff();
    quietTemperatures();
    quietReply();
    quietLease();
    ambiguousWrites();
    delayedConfirmation();
    startupRamp();
    recovery();
    recoveryCooling();
    recoveryConflicts();
    changeDuringCheck();
    inspectedConflicts();
    cachedReadings();
    contention();
    modeBytes();
    changedByFirmware();
}
