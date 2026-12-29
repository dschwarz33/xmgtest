#include "gpuwork.hpp"
#include "steps.hpp"

#include <QLibrary>
#include <QUuid>
#include <algorithm>
#include <array>
#include <chrono>
#include <future>
#include <mutex>
#include <semaphore>
#include <thread>
#include <time.h>

#if __has_include(<cuda.h>) && __has_include(<nvml.h>)
#include <cuda.h>
#if CUDA_VERSION >= 13000
#include <nvml.h>
#define KTC_CUDA_BACKEND
#endif
#endif

namespace ktc {
namespace gpu_detail {
Decision check(qint64 now,qint64 heartbeat,qint64 cutoff,GpuWork::Mode mode) {
    if (now<0 || heartbeat<0 || heartbeat>now || cutoff<=0) return Decision::Fault;
    if (now>=cutoff) return Decision::Stop;
    if (now-heartbeat>=maxHeartbeatUs) return Decision::Fault;
    if (mode==GpuWork::Mode::Steps) {
        if (!steps::number(heartbeat,cutoff)) return Decision::Fault;
    } else if (cutoff-now>maxDurationUs) return Decision::Fault;
    return Decision::Run;
}
bool verified(std::span<const quint32> reports,quint32 tag) {
    if (reports.size()!=blocks || tag==0) return false;
    for (unsigned i=0;i<blocks;++i)
        if (reports[i]!=(tag+i)) return false;
    return true;
}
} // namespace gpu_detail

#ifdef KTC_CUDA_BACKEND
namespace {
using namespace gpu_detail;
constexpr int deviceOrdinal=0;
constexpr int majorVersion=12, minorVersion=0;
constexpr auto deviceName="NVIDIA GeForce RTX 5090 Laptop GPU";
constexpr unsigned nameCapacity=256;
constexpr int restMultiplier=2;
constexpr qint64 maxBatchUs=50'000;
constexpr qint64 stopPollUs=2'000;
constexpr unsigned seedMask=255;
constexpr unsigned fmasPerThread=iterations*fmasPerLoop;
constexpr unsigned exactIntegerLimit=1U<<24;
static_assert(blocks*threads+seedMask+fmasPerThread<exactIntegerLimit);
static_assert(fmasPerLoop==8); // Straight-line group in the fixed PTX below.

qint64 bootUs() {
    timespec ts{};
    if (::clock_gettime(CLOCK_BOOTTIME,&ts)) return -1;
    using namespace std::chrono;
    return duration_cast<microseconds>(seconds(ts.tv_sec)+nanoseconds(ts.tv_nsec)).count();
}

// a and b are runtime arguments, both exactly 1. Every lane starts from an
// integer and stays exactly representable in binary32. Check the final value
// using independent integer arithmetic. One tagged report per thread block.
constexpr char kernel[]=R"ptx(
.version 9.0
.target sm_120
.address_size 64
.visible .entry ktc_fma(
    .param .u64 reports, .param .u32 tag, .param .u32 seed,
    .param .u32 loops, .param .u32 increments, .param .f32 a, .param .f32 b)
{
    .reg .u32 tid, cta, width, lane, initial, expected, n, passed, stamp, value;
    .reg .u64 dest, offset;
    .reg .f32 x, multiplier, addend, target;
    .reg .pred repeatLoop, valid, skip;
    mov.u32 tid, %tid.x;
    mov.u32 cta, %ctaid.x;
    mov.u32 width, %ntid.x;
    mad.lo.u32 lane, cta, width, tid;
    ld.param.u32 initial, [seed];
    add.u32 initial, initial, lane;
    cvt.rn.f32.u32 x, initial;
    ld.param.f32 multiplier, [a];
    ld.param.f32 addend, [b];
    ld.param.u32 n, [loops];
again:
    fma.rn.f32 x, x, multiplier, addend;
    fma.rn.f32 x, x, multiplier, addend;
    fma.rn.f32 x, x, multiplier, addend;
    fma.rn.f32 x, x, multiplier, addend;
    fma.rn.f32 x, x, multiplier, addend;
    fma.rn.f32 x, x, multiplier, addend;
    fma.rn.f32 x, x, multiplier, addend;
    fma.rn.f32 x, x, multiplier, addend;
    sub.u32 n, n, 1;
    setp.ne.u32 repeatLoop, n, 0;
    @repeatLoop bra again;
    ld.param.u32 expected, [increments];
    add.u32 expected, expected, initial;
    cvt.rn.f32.u32 target, expected;
    setp.eq.f32 valid, target, x;
    bar.red.popc.u32 passed, 0, valid;
    setp.ne.u32 skip, tid, 0;
    @skip bra finish;
    ld.param.u32 stamp, [tag];
    add.u32 stamp, stamp, cta;
    setp.eq.u32 valid, passed, width;
    selp.u32 value, stamp, 0, valid;
    ld.param.u64 dest, [reports];
    mul.wide.u32 offset, cta, 4;
    add.u64 dest, dest, offset;
    st.global.u32 [dest], value;
finish:
    ret;
}
)ptx";

template<typename Fn>
bool resolve(QLibrary &lib,const char *name,Fn &target) {
    target=reinterpret_cast<Fn>(lib.resolve(name));
    return target!=nullptr;
}

// Check the exact NVML device the sampler reads. CUDA_VISIBLE_DEVICES can
// reorder ordinals. Refuse ambiguous systems instead of probing alternatives.
bool sameDevice(const CUuuid &cudaId) {
    QLibrary lib(QStringLiteral("libnvidia-ml.so.1"));
    decltype(&nvmlInit_v2) init{};
    decltype(&nvmlShutdown) close{};
    decltype(&nvmlDeviceGetCount_v2) count{};
    decltype(&nvmlDeviceGetHandleByIndex_v2) device{};
    decltype(&nvmlDeviceGetUUID) uuid{};
    if (!lib.load() || !resolve(lib,"nvmlInit_v2",init) || !resolve(lib,"nvmlShutdown",close) ||
        !resolve(lib,"nvmlDeviceGetCount_v2",count) ||
        !resolve(lib,"nvmlDeviceGetHandleByIndex_v2",device) ||
        !resolve(lib,"nvmlDeviceGetUUID",uuid) || init()!=NVML_SUCCESS) return false;
    nvmlDevice_t handle{};
    unsigned number{};
    std::array<char,NVML_DEVICE_UUID_BUFFER_SIZE> bytes{};
    const bool ok=count(&number)==NVML_SUCCESS && number==1 &&
        device(deviceOrdinal,&handle)==NVML_SUCCESS && handle &&
        uuid(handle,bytes.data(),bytes.size())==NVML_SUCCESS;
    if (close()!=NVML_SUCCESS || !ok) return false;
    const auto id=QUuid::fromRfc4122(QByteArray(cudaId.bytes,sizeof(cudaId.bytes)));
    bytes.back()='\0';
    return !id.isNull() && QByteArray(bytes.data()).toLower()=="gpu-"+id.toByteArray(QUuid::WithoutBraces);
}

// Only the parked worker owns this private context. No current or primary
// context in the UI, runner or another CUDA client is reset or modified.
class Driver final {
    QLibrary lib{QStringLiteral("libcuda.so.1")};
    decltype(&cuCtxDestroy) destroy{};
    decltype(&cuLaunchKernel) launch{};
    decltype(&cuCtxSynchronize) sync{};
    decltype(&cuMemcpyDtoH) read{};
    CUcontext context{};
    CUfunction fma{};
    CUdeviceptr deviceReports{};
    std::array<quint32,blocks> reports{};

