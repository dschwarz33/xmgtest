#include "fanclient.hpp"
#include "fanlimits.h"
#include "fanread.h"
#include "../driver/ktc_uapi.h"
#include "sampleclock.hpp"
#include <QScopeGuard>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace ktc {
namespace fan_io {
constexpr int commonFlags=O_CLOEXEC|O_NOFOLLOW;
// No runtime switch or alternate device path in the installed application.
#ifdef KTC_FANCLIENT_SIMULATOR
int openDevice(int flags);
int call(int fd,unsigned long request,void *data);
void closeDevice(int fd);
#else
int openDevice(int flags) {
    const int fd=::open(KTC_DEVICE_PATH,flags);
    if (fd<0) return -errno;
    struct stat st {};
    const int error=::fstat(fd,&st)!=0 ? errno : (!S_ISCHR(st.st_mode) ? ENODEV : 0);
    if (error) {
        ::close(fd);
        return -error;
    }
    return fd;
}
int call(int fd,unsigned long request,void *data) {
    // Never replay a state transition, including after an interrupted ioctl.
    const int result=::ioctl(fd,request,data);
    if (result<0) return -errno;
    return result==0 ? 0 : -EPROTO;
}
void closeDevice(int fd) { ::close(fd); }
#endif
}

namespace {
static_assert(curve::maxAgeMs<KTC_WATCHDOG_MS);
static_assert(curve::minDuty==KTC_PERCENT_MIN && curve::maxDuty==KTC_PERCENT_MAX);

static_assert(curve::quietMinDuty==KTC_QUIET_MIN);
constexpr int closed=-1;
bool allowed(int duty,curve::Layout layout) {
    const int floor=layout==curve::Layout::Quiet ? KTC_QUIET_MIN : KTC_PERCENT_MIN;
    return duty>=floor && duty<=KTC_PERCENT_MAX;
}

bool supportsQuiet(int fd) {
    constexpr auto required=KTC_QUIET_V1|KTC_QUIET_RECOVERY;
    __u32 caps=0;
    return fan_io::call(fd,KTC_QUIET_CAPS,&caps)==0 && (caps&required)==required;
}

QString problem(int error) {
    switch (error) {
    case -ENOENT:
    case -ENODEV: return "Der Treiber für die Programmsteuerung ist nicht verfügbar.";
    case -EPERM:
    case -EACCES: return "Kein Zugriff auf die Lüftersteuerung.";
    case -ENODATA: return "Eine Temperatur oder Lüfterdrehzahl ist ungültig.";
    case -EPIPE: return "Die Lüftersteuerung wurde unterbrochen.";
    case -ESTALE: return "Die bestätigte Lüftervorgabe wurde außerhalb der Sitzung geändert.";
    case -EREMOTEIO: return "Der Treiber konnte die Lüftervorgabe nicht schreiben.";
    case -EBADMSG: return "Beim Rücklesen wurde die neue Lüftervorgabe nicht bestätigt.";
    case -EIO: return "Der Treiber konnte den Lüftermodus oder die Rückmeldung nicht prüfen.";
    case -EAGAIN: return "Der Lüftermodus hat sich vor der Übernahme geändert.";
    case -EBUSY: return "Die Lüftersteuerung ist bereits belegt.";
    case -EPROTO:
    case -ENOTTY: return "Die Antwort des Lüftertreibers ist nicht kompatibel.";
    case -ETIMEDOUT: return "Die Zeit für die nächste Lüftervorgabe ist abgelaufen.";
    case -ETIME: return "Die Rückmeldung der Lüftersteuerung ist zu alt.";
    default: return QString("Der Lüftertreiber meldet Fehler %1.").arg(error);
    }
}

QString modeName(unsigned mode) {
    switch (mode) {
    case KTC_MAINBOARD: return "mainboard";
    case KTC_PROGRAM: return "program";
    case KTC_RECOVERY: return "recovery";
    case KTC_EXTERNAL: return "external";
    default: return "unavailable";
    }
}

QString description(const ktc_status &status,bool checked=false) {
    switch (status.mode) {
    case KTC_MAINBOARD:
        return checked ? "Das Mainboard regelt die Lüfter." :
                         "Keine aktive Treibersitzung. Mainboardbetrieb ungeprüft.";
    case KTC_PROGRAM:
        if (status.error) return problem(status.error);
        return status.owner ? "Programmsteuerung aktiv." : "Eine andere Sitzung regelt die Lüfter.";
    case KTC_RECOVERY: return "Die Rückgabe an das Mainboard ist noch nicht bestätigt.";
    case KTC_EXTERNAL: return "Eine externe Steuerung ist aktiv. Kein Zugriff auf die Lüfter.";
    default: return status.error ? problem(status.error) : "Der Treiber gibt die Lüftersteuerung nicht frei.";
    }
}

int readState(int fd,bool probe,ktc_status &status) {
    const int error=fan_io::call(fd,probe ? KTC_CHECK : KTC_GET,&status);
    if (error) return error;
    if (status.abi!=KTC_ABI || status.mode>KTC_EXTERNAL || status.owner>1 || status.error>0 ||
        (status.owner && status.mode!=KTC_PROGRAM &&
         !(probe && status.mode==KTC_UNAVAILABLE && status.error<0))) return -EPROTO;
    return 0;
}

enum class Phase { Start, Step };
QString confirm(int fd,curve::Layout layout,Phase phase,curve::Duty expected,
                std::optional<curve::Duty> &confirmed,std::optional<int> &quietEcC) {
    ktc_status ack {};
    if (const int error=readState(fd,false,ack)) return problem(error);
    if (ack.error) return problem(ack.error);
    if (ack.mode!=KTC_PROGRAM || !ack.owner) return "Die Programmsitzung wurde nicht bestätigt.";
    if (!allowed(ack.pwm1,layout) || !allowed(ack.pwm2,layout)) return "Die Rückmeldung für die Lüfter fehlt oder ist ungültig.";
    quietEcC.reset();
    if (layout==curve::Layout::Quiet && phase==Phase::Step) {
        // The owner receives the same two EC readings that governed this step.
        // A later CHECK could see different temperatures and mask a mismatch.
        if (ack.cpu_c<KTC_EC_MIN_C || ack.cpu_c>KTC_EC_MAX_C ||
            ack.gpu_c<KTC_EC_MIN_C || ack.gpu_c>KTC_EC_MAX_C)
            return "Die Temperaturbestätigung des Lüftertreibers fehlt.";
        quietEcC=std::max(ack.cpu_c,ack.gpu_c);
        const int floor=static_cast<int>(ktc_quiet_floor(*quietEcC));
        expected={std::max(expected.fan1,floor),std::max(expected.fan2,floor)};
    }
    // The driver may independently request maximum cooling.
    if ((ack.pwm1!=expected.fan1 || ack.pwm2!=expected.fan2) &&
        (ack.pwm1!=KTC_PERCENT_MAX || ack.pwm2!=KTC_PERCENT_MAX))
        return QString("Rückmeldung von %1 % und %2 % weicht von der Vorgabe ab.").arg(ack.pwm1).arg(ack.pwm2);
    confirmed=curve::Duty{ack.pwm1,ack.pwm2};
    return {};
}

bool freshProbe(qint64 monoUs,qint64 bootUs) {
    using namespace std::chrono;
    constexpr auto maxAgeUs=duration_cast<microseconds>(milliseconds(curve::maxAgeMs)).count();
    const auto nowMono=sample_clock::readUs(CLOCK_MONOTONIC),nowBoot=sample_clock::readUs(CLOCK_BOOTTIME);
    return monoUs>0 && monoUs<=nowMono && nowMono-monoUs<maxAgeUs &&
           bootUs>0 && bootUs<=nowBoot && nowBoot-bootUs<maxAgeUs;
}

bool validEcReadings(const ktc_status &s) {
    return s.cpu_c>=KTC_EC_MIN_C && s.cpu_c<=KTC_EC_MAX_C &&
           s.gpu_c>=KTC_EC_MIN_C && s.gpu_c<=KTC_EC_MAX_C &&
           s.pwm1>=0 && s.pwm1<=KTC_PERCENT_MAX &&
           s.pwm2>=0 && s.pwm2<=KTC_PERCENT_MAX;
}

QJsonObject queryStatus(int fd,bool probe,Capabilities capabilities,StatusAccess access=StatusAccess::Direct) {
    ktc_status status {};
    const auto boot=probe ? sample_clock::readUs(CLOCK_BOOTTIME) : 0;
    const auto mono=probe ? sample_clock::readUs(CLOCK_MONOTONIC) : 0;
    const auto read=[&] {
        status={};
        return readState(fd,probe,status);
    };
    using namespace detail::fan_read;
    int error=fd;
    if (fd>=0) {
        error=probe && access==StatusAccess::SensorWorker
            ? ReadWindow(Source::Check,boot).run(read) : read();
    }
    // An errno from the nonblocking read is distinct from a mode-change
    // conflict reported by the controller inside a successful ioctl.
    const bool busy=error==-EAGAIN;
    const bool quiet=capabilities==Capabilities::Read && !error && supportsQuiet(fd);
    if (!error && probe) {
        if (!freshProbe(mono,boot)) error=-ETIME;
        else if ((status.mode==KTC_MAINBOARD || status.mode==KTC_PROGRAM) &&
                 (status.error || !validEcReadings(status))) error=status.error ? status.error : -EPROTO;
    }
    if (error) {
        status={};
        status.mode=KTC_UNAVAILABLE;
        status.error=error;
    }
    const bool checked=probe && !error;
    const bool live=checked && !status.error &&
                    (status.mode==KTC_MAINBOARD || status.mode==KTC_PROGRAM);
    // Older drivers can return a sentinel or previous PWM together with
    // failed CHECK. GET can only report a previously acknowledged duty.
    const bool duty=live || (!probe && status.mode==KTC_PROGRAM && !status.error &&
                             status.pwm1>=KTC_QUIET_MIN && status.pwm1<=KTC_PERCENT_MAX &&
                             status.pwm2>=KTC_QUIET_MIN && status.pwm2<=KTC_PERCENT_MAX);
    const auto message=busy ? QStringLiteral("Der Lüftercontroller ist momentan belegt. Die Statusabfrage ist unbestätigt.")
                            : description(status,checked);
    QJsonObject result{{"available",status.mode==KTC_MAINBOARD},{"mode",modeName(status.mode)},
            {"message",message},{"abi",qint64(status.abi)},{"owner",bool(status.owner)},
            {"error",status.error},{"probed",checked},
            {"pwm1",duty ? QJsonValue(status.pwm1) : QJsonValue()},
            {"pwm2",duty ? QJsonValue(status.pwm2) : QJsonValue()},
            {"cpu_c",live ? QJsonValue(status.cpu_c) : QJsonValue()},
            {"gpu_c",live ? QJsonValue(status.gpu_c) : QJsonValue()}};
    if (probe) {
        result["mono_us"]=mono;
        result["boot_us"]=boot;
    }
    if (capabilities==Capabilities::Read) result["quiet_supported"]=quiet;
    return result;
}
}

