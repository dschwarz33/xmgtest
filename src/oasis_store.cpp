#include "oasis_store.hpp"
#include "oasis_protocol.hpp"

#include <QCryptographicHash>
#include <time.h>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QSaveFile>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QUuid>
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace ktc::lct {
namespace {
constexpr int schema = 1;
constexpr int maxConfigBytes = 64 * 1024;
constexpr auto selectionFile = "/keytempcontrol-oasis-selection.json";
constexpr auto bindingFile = "/oasis.json";
constexpr auto privateMode = S_IRUSR | S_IWUSR;
constexpr auto privateDirectoryMode = privateMode | S_IXUSR;
constexpr auto permissionMask = S_IRWXU | S_IRWXG | S_IRWXO;
constexpr auto ioError = "Die private OASIS-Datei lässt sich nicht sicher öffnen.";
constexpr auto invalidConfig = "Ungültige OASIS-Datei. Lokale Zuordnung prüfen.";
constexpr auto invalidSelection = "Keine gültige Auswahl. Bitte erneut suchen und die eigene OASIS bestätigen.";

qint64 ticketClock() {
    // Includes time spent suspended and is independent of wall-clock changes.
    struct timespec now {};
    require(::clock_gettime(CLOCK_BOOTTIME,&now)==0, invalidSelection);
    return now.tv_sec;
}

QString configPath(bool create) {
    const auto base = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
    require(!base.isEmpty() && QDir::isAbsolutePath(base), "Kein lokaler Konfigurationsordner verfügbar.");
    const auto directory = base + "/KeyTempControl";
    const auto encoded = QFile::encodeName(directory);
    if (create) {
        require(QDir().mkpath(base), ioError);
        require(::mkdir(encoded.constData(), privateDirectoryMode) == 0 || errno == EEXIST, ioError);
    }
    struct stat info {};
    if (::lstat(encoded.constData(), &info) != 0)
        require(!create && errno == ENOENT, ioError);
    else
        require(S_ISDIR(info.st_mode) && info.st_uid == ::geteuid() &&
                !(info.st_mode & (S_IWGRP | S_IWOTH)), ioError);
    return directory + bindingFile;
}

std::optional<QJsonObject> readPrivate(const QString &path) {
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0) {
        require(errno == ENOENT, ioError);
        return {};
    }
    const auto closeFd = qScopeGuard([fd] { ::close(fd); });
    struct stat info {};
    require(::fstat(fd, &info) == 0 && S_ISREG(info.st_mode) && info.st_uid == ::geteuid() &&
            (info.st_mode & permissionMask) == privateMode && info.st_nlink == 1, ioError);
    QFile file;
    require(file.open(fd, QIODevice::ReadOnly), ioError);
    const auto content = file.read(maxConfigBytes + 1);
    require(file.error() == QFile::NoError && content.size() <= maxConfigBytes, invalidConfig);
    const auto document = QJsonDocument::fromJson(content);
    require(document.isObject() && document.object()["version"].toInt() == schema, invalidConfig);
    return document.object();
}

void writePrivate(const QString &path, QJsonObject data) {
    data["version"] = schema;
    const auto bytes = QJsonDocument(data).toJson(QJsonDocument::Compact);
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    require(bytes.size() <= maxConfigBytes && file.open(QIODevice::WriteOnly) &&
            file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner) &&
            file.write(bytes) == bytes.size() && file.commit(), "OASIS-Datei konnte nicht atomar gespeichert werden.");
}

void erasePrivate(const QString &path) {
    const auto encoded = QFile::encodeName(path);
    struct stat info {};
    if (::lstat(encoded.constData(), &info) != 0) {
        require(errno == ENOENT, ioError);
        return;
    }
    require(S_ISREG(info.st_mode) && info.st_uid == ::geteuid() && ::unlink(encoded.constData()) == 0,
            "Lokale OASIS-Datei konnte nicht entfernt werden.");
}
} // namespace

bool validId(const QString &id) {
    static const QRegularExpression format(QStringLiteral(R"(\A[a-f0-9]{32}\z)"));
    return format.match(id).hasMatch();
}

QString newId() {
    return QUuid::createUuid().toString(QUuid::Id128);
}

bool Binding::matches(const QString &target) const {
    return target == "saved" || target == "saved:" + id ||
           (validAddress(target) && target.toUpper() == address);
}

QJsonObject Binding::describe() const {
    constexpr int suffixLength = 5; // last two octets, including separator
    return {{"model", model}, {"label", model + " · …:" + address.right(suffixLength)},
            {"saved", !id.isEmpty()}, {"id", id}};
}

std::optional<Binding> savedBinding() {
    const auto item = readPrivate(configPath(false));
    if (!item)
        return {};
    Binding device{item->value("address").toString(), item->value("model").toString(),
                   item->value("id").toString()};
    require(validAddress(device.address) && device.address == device.address.toUpper() &&
            (device.model == mk1 || device.model == mk2) && validId(device.id), invalidConfig);
    return device;
}

void saveBinding(const Binding &device) {
    require(!savedBinding(), "Es ist bereits eine OASIS gespeichert. Erst lokal vergessen.");
    writePrivate(configPath(true), {{"address",device.address},{"model",device.model},{"id",device.id}});
}

void forgetBinding() {
    erasePrivate(configPath(false));
}

QString digest(const QString &token, const QString &address, const QString &model) {
    const auto identity = (token + "|" + address + "|" + model).toLatin1();
    return QString::fromLatin1(QCryptographicHash::hash(identity, QCryptographicHash::Sha256).toHex());
}

void replaceTickets(const QString &runtime, const QJsonObject &tickets) {
    const auto path = runtime + selectionFile;
    if (tickets.isEmpty())
        erasePrivate(path);
    else
        writePrivate(path, {{"created",ticketClock()}, {"tickets",tickets}});
}

QString takeTicket(const QString &runtime, const QString &token) {
    const auto record = readPrivate(runtime + selectionFile);
    require(validId(token) && record.has_value(), invalidSelection);
    const auto ticket = record->value("tickets").toObject().value(token).toString();
    require(!ticket.isEmpty(), invalidSelection);
    replaceTickets(runtime, {});
    const auto now = ticketClock();
    const auto created = record->value("created").toInteger();
    require(created <= now && created > now - selectionSeconds, invalidSelection);
    return ticket;
}

} // namespace ktc::lct