    static QString failure(const QString &stage,CUresult code) {
        return QString("CUDA-Fehler %1 bei %2.").arg(int(code)).arg(stage);
    }
public:
    Driver()=default;
    Driver(const Driver &)=delete;
    Driver &operator=(const Driver &)=delete;
    ~Driver() {
        // Context destruction also frees this context's module and allocation.
        if (context && destroy) destroy(context);
    }
    QString init() {
        decltype(&cuInit) initialize{};
        decltype(&cuDeviceGetCount) count{};
        decltype(&cuDeviceGet) get{};
        decltype(&cuDeviceGetName) name{};
        decltype(&cuDeviceGetUuid) uuid{};
        decltype(&cuDeviceGetAttribute) attr{};
        decltype(&cuCtxCreate) create{};
        decltype(&cuModuleLoadData) load{};
        decltype(&cuModuleGetFunction) function{};
        decltype(&cuFuncLoad) prepare{};
        decltype(&cuMemAlloc) allocate{};
        if (!lib.load() || !resolve(lib,"cuInit",initialize) ||
            !resolve(lib,"cuDeviceGetCount",count) || !resolve(lib,"cuDeviceGet",get) ||
            !resolve(lib,"cuDeviceGetName",name) || !resolve(lib,"cuDeviceGetUuid_v2",uuid) ||
            !resolve(lib,"cuDeviceGetAttribute",attr) || !resolve(lib,"cuCtxCreate_v4",create) ||
            !resolve(lib,"cuCtxDestroy_v2",destroy) || !resolve(lib,"cuModuleLoadData",load) ||
            !resolve(lib,"cuModuleGetFunction",function) || !resolve(lib,"cuFuncLoad",prepare) ||
            !resolve(lib,"cuMemAlloc_v2",allocate) || !resolve(lib,"cuLaunchKernel",launch) ||
            !resolve(lib,"cuCtxSynchronize",sync) || !resolve(lib,"cuMemcpyDtoH_v2",read))
            return "CUDA-Treiber oder erforderliche Schnittstelle fehlt.";
        auto rc=initialize(0);
        if (rc!=CUDA_SUCCESS) return failure("Initialisierung",rc);
        CUdevice gpu{};
        CUuuid identity{};
        int number{},major{},minor{};
        std::array<char,nameCapacity> model{};
        if (count(&number)!=CUDA_SUCCESS || number!=1 || get(&gpu,deviceOrdinal)!=CUDA_SUCCESS ||
            name(model.data(),model.size(),gpu)!=CUDA_SUCCESS || model.back()!='\0' ||
            QByteArray(model.data())!=deviceName ||
            attr(&major,CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MAJOR,gpu)!=CUDA_SUCCESS ||
            attr(&minor,CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MINOR,gpu)!=CUDA_SUCCESS ||
            major!=majorVersion || minor!=minorVersion ||
            uuid(&identity,gpu)!=CUDA_SUCCESS || !sameDevice(identity))
            return "CUDA und NVML müssen dieselbe einzelne RTX 5090 Laptop GPU mit CC 12.0 erkennen.";
        if ((rc=create(&context,nullptr,CU_CTX_SCHED_BLOCKING_SYNC,gpu))!=CUDA_SUCCESS)
            return failure("Kontextaufbau",rc);
        CUmodule module{};
        if ((rc=load(&module,kernel))!=CUDA_SUCCESS) return failure("PTX-Übersetzung",rc);
        if ((rc=function(&fma,module,"ktc_fma"))!=CUDA_SUCCESS ||
            (rc=prepare(fma))!=CUDA_SUCCESS) return failure("Kernelvorbereitung",rc);
        if ((rc=allocate(&deviceReports,sizeof(reports)))!=CUDA_SUCCESS)
            return failure("Speicherreservierung",rc);
        return {};
    }
    QString batch(quint32 tag) {
        unsigned seed=tag & seedMask, loops=iterations, increments=fmasPerThread;
        float factor=1.0F, addend=1.0F;
        void *args[]{&deviceReports,&tag,&seed,&loops,&increments,&factor,&addend};
        auto rc=launch(fma,blocks,1,1,threads,1,1,0,nullptr,args,nullptr);
        if (rc!=CUDA_SUCCESS) return failure("Kernelstart",rc);
        if ((rc=sync())!=CUDA_SUCCESS) return failure("Synchronisierung",rc);
        if ((rc=read(reports.data(),deviceReports,sizeof(reports)))!=CUDA_SUCCESS)
            return failure("Ergebnisübertragung",rc);
        if (!verified(reports,tag)) return "CUDA-Ergebnisprüfung fehlgeschlagen.";
        return {};
    }
};
} // namespace
#endif

