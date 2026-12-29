#include "fans.hpp"
#include "fanclient.hpp"
#include "driver.hpp"
#include "sensors.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>

#include <sys/file.h>

namespace ktc {
namespace {

const QString cool = QStringLiteral("cool");
const QString balanced = QStringLiteral("balanced");

QString readValue(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readLine()).trimmed()
                                          : QString{};
}

struct Controller {
    QString path;
    QString choicesPath;
    bool ambiguous = false;

    bool operator==(const Controller &) const = default;
};

Controller controller(const QString &root)
{
    // On kernels with multiple profile drivers the global ACPI selector would
    // modify more than one device. Never try to guess the correct target.
    const QDir profiles(root + "/class/platform-profile");
    const auto devices = profiles.entryList({"platform-profile-*"}, QDir::Dirs);
    if (devices.size() > 1)
        return {{}, {}, true};
    if (devices.size() == 1) {
        const QDir device(profiles.filePath(devices.constFirst()));
        return {device.filePath("profile"), device.filePath("choices")};
    }
    const auto acpi = root + "/firmware/acpi/platform_profile";
    return QFileInfo::exists(acpi) ? Controller{acpi, acpi + "_choices"} : Controller{};
}

struct State {
    Controller device;
    QString profile;
    QStringList choices;
    QString blocker;
    QString explanation;
};

State inspect(const QString &root)
{
    State state;
    state.device = controller(root);
    const auto &device = state.device;
    if (device.ambiguous) {
        state.blocker = "ambiguous";
        state.explanation = "Mehrere Plattformtreiber aktiv. Kein eindeutiges Ziel.";
    } else if (device.path.isEmpty()) {
        state.blocker = "no_interface";
        state.explanation = "Der Kernel stellt kein Firmware-Kühlprofil bereit.";
    } else {
        state.profile = readValue(device.path);
        state.choices = readValue(device.choicesPath).simplified().split(' ', Qt::SkipEmptyParts);
        if (state.profile.isEmpty() || state.choices.isEmpty()) {
            state.blocker = "unreadable";
            state.explanation = "Firmware-Profil oder Profilliste nicht lesbar.";
        } else if (!state.choices.contains(cool) || !state.choices.contains(balanced)) {
            state.blocker = "no_cool_pair";
            state.explanation = "Die Firmware bietet cool und balanced nicht gemeinsam an.";
        } else if (state.profile != balanced && state.profile != cool) {
            state.blocker = "other_profile";
            state.explanation = "Das aktuelle Firmware-Profil liegt außerhalb von cool und balanced.";
        } else if (!QFileInfo(device.path).isWritable()) {
            state.blocker = "read_only";
            state.explanation = "Das Firmware-Profil ist für diesen Benutzer nur lesbar.";
        }
    }
    return state;
}

QJsonObject report(const State &state, const QJsonObject &rpm, const QJsonObject &driver)
{
    const bool allowed = state.blocker.isEmpty();
    const QString reading = rpm.isEmpty()
        ? QStringLiteral("Keine Lüfterdrehzahl über hwmon verfügbar.")
        : QStringLiteral("Drehzahlsensoren über hwmon verfügbar (%1).").arg(rpm.size());
    const auto action = allowed
        ? QStringLiteral("Firmware-Kühlprofil %1 aktiv.").arg(state.profile)
        : state.explanation;
    return {{"ok", true}, {"message", reading + ' ' + action}, {"reason", state.blocker},
            {"can_control", allowed}, {"profile", state.profile},
            {"choices", QJsonArray::fromStringList(state.choices)}, {"interface", state.device.path},
            {"driver",driver}, {"readable", !rpm.isEmpty()}, {"rpm", rpm}, {"manual_pwm", false}};
}

QJsonObject failure(QJsonObject data, const QString &reason, const QString &message)
{
    data.insert("ok", false);
    data.insert("reason", reason);
    data.insert("message", message);
    return data;
}

} // namespace

