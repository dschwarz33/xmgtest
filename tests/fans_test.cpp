#include "fans.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <sys/file.h>

namespace {

void check(bool value, const char *expression, int line)
{
    if (!value)
        qFatal("Test fehlgeschlagen in Zeile %d: %s", line, expression);
}
#define CHECK(expression) check((expression), #expression, __LINE__)

void put(const QString &fileName, const QByteArray &data)
{
    QFile file(fileName);
    CHECK(file.open(QIODevice::WriteOnly));
    CHECK(file.write(data) == data.size());
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir sandbox;
    CHECK(sandbox.isValid());
    const auto root = sandbox.path();
    const auto run = [&](const QStringList &args) {return ktc::detail::fanCommand(root, args);};
    const QStringList toCool{"set", "cool", "--from", "balanced", "--apply"};
    const QStringList toBalanced{"set", "balanced", "--from", "cool", "--apply"};

    const auto absent = run({"status"});
    CHECK(absent["ok"].toBool());
    CHECK(!absent["readable"].toBool());
    CHECK(!absent["can_control"].toBool());
    CHECK(run(toCool)["reason"] == "no_interface");
    CHECK(run({"set", "cool"})["reason"] == "usage");
    CHECK(run({"set", "quiet", "--from", "balanced", "--apply"})["reason"] == "usage");

    const auto hwmon = root + "/class/hwmon/hwmon10/";
    CHECK(QDir().mkpath(hwmon));
    put(hwmon + "name", "uniwill\n");
    put(hwmon + "fan1_input", "5600\n");
    put(hwmon + "fan2_input", "0\n");
    put(hwmon + "fan3_input", "-1\n");
    put(hwmon + "fan4_input", "unknown\n");
    put(hwmon + "pwm1_enable", "2\n");
    const auto sensor = run({"status"});
    const auto rpm = sensor["rpm"].toObject();
    CHECK(sensor["readable"].toBool());
    CHECK(rpm.size() == 2);
    CHECK(rpm["uniwill fan1"].toInt() == 5600);
    CHECK(rpm["uniwill fan2"].toInt(-1) == 0);
    CHECK(!sensor["can_control"].toBool());

    const auto acpi = root + "/firmware/acpi/";
    CHECK(QDir().mkpath(acpi));
    const auto legacy = acpi + "platform_profile";
    put(legacy, "balanced\n");
    CHECK(run(toCool)["reason"] == "unreadable");
    put(legacy + "_choices", "balanced performance\n");
    CHECK(run(toCool)["reason"] == "no_cool_pair");
    put(legacy + "_choices", "cool  balanced performance\n");
    CHECK(run({"status"})["can_control"].toBool());
    CHECK(run({"set", "cool", "--from", "balanced"})["reason"] == "usage");
    CHECK(run(toBalanced)["reason"] == "conflict");
    CHECK(run({"status"})["profile"] == "balanced");
    {
        QFile holder(legacy);
        CHECK(holder.open(QIODevice::ReadWrite));
        CHECK(::flock(holder.handle(), LOCK_EX | LOCK_NB) == 0);
        CHECK(run(toCool)["reason"] == "busy");
        CHECK(holder.readLine() == "balanced\n");
    }
    const auto changed = run(toCool);
    CHECK(changed["ok"].toBool() && changed["confirmed"].toBool());
    CHECK(changed["before"] == "balanced" && changed["profile"] == "cool");
    CHECK(run(toCool)["reason"] == "conflict");
    CHECK(run(toBalanced)["confirmed"].toBool());
    put(legacy, "custom\n");
    CHECK(run(toCool)["reason"] == "other_profile");

    const auto prefix = root + "/class/platform-profile/platform-profile-";
    const auto driver = prefix + "0/";
    CHECK(QDir().mkpath(driver));
    put(driver + "choices", "cool balanced\n");
    put(driver + "profile", "balanced\n");
    CHECK(run(toCool)["confirmed"].toBool());
    CHECK(run({"status"})["interface"] == driver + "profile");
    CHECK(run(toBalanced)["confirmed"].toBool());
    CHECK(QDir().mkpath(prefix + "1"));
    CHECK(run(toCool)["reason"] == "ambiguous");
    QFile pwm(hwmon + "pwm1_enable");
    CHECK(pwm.open(QIODevice::ReadOnly) && pwm.readAll() == "2\n");
    return 0;
}