struct GpuWork::Impl {
    explicit Impl(Mode selected):mode(selected) {}
    const Mode mode;
    std::mutex control, errorLock;
    std::atomic<quint64> operations{0};
    std::atomic<qint64> heartbeat{0};
    std::atomic_bool fault{false},running{false};
    QString message;
    bool attempted=false,prepared=false;
    std::jthread worker;
    bool fail(const QString &text) {
        const std::lock_guard lock(errorLock);
        if (!fault) message=text;
        fault=true;
        return false;
    }
#ifdef KTC_CUDA_BACKEND
    std::binary_semaphore gate{0};
    const std::atomic_bool *stop=nullptr;
    qint64 cutoff=0;

    void run(Driver &driver,std::stop_token token) {
        using namespace gpu_detail;
        quint32 tag=0;
        qint64 next=0;
        const auto cancelled=[&]{return token.stop_requested() || stop->load() || fault.load();};
        while (!cancelled()) {
            // Read heartbeat before time. A concurrent fresh beat cannot then
            // incorrectly appear to come from the future.
            const auto beat=heartbeat.load();
            const auto now=bootUs();
            switch (check(now,beat,cutoff,mode)) {
            case Decision::Fault: fail("CUDA-Zeitgrenze oder Sensorrückmeldung ungültig."); return;
            case Decision::Stop: return;
            case Decision::Run: break;
            }
            if (now<next) {
                const auto delay=std::min({next-now,cutoff-now,stopPollUs});
                std::this_thread::sleep_for(std::chrono::microseconds(delay));
                continue;
            }
            // The time and heartbeat checks may have been preempted.
            if (cancelled()) return;
            const auto issue=driver.batch(++tag);
            if (!issue.isEmpty()) { fail(issue); return; }
            const auto finished=bootUs();
            if (finished<=now || finished-now>maxBatchUs) {
                fail("CUDA-Block dauerte zu lange oder die Systemzeit sprang.");
                return;
            }
            operations.fetch_add(operationsPerBatch);
            // Never catch up missed launches. The old GPU and paired tests
            // keep their fixed pauses and original short deadlines.
            const auto pause=mode==Mode::Steps
                ? steps::restUs(finished-now,steps::number(beat,cutoff))
                : restMultiplier*(finished-now);
            if (pause<=0) { fail("Ungültige GPU-Laststufe."); return; }
            next=finished+pause;
        }
    }
#endif
    // Called under control. Only the first stop may wake the launch gate,
    // and only if start() has not already released it.
    void stopLocked() {
        if (!worker.joinable() || !worker.request_stop()) return;
        prepared=false;
#ifdef KTC_CUDA_BACKEND
        if (!running) gate.release();
#endif
    }
};

