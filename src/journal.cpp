#include "journal.hpp"

#include <QLibrary>
#include <QUuid>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <limits>
#include <poll.h>
#include <sys/eventfd.h>
#include <thread>
#include <unistd.h>

namespace ktc {
namespace journal_detail {

int waitMilliseconds(quint64 deadlineUs, quint64 nowUs) {
    constexpr quint64 usPerMs = 1000;
    if (deadlineUs == std::numeric_limits<quint64>::max()) return -1;
    if (deadlineUs <= nowUs) return 0;
    const quint64 remaining = deadlineUs - nowUs;
    const quint64 ms = remaining / usPerMs + (remaining % usPerMs != 0);
    return static_cast<int>(std::min<quint64>(ms, std::numeric_limits<int>::max()));
}

QJsonObject classify(const QByteArray &bytes) {
    const auto limited = bytes.first(std::min(rawLimit,bytes.size()));
    const auto raw = QString::fromUtf8(limited);
    const auto line = raw.toLower();
    QJsonObject event{{"source","journal"},{"raw",raw},{"truncated",bytes.size()>rawLimit}};
    // Retain the original bytes as well if a binary field or a split UTF-8
    // sequence could not be represented losslessly in a JSON string.
    if (raw.toUtf8()!=limited)
        event["raw_b64"] = QString::fromLatin1(limited.toBase64());
    auto label = [&](const char *kind, const char *text) {
        event["kind"] = kind;
        event["message"] = text;
    };
    if (line.contains("hardware error") || line.contains("machine check") ||
        line.contains("mce:") || line.contains("edac "))
        label("kernel_hardware","Kernelmeldung zur Hardware");
    else if (line.contains("out of memory") || line.contains("oom-kill"))
        label("kernel_memory","Kernelmeldung zu Speichermangel");
    else if (line.contains("nvrm: xid") || line.contains("gpu reset") ||
             line.contains("gpu has fallen off") || line.contains("gpu hang"))
        label("kernel_gpu","Kernelmeldung zum Grafikprozessor");
    else if ((line.contains("acpi") || line.contains("ec:")) &&
             (line.contains("timeout") || line.contains("timed out") ||
              line.contains("error") || line.contains("ae_time")))
        label("kernel_acpi","Kernelmeldung zu ACPI oder EC");
    else if (line.contains("thermal") || line.contains("temperature") ||
             line.contains("prochot") || line.contains("throttl"))
        label("kernel_thermal","Kernelmeldung zu Temperatur oder Begrenzung");
    else if (line.contains("i/o error") || line.contains("blk_update_request"))
        label("kernel_io","Kernelmeldung zu einem Ein- oder Ausgabefehler");
    else
        label("kernel","Kernelmeldung");
    return event;
}

bool Checkpoint::accept(const QString &entryBoot, quint64 monoUs, bool exactCursor) {
    if (matching) {
        matching = false;
        if (exactCursor) return false;
        ++gaps;
    }
    if (entryBoot!=boot || monoUs<floorUs) return false;
    floorUs = monoUs;
    return true;
}

void Mailbox::state(const QString &status, const QString &message, int code) {
    std::scoped_lock lock(mutex_);
    status_ = status;
    message_ = message;
    error_ = code;
}

void Mailbox::post(QJsonObject event) {
    std::scoped_lock lock(mutex_);
    if (events_.size() >= queueLimit) {
        events_.removeFirst();
        ++dropped_;
    }
    events_.append(std::move(event));
}

void Mailbox::rotated() {
    std::scoped_lock lock(mutex_);
    ++rotations_;
}

void Mailbox::lostCursor() {
    std::scoped_lock lock(mutex_);
    ++gaps_;
}

QJsonObject Mailbox::take() {
    std::scoped_lock lock(mutex_);
    QJsonObject result{{"status",status_},{"message",message_},{"events",events_},
                       {"dropped",dropped_},{"rotations",rotations_},{"gaps",gaps_},
                       {"errno",error_}};
    events_ = {};
    dropped_ = 0;
    return result;
}

} // namespace journal_detail

namespace {
using namespace journal_detail;
constexpr int retryDelayMs = 5000;
constexpr int backlogDelayMs = 10;
constexpr int journalLocalOnly = 1 << 0;
constexpr int journalSystem = 1 << 2;
constexpr int journalInvalidate = 2;
constexpr auto infiniteTimeout = std::numeric_limits<uint64_t>::max();
constexpr qsizetype cursorLimit = 1024;
constexpr quint64 usPerSecond = 1'000'000;
constexpr quint64 nsPerUs = 1000;

quint64 monoNow() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC,&ts);
    return static_cast<quint64>(ts.tv_sec)*usPerSecond +
           static_cast<quint64>(ts.tv_nsec)/nsPerUs;
}

// Runtime binding of the stable C ABI from systemd/sd-journal.h and sd-id128.h.
// Only the opaque context and documented sd_id128_t value type are needed.
struct Journal;
union BootId {
    uint8_t bytes[16];
    uint64_t qwords[2];
};

