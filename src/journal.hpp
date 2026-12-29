#pragma once

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>

#include <memory>
#include <mutex>

namespace ktc {

// One owning thread per sd_journal. Readers only access the bounded mailbox.
class KernelJournal final {
public:
    explicit KernelJournal(const QString &bootId);
    ~KernelJournal();
    KernelJournal(const KernelJournal &) = delete;
    KernelJournal &operator=(const KernelJournal &) = delete;
    [[nodiscard]] QJsonObject drain();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

namespace journal_detail {

constexpr qsizetype queueLimit = 128;
constexpr qsizetype rawLimit = 4096;
constexpr int batchLimit = 32;

[[nodiscard]] int waitMilliseconds(quint64 deadlineUs, quint64 nowUs);
[[nodiscard]] QJsonObject classify(const QByteArray &bytes);

struct Checkpoint {
    QString boot;
    quint64 floorUs;
    QByteArray cursor;
    bool matching = false;
    qint64 gaps = 0;

    // A seek needs a subsequent next() and test_cursor(). If a file vanished,
    // next() may already have returned the very first unconsumed message.
    template<class Reader>
    int resume(Reader &reader) {
        matching = !cursor.isEmpty();
        return matching ? reader.seek(cursor) : reader.since(floorUs);
    }

    [[nodiscard]] bool accept(const QString &entryBoot, quint64 monoUs, bool exactCursor);
};

class Mailbox {
public:
    void state(const QString &status, const QString &message, int code = 0);
    void post(QJsonObject event);
    void rotated();
    void lostCursor();
    [[nodiscard]] QJsonObject take();

private:
    std::mutex mutex_;
    QJsonArray events_;
    QString status_ = QStringLiteral("unavailable");
    QString message_ = QStringLiteral("Kerneljournal wird geöffnet.");
    qint64 dropped_ = 0;
    qint64 rotations_ = 0;
    qint64 gaps_ = 0;
    int error_ = 0;
};

} // namespace journal_detail
} // namespace ktc