GpuWork::GpuWork(Mode mode):impl_(std::make_unique<Impl>(mode)) {}
GpuWork::~GpuWork() { end(); }
bool GpuWork::built() {
#ifdef KTC_CUDA_BACKEND
    return true;
#else
    return false;
#endif
}
bool GpuWork::prepare() {
    auto &s=*impl_;
    const std::lock_guard lock(s.control);
    if (s.attempted || s.fault) return false;
    s.attempted=true;
#ifdef KTC_CUDA_BACKEND
    try {
        std::promise<bool> ready;
        auto result=ready.get_future();
        s.worker=std::jthread([&s,signal=std::move(ready)](std::stop_token token) mutable {
            bool announced=false;
            try {
                Driver driver;
                const auto issue=driver.init();
                if (!issue.isEmpty()) { signal.set_value(s.fail(issue)); return; }
                signal.set_value(true);
                announced=true;
                s.gate.acquire();
                if (!token.stop_requested()) s.run(driver,token);
            } catch (...) {
                s.fail("CUDA-Arbeitsthread fehlgeschlagen.");
                if (!announced) signal.set_value(false);
            }
        });
        s.prepared=result.get();
        if (!s.prepared) s.worker.join();
        return s.prepared;
    } catch (...) { return s.fail("CUDA-Arbeitsthread konnte nicht vorbereitet werden."); }
#else
    return s.fail("CUDA-Unterstützung wurde nicht mitgebaut.");
#endif
}
bool GpuWork::start(const std::atomic_bool &stop,qint64 cutoffBootUs) {
    auto &s=*impl_;
    const std::lock_guard lock(s.control);
    if (!s.prepared || s.running || s.fault || stop || cutoffBootUs<=0) return false;
#ifdef KTC_CUDA_BACKEND
    const auto now=bootUs();
    if (gpu_detail::check(now,now,cutoffBootUs,s.mode)!=gpu_detail::Decision::Run)
        return s.fail("Startzeit oder Laufzeit für CUDA ungültig.");
    s.stop=&stop;
    s.cutoff=cutoffBootUs;
    s.heartbeat=now;
    s.running=true;
    s.gate.release();
    return true;
#else
    return false;
#endif
}
void GpuWork::beat(qint64 stamp) {
#ifdef KTC_CUDA_BACKEND
    auto &s=*impl_;
    if (!s.running) return;
    const auto previous=s.heartbeat.load();
    if (stamp<previous || stamp>bootUs() || stamp-previous>=gpu_detail::maxHeartbeatUs) {
        s.fail("CUDA-Rückmeldung fehlt oder ist verspätet.");
        return;
    }
    s.heartbeat=stamp;
#else
    (void)stamp;
#endif
}
bool GpuWork::active() const { return impl_->running.load(); }
void GpuWork::requestStop() {
    const std::lock_guard lock(impl_->control);
    impl_->stopLocked();
}
void GpuWork::end() {
    auto &s=*impl_;
    const std::lock_guard lock(s.control);
    if (!s.worker.joinable()) return;
    s.stopLocked();
    s.worker.join();
    s.running=false;
    s.prepared=false;
}
bool GpuWork::failed() const { return impl_->fault.load(); }
QString GpuWork::error() const {
    const std::lock_guard lock(impl_->errorLock);
    return impl_->message;
}
quint64 GpuWork::count() const { return impl_->operations.load(); }
} // namespace ktc
