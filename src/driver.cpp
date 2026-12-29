#include "driver.hpp"
#include "../driver/xne16a25.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>

namespace ktc::detail {
namespace {
QString readLine(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readLine()).trimmed() : QString();
}
}
QJsonObject driverStatus(const QString &sysRoot,const QJsonObject &rpm) {
    const auto base=sysRoot+"/class/dmi/id/";
    const QString sku=readLine(base+"product_sku");
    const QString bios=readLine(base+"bios_version");
    const QString ec=readLine(base+"ec_firmware_release");
    const bool firmware=bios==KTC_BIOS && ec==KTC_EC;
    const bool model=sku==KTC_PRODUCT_SKU && readLine(base+"sys_vendor")==KTC_SYS_VENDOR &&
                     readLine(base+"board_vendor")==KTC_BOARD_VENDOR && readLine(base+"board_name")==KTC_BOARD_NAME;
    const QString platform=sysRoot+"/bus/platform/devices/" KTC_PLATFORM;
    const bool present=readLine(platform+"/firmware_node/hid")==KTC_HID;
    const auto link=QFileInfo(platform+"/driver");
    const QString bound=QFileInfo(link.canonicalFilePath()).fileName();
    const bool loaded=QFileInfo::exists(sysRoot+"/module/" KTC_DRIVER);
    const bool active=loaded && present && model && firmware && bound==KTC_DRIVER;
    QJsonArray conflicts;
    for (const char *module : {"uniwill_laptop", "tuxedo_io", "tuxedo_keyboard", "uniwill_wmi"})
        if (QFileInfo::exists(sysRoot+"/module/"+module)) conflicts.append(module);

    QJsonObject notebook;
    if (active) {
        for (int i=1; i<=KTC_FAN_COUNT; ++i) {
            const auto key=QStringLiteral("fan%1").arg(i);
            const auto value=rpm.value(KTC_DRIVER " "+key);
            if (value.toInt(-1)>=0 && value.toInt()<=KTC_MAX_RPM)
                notebook.insert(key,value);
        }
    }
    QString status, message;
    if (active) {
        status=notebook.size()==KTC_FAN_COUNT ? "reading" : "incomplete";
        message=status=="reading" ? "XMG-Lüftertreiber aktiv. Beide Drehzahlen verfügbar."
                                  : "XMG-Lüftertreiber aktiv. Mindestens ein Messwert fehlt.";
        if (!conflicts.isEmpty()) message+=" Weiterer EC-Treiber geladen.";
    } else if (!model) {
        status="other_model";
        message="Dieses Modell wird über vorhandene Linux-Sensoren ausgelesen.";
    } else if (!firmware) {
        status="firmware_mismatch";
        message="Für diese Firmware ist der XMG-Lüftertreiber nicht freigegeben.";
    } else if (!present) {
        status="no_acpi";
        message="Der ACPI-Anschluss für die internen Lüfter fehlt.";
    } else if (link.isSymLink() || !conflicts.isEmpty() || loaded) {
        status="occupied";
        message=bound.isEmpty() ? "Ein weiterer Treiber ist geladen. Kein zusätzlicher Zugriff."
                                : QString("ACPI wird von %1 verwaltet.").arg(bound);
    } else {
        status="unbound";
        message="XNE16A25 erkannt. Der optionale XMG-Lüftertreiber ist nicht geladen.";
    }
    const bool control=active && QFileInfo::exists(sysRoot+"/class/misc/ktc_fans");
    const auto version=loaded ? readLine(sysRoot+"/module/" KTC_DRIVER "/version") : QString{};
    return {{"version",version},{"status",status},{"message",message},{"sku",sku},{"bios",bios},{"ec",ec},{"model_match",model},
            {"acpi_present",present},{"bound_to",bound},{"loaded",loaded},{"active",active},
            {"other_modules",conflicts},{"notebook_rpm",notebook},{"read_only",!control}};
}
}