struct Api {
    QLibrary library{QStringLiteral("libsystemd.so.0")};
    int (*open)(Journal **,int){};
    void (*close)(Journal *){};
    int (*match)(Journal *,const void *,size_t){};
    int (*threshold)(Journal *,size_t){};
    int (*seekTail)(Journal *){};
    int (*seekMono)(Journal *,BootId,uint64_t){};
    int (*seekCursor)(Journal *,const char *){};
    int (*previous)(Journal *){};
    int (*next)(Journal *){};
    int (*getCursor)(Journal *,char **){};
    int (*testCursor)(Journal *,const char *){};
    int (*getData)(Journal *,const char *,const void **,size_t *){};
    int (*getTime)(Journal *,uint64_t *,BootId *){};
    int (*getFd)(Journal *){};
    int (*getMask)(Journal *){};
    int (*getTimeout)(Journal *,uint64_t *){};
    int (*process)(Journal *){};

    template<typename Fn> bool symbol(Fn &function, const char *name) {
        function = reinterpret_cast<Fn>(library.resolve(name));
        return function != nullptr;
    }

    bool load() {
        return library.load() && symbol(open,"sd_journal_open") &&
            symbol(close,"sd_journal_close") && symbol(match,"sd_journal_add_match") &&
            symbol(threshold,"sd_journal_set_data_threshold") &&
            symbol(seekTail,"sd_journal_seek_tail") &&
            symbol(seekMono,"sd_journal_seek_monotonic_usec") &&
            symbol(seekCursor,"sd_journal_seek_cursor") &&
            symbol(previous,"sd_journal_previous") && symbol(next,"sd_journal_next") &&
            symbol(getCursor,"sd_journal_get_cursor") && symbol(testCursor,"sd_journal_test_cursor") &&
            symbol(getData,"sd_journal_get_data") && symbol(getTime,"sd_journal_get_monotonic_usec") &&
            symbol(getFd,"sd_journal_get_fd") && symbol(getMask,"sd_journal_get_events") &&
            symbol(getTimeout,"sd_journal_get_timeout") && symbol(process,"sd_journal_process");
    }
};

struct Reader {
    Api &api;
    const BootId boot;
    Journal *handle = nullptr;

    ~Reader() { if (handle) api.close(handle); }

    int since(quint64 timestamp) { return api.seekMono(handle,boot,timestamp); }
    int seek(const QByteArray &cursor) { return api.seekCursor(handle,cursor.constData()); }

    int start() {
        int rc = api.open(&handle,journalLocalOnly | journalSystem);
        if (rc<0) return rc;
        const QByteArray id = QByteArray::fromRawData(
            reinterpret_cast<const char *>(boot.bytes),sizeof(boot.bytes));
        const QByteArray filter = "_BOOT_ID="+id.toHex();
        rc = api.match(handle,filter.constData(),filter.size());
        if (rc<0) return rc;
        rc = api.match(handle,"_TRANSPORT=kernel",0);
        if (rc<0) return rc;
        rc = api.threshold(handle,rawLimit+sizeof("MESSAGE="));
        if (rc<0) return rc;
        // Arm notifications before probing for access. A successful open()
        // alone is no evidence of permission to read the system journal.
        rc = api.getFd(handle);
        if (rc<0) return rc;
        return probe();
    }

    int probe() {
        int rc = api.seekTail(handle);
        if (rc<0) return rc;
        rc = api.previous(handle);
        return rc==0 ? -ENODATA : rc;
    }

    int readOne(Checkpoint &point, Mailbox &output) {
        int rc = api.next(handle);
        if (rc<=0) return rc;
        uint64_t timestamp{};
        BootId entry{};
        rc = api.getTime(handle,&timestamp,&entry);
        if (rc<0) return rc;
        const int matched = point.matching ? api.testCursor(handle,point.cursor.constData()) : 0;
        if (matched<0) return matched;
        const auto gaps = point.gaps;
        const bool belongs = std::memcmp(entry.bytes,boot.bytes,sizeof(boot.bytes))==0;
        const bool accept = point.accept(belongs ? point.boot : QString{},timestamp,matched>0);
        if (gaps!=point.gaps) output.lostCursor();
        if (!accept) return 1;

        char *text = nullptr;
        rc = api.getCursor(handle,&text);
        if (rc<0) return rc;
        std::unique_ptr<char, decltype(&std::free)> cursor(text,&std::free);
        if (!text || strnlen(text,cursorLimit+1)>cursorLimit) return -EBADMSG;
        const void *field{};
        size_t length{};
        constexpr size_t prefix = sizeof("MESSAGE=")-1;
        rc = api.getData(handle,"MESSAGE",&field,&length);
        if (rc<0 && rc!=-ENOENT) return rc;
        QJsonObject item;
        if (rc==-ENOENT) {
            item = {{"source","journal"},{"kind","kernel"},{"message","Kernelmeldung ohne Text"},
                    {"raw",QJsonValue::Null}};
        } else {
            if (!field || length<prefix || std::memcmp(field,"MESSAGE=",prefix)!=0)
                return -EBADMSG;
            const auto size = std::min<size_t>(length-prefix,rawLimit+1);
            item = classify(QByteArray(static_cast<const char *>(field)+prefix,
                                       static_cast<qsizetype>(size)));
        }
        point.cursor = text;
        item["cursor"] = QString::fromLatin1(point.cursor);
        item["boot_id"] = point.boot;
        item["mono_us"] = static_cast<qint64>(timestamp);
        output.post(std::move(item));
        return 1;
    }