bool confirmedMainboard(const QJsonObject &status) {
    return status["abi"]==KTC_ABI && status["probed"]==true &&
           status["available"]==true && status["mode"]=="mainboard" &&
           status["owner"]==false && status["error"]==0 &&
           freshProbe(status["mono_us"].toInteger(),status["boot_us"].toInteger());
}

QJsonObject fanControlStatus(bool probe,Capabilities capabilities,StatusAccess access) {
    const int mode=access==StatusAccess::Direct ? 0 : O_NONBLOCK;
    const int fd=fan_io::openDevice(O_RDONLY|fan_io::commonFlags|mode);
    const auto cleanup=qScopeGuard([fd]{if (fd>=0) fan_io::closeDevice(fd);});
    return queryStatus(fd,probe,capabilities,access);
}

FanSession::~FanSession() {
    // close triggers the driver's release handler even when the GUI exits
    // without a final poll. The kernel watchdog is independent of this path.
    if (active()) fan_io::closeDevice(fd_);
}

bool FanSession::start(curve::Layout layout) {
    return start(layout,sample_clock::bootMs(),{});
}

bool FanSession::start(curve::Layout layout,qint64 requestedAtBootMs,
                       const std::function<bool()> &cancelled,const std::function<bool()> &commit) {
    if (active()) {
        message_="Die Programmsteuerung läuft bereits.";
        return false;
    }
    lastProbe_={};
    hadControl_=false;
    stoppedByOwner_=false;
    const auto rejection=[&]() -> QString {
        // Include the cancellation check in the deadline. If both fail,
        // report the timeout instead of suggesting user cancellation.
        const bool revoked=cancelled && cancelled();
        if (!fan_limits::timely(requestedAtBootMs,sample_clock::bootMs()))
            return QStringLiteral("Die Frist für die Übernahme ist abgelaufen.");
        if (revoked) return QStringLiteral("Übernahme abgebrochen.");
        return {};
    };
    message_=rejection();
    if (!message_.isEmpty()) return false;
    const int fd=fan_io::openDevice(O_RDWR|fan_io::commonFlags|O_NONBLOCK);
    if (fd<0) {
        message_=problem(fd);
        return false;
    }
    auto cleanup=qScopeGuard([fd]{fan_io::closeDevice(fd);});
    ktc_status before {};
    const int queryError=readState(fd,false,before);
    if (queryError || before.mode!=KTC_MAINBOARD) {
        message_=queryError ? problem(queryError) : description(before);
        return false;
    }
    // Bind the feature check to the same descriptor that will own the
    // session. A legacy driver must never receive a start for a quiet curve.
    const bool quiet=layout==curve::Layout::Quiet;
    if (quiet) {
        message_=rejection();
        if (!message_.isEmpty()) return false;
    }
    if ((quiet && !supportsQuiet(fd)) || (!quiet && layout!=curve::Layout::Standard)) {
        message_="Die Vorlage Leise erfordert einen kompatiblen Lüftertreiber ab 0.3.5 mit Rückgabesicherung.";
        return false;
    }
    // GET and CAPS can stall. A request may have expired or been revoked
    // while we were waiting. Never replay START, even on an interrupted call.
    message_=rejection();
    if (!message_.isEmpty()) return false;
    if (commit && !commit()) {
        message_="Die Freigabe der Lüfterübernahme wurde zurückgezogen oder ist abgelaufen.";
        return false;
    }
    if (const int error=fan_io::call(fd,quiet?KTC_START_QUIET:KTC_START,nullptr)) {
        // A failed handoff may already be in recovery. Do not claim that the
        // firmware has resumed control while the driver is still retrying.
        lastProbe_=queryStatus(fd,true,Capabilities::Read);
        message_="Übernahme fehlgeschlagen. "+problem(error);
        if (!confirmedMainboard(lastProbe_)) message_+=' '+lastProbe_["message"].toString();
        return false;
    }

    fd_=fd;
    cleanup.dismiss();
    hadControl_=true;
    layout_=layout;
    if (const auto reason=rejection(); !reason.isEmpty()) return abortSession(reason);
    const auto failure=confirm(fd_,layout_,Phase::Start,{KTC_PERCENT_MAX,KTC_PERCENT_MAX},confirmed_,quietEcC_);
    if (!failure.isEmpty()) return abortSession(failure);
    if (const auto reason=rejection(); !reason.isEmpty()) return abortSession(reason);
    message_="Programmsteuerung aktiv.";
    return true;
}