QJsonObject detail::fanCommand(const QString &sysRoot,const QStringList &args,
                               const std::optional<QJsonObject> &prefetchedFans)
{
    const bool status=args.isEmpty() || args==QStringList{"status"};
    // Only a read-only status request may reuse its own early RPM reply.
    // An empty reply is a measurement failure, not a reason to read again.
    const auto rpm=status && prefetchedFans ? *prefetchedFans : fanSnapshot(sysRoot);
    const auto driver = driverStatus(sysRoot, rpm);
    const auto state = inspect(sysRoot);
    auto data = report(state, rpm, driver);
    if (status)
        return data;

    const bool toCool = args == QStringList{"set", cool, "--from", balanced, "--apply"};
    const bool toBalanced = args == QStringList{"set", balanced, "--from", cool, "--apply"};
    if (!toCool && !toBalanced)
        return failure(data, "usage", "Erlaubt sind fans status, fans set cool --from balanced --apply "
                                      "oder fans set balanced --from cool --apply.");
    if (!state.blocker.isEmpty())
        return failure(data, state.blocker, state.explanation);

    const auto expected = toCool ? balanced : cool;
    const auto target = toCool ? cool : balanced;
    QFile selector(state.device.path);
    // ExistingOnly excludes file creation, ReadWrite excludes implicit truncation.
    if (!selector.open(QIODevice::ReadWrite | QIODevice::ExistingOnly | QIODevice::Unbuffered))
        return failure(data, "open_failed", "Kein Schreibzugriff auf das Firmware-Profil.");
    // Serialize cooperating KTC processes. The file descriptor releases this lock on close.
    if (::flock(selector.handle(), LOCK_EX | LOCK_NB) != 0)
        return failure(data, "busy", "Kein exklusiver Zugriff auf das Firmware-Profil.");

    const auto fresh = inspect(sysRoot);
    const auto actual = QString::fromUtf8(selector.readLine()).trimmed();
    if (fresh.device != state.device || !fresh.blocker.isEmpty() ||
        fresh.profile != expected || actual != expected || !selector.seek(0))
        return failure(report(fresh, rpm, driver), "conflict",
                       "Ausgangsprofil oder Schnittstelle geändert. Status neu abrufen.");

    const QByteArray command = target.toLatin1() + '\n';
    const bool written = selector.write(command) == command.size() && selector.flush();
    const auto after = inspect(sysRoot);
    data = report(after, rpm, driver);
    data.insert("before", actual);
    data.insert("requested", target);
    const bool confirmed = written && after.device == state.device && after.profile == target &&
                           selector.seek(0) && selector.readLine().trimmed() == target.toLatin1();
    data.insert("confirmed", confirmed);
    if (!confirmed)
        return failure(data, "unconfirmed",
                       "Profilwechsel nicht bestätigt. Tatsächlichen Status prüfen.");
    data.insert("message", QStringLiteral("Firmware-Profil %1 bestätigt. Lüfter bleiben in Automatik.")
                               .arg(target));
    return data;
}

static QJsonObject fanReport(const QStringList &args,StatusAccess access,
                             const std::optional<QJsonObject> &prefetchedFans=std::nullopt)
{
    const bool check=args==QStringList{"control"};
    auto out=detail::fanCommand(QStringLiteral("/sys"),check ? QStringList{"status"} : args,prefetchedFans);
    const auto driver=out.value("driver").toObject();
    auto info=fanControlStatus(check,Capabilities::Read,access);
    if (!driver.value("active").toBool() || !driver.value("other_modules").toArray().isEmpty()) {
        info["available"]=false;
        info["message"]=driver.value("message");
    }
    out["control"]=info;
    out["manual_pwm"]=info["mode"]=="program";
    if (check) {
        out["message"]=info["message"];
        out["ok"]=info.value("probed").toBool() && info["mode"]!="unavailable";
    }
    if ((args.isEmpty() || args.value(0)=="status") && driver["active"].toBool())
        out["message"]=driver.value("message").toString()+" "+info["message"].toString();
    return out;
}

QJsonObject fans(const QStringList &args)
{
    return fanReport(args,StatusAccess::Direct);
}

QJsonObject detail::backgroundFans(bool check,const std::optional<QJsonObject> &prefetchedFans)
{
    return fanReport({check?"control":"status"},StatusAccess::SensorWorker,prefetchedFans);
}

} // namespace ktc