    int follow(std::stop_token stop, int cancel, Checkpoint &point, Mailbox &output) {
        int rc = start();
        if (rc<0) return rc;
        rc = point.resume(*this);
        if (rc<0) return rc;
        output.state("valid","Kerneljournal des aktuellen Starts erreichbar.");
        while (!stop.stop_requested()) {
            int consumed = 0;
            for (;consumed<batchLimit && !stop.stop_requested();++consumed) {
                rc = readOne(point,output);
                if (rc<0) return rc;
                if (rc==0) break;
            }
            // Process large bursts in bounded batches. Cancel remains immediately
            // pollable even while the journal is producing messages continuously.
            const int fd = api.getFd(handle);
            if (fd<0) return fd;
            const int mask = api.getMask(handle);
            if (mask<0) return mask;
            uint64_t deadline = infiniteTimeout;
            rc = api.getTimeout(handle,&deadline);
            if (rc<0) return rc;
            int delay = waitMilliseconds(deadline,monoNow());
            if (consumed==batchLimit && (delay<0 || delay>backlogDelayMs))
                delay = backlogDelayMs;
            pollfd watch[]{{cancel,POLLIN,0},{fd,static_cast<short>(mask),0}};
            rc = poll(watch,std::size(watch),delay);
            if (rc<0) {
                if (errno==EINTR) continue;
                return -errno;
            }
            if (watch[0].revents || stop.stop_requested()) return 0;
            if (watch[1].revents & (POLLNVAL|POLLERR|POLLHUP)) return -EIO;
            rc = api.process(handle);
            if (rc<0) return rc;
            if (rc==journalInvalidate) {
                output.rotated();
                rc = probe();
                if (rc<0) return rc;
                rc = point.resume(*this);
                if (rc<0) return rc;
            }
        }
        return 0;
    }
};

} // namespace

struct KernelJournal::Impl {
    journal_detail::Mailbox output;
    const int cancel = eventfd(0,EFD_NONBLOCK | EFD_CLOEXEC);
    std::jthread thread;

    explicit Impl(const QString &bootId) {
        if (cancel<0) {
            output.state("error","Abbruchkanal für das Journal nicht verfügbar.",errno);
            return;
        }
        const auto sessionStart = monoNow();
        const auto uuid = QUuid::fromString(bootId);
        if (uuid.isNull()) {
            output.state("unavailable","Boot-ID für die Journalabfrage fehlt.");
            return;
        }
        try {
            thread = std::jthread([this,uuid,sessionStart](std::stop_token stop) {
                run(stop,uuid,sessionStart);
            });
        } catch (const std::system_error &error) {
            output.state("error","Journal-Thread konnte nicht starten.",error.code().value());
        }
    }

    ~Impl() {
        if (thread.joinable()) {
            thread.request_stop();
            while (eventfd_write(cancel,1)<0 && errno==EINTR) {}
            thread.join();
        }
        if (cancel>=0) ::close(cancel);
    }

    void run(std::stop_token stop, const QUuid &uuid, quint64 sessionStart) {
        Api api;
        if (!api.load()) {
            output.state("unsupported","libsystemd oder Journalfunktionen fehlen.");
            return;
        }
        BootId boot{};
        std::memcpy(boot.bytes,uuid.toRfc4122().constData(),sizeof(boot.bytes));
        Checkpoint point{uuid.toString(QUuid::WithoutBraces),sessionStart,{}};
        while (!stop.stop_requested()) {
            int rc = Reader{api,boot}.follow(stop,cancel,point,output);
            if (stop.stop_requested() || rc>=0) break;
            if (rc==-ENODATA || rc==-EACCES || rc==-EPERM || rc==-ENOENT)
                output.state("unavailable","Keine lesbaren Kernelmeldungen für diesen Systemstart. Journalzugriff prüfen.",-rc);
            else
                output.state("error",QString("Kerneljournal nicht lesbar. Fehler %1.").arg(-rc),-rc);
            pollfd watch{cancel,POLLIN,0};
            if (poll(&watch,1,retryDelayMs)>0) break;
        }
    }
};

KernelJournal::KernelJournal(const QString &bootId) : impl_(std::make_unique<Impl>(bootId)) {}
KernelJournal::~KernelJournal() = default;
QJsonObject KernelJournal::drain() { return impl_->output.take(); }

} // namespace ktc