bool FanSession::update(curve::Duty duty) {
    if (!active()) {
        message_="Keine aktive Programmsitzung.";
        return false;
    }
    if (!allowed(duty.fan1,layout_) || !allowed(duty.fan2,layout_)) return abortSession("Ungültige Lüftervorgaben.");
    ktc_step step{KTC_ABI,static_cast<__u32>(duty.fan1),static_cast<__u32>(duty.fan2)};
    const int error=fan_io::call(fd_,KTC_STEP,&step);
    const auto failure=error ? problem(error) : confirm(fd_,layout_,Phase::Step,duty,confirmed_,quietEcC_);
    if (!failure.isEmpty()) {
        const auto command=QString("Angefordert waren %1 % und %2 %.").arg(duty.fan1).arg(duty.fan2);
        return abortSession(failure+' '+command);
    }
    message_="Programmsteuerung aktiv.";
    return true;
}

bool FanSession::abortSession(const QString &reason) {
    const bool released=stop();
    if (released) message_=reason;
    else if (confirmedMainboard(lastProbe_)) message_=reason+' '+message_;
    else message_=reason+" Rückgabe an das Mainboard unbestätigt.";
    return false;
}

bool FanSession::stop() {
    if (!active()) return lastProbe_.isEmpty() || confirmedMainboard(lastProbe_);
    confirmed_.reset();
    quietEcC_.reset();
    layout_=curve::Layout::Standard;
    const int fd=std::exchange(fd_,closed);
    int stopError;
    {
        const auto cleanup=qScopeGuard([fd]{fan_io::closeDevice(fd);});
        stopError=fan_io::call(fd,KTC_STOP,nullptr);
        stoppedByOwner_=stopError==0;
        lastProbe_=queryStatus(fd,true,Capabilities::Read);
    }
    // The close handler may itself have waited on a slow controller.
    const bool board=confirmedMainboard(lastProbe_);
    message_=!board && lastProbe_["mode"]=="mainboard" ? problem(-ETIME)
                                                       : lastProbe_["message"].toString();
    // An old owner can get EPERM after watchdog expiry or a failed STEP.
    // GET would still say mainboard even if another regulator now owns it.
    if (board && (!stopError || stopError==-EPERM)) return true;
    if (stopError && stopError!=-EPERM && message_!=problem(stopError))
        message_=problem(stopError)+' '+message_;
    return false;
}
}
