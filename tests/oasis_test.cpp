#include "oasis.hpp"
#include "oasis_protocol.hpp"
#include "oasis_store.hpp"
#include <QTemporaryDir>
#include <QFile>
#include <QJsonDocument>
#include <QLockFile>

#include <QCoreApplication>
#include <QJsonArray>

namespace {
void check(bool value, const char *expression, int line) {
    if (!value)
        qFatal("OASIS-Test fehlgeschlagen in Zeile %d: %s", line, expression);
}
#define CHECK(expr) check((expr), #expr, __LINE__)
} // namespace

int main(int argc, char **argv) {
    QTemporaryDir sandbox;
    CHECK(sandbox.isValid());
    qputenv("XDG_CONFIG_HOME", sandbox.path().toLocal8Bit());
    qputenv("XDG_RUNTIME_DIR", sandbox.path().toLocal8Bit());
    qputenv("HOME", sandbox.path().toLocal8Bit());
    qputenv("DBUS_SYSTEM_BUS_ADDRESS", "unix:path=/nonexistent-ktc-test-bus");
    QCoreApplication app(argc, argv);
    using namespace ktc;
    using namespace ktc::lct;

    CHECK(modelForName("CoolingSystem LCT22002") == mk2);
    CHECK(modelForName("LCT21001") == mk1);
    CHECK(modelForName("CoolingSystem LCT22003").isEmpty());
    CHECK(modelForName("Other device LCT21001").isEmpty());
    CHECK(modelForName("CoolingSystem LCT22002 DFU").isEmpty());
    CHECK(firmware("CoolingSystem FW V1.00.00", mk1) == "CoolingSystem FW V1.00.00");
    CHECK(firmware("LCT21001 Version 1.0.0.7", mk2).isEmpty());
    CHECK(firmware("CoolingSystem FW V2.0", "Unknown").isEmpty());
    const QByteArray realMk2("MCU F/W Version: 2.0.0.4");
    CHECK(firmware(realMk2, mk2) == QString::fromLatin1(realMk2));
    CHECK(firmware(realMk2, mk1).isEmpty());
    CHECK(firmware(realMk2, "unknown").isEmpty());
    CHECK(firmware("MCU F/W Version: 2.0.0", mk2).isEmpty());
    CHECK(firmware("MCU F/W Version: 2.0.0.4extra", mk2).isEmpty());
    CHECK(firmware("MCU F/W Version: 2x0x0x4", mk2).isEmpty());
    CHECK(firmware(realMk2 + QByteArray(1, char(0)) + "extra", mk2).isEmpty());
    CHECK(firmware(realMk2 + QByteArray(maxFirmwareLength, char(0)), mk2).isEmpty());
    CHECK(firmware("V1.2", mk1).isEmpty());
    CHECK(firmware(QByteArray(64, 'x'), mk1).isEmpty());
    CHECK(firmware("CoolingSystem FW V2.0\r\n", mk2) == "CoolingSystem FW V2.0");
    CHECK(meter(QByteArray::fromHex("fe320002000000ef")) == flowNormal);
    CHECK(meter(QByteArray::fromHex("fe310000000000ef")) == 0);
    CHECK(meterReply(QByteArray::fromHex("fe320002000000ef"), mk1) == flowNormal);
    CHECK(meterReply(QByteArray::fromHex("fe320502ef"), mk2) == flowNormal);
    CHECK(!meterReply(QByteArray::fromHex("fe310002000000ef"), mk1));
    CHECK(!meterReply(QByteArray::fromHex("fe310002000000ef"), mk2));
    CHECK(!meterReply(QByteArray::fromHex("fe320002000001ef"), mk1));
    CHECK(!meterReply(QByteArray::fromHex("fe320002010000ef"), mk2));
    CHECK(!meterReply(QByteArray(), mk2));
    CHECK(!meter(QByteArray::fromHex("fe320002ef")));
    // Hardware fixture from the LCT22002 with the pump at rest.
    CHECK(meter(QByteArray::fromHex("fe320501ef"), mk2) == 1);
    CHECK(meter(QByteArray::fromHex("fe320502ef"), mk2) == flowNormal);
    CHECK(!meter(QByteArray::fromHex("fe320502ef"), mk1));
    CHECK(!meter(QByteArray::fromHex("fe320502ef")));
    CHECK(!meter(QByteArray::fromHex("fe320002ef"), mk2));
    CHECK(!meter(QByteArray::fromHex("fe310502ef"), mk2));
    CHECK(!meter(QByteArray::fromHex("fe320502ff"), mk2));
    CHECK(!meter(QByteArray::fromHex("fe320502"), mk2));
    CHECK(!meter(QByteArray::fromHex("fe32050200ef"), mk2));
    CHECK(!meter(QByteArray(), mk2));
    CHECK(!meter(QByteArray::fromHex("fe320002000000ff")));
    CHECK(!meter(QByteArray::fromHex("fe190002000000ef")));
    CHECK(frame(Code::MeterQuery, off).toHex() == "fe320000000000ef");
    CHECK(controls(50,60).size() == 3);
    CHECK(controls(49,60).isEmpty());
    CHECK(controls(80,59).isEmpty());
    CHECK(controls(100,100).last().toHex() == "fe1b0164000000ef");
    CHECK(headLed("static", 1, 52, 255).toHex() == "fe1e010134ff00ef");
    CHECK(headLed("breathe", 1, 52, 255).toHex() == "fe1e010134ff01ef");
    CHECK(headLed("colorful", 0, 0, 0).toHex() == "fe1e0100000002ef");
    CHECK(headLed("breathe-color", 255, 0, 255).toHex() == "fe1e01ff00ff03ef");
    CHECK(headLed("off", 0, 0, 0).toHex() == "fe1e0000000000ef");
    CHECK(headLed("off", 0, 0, 1).isEmpty());
    CHECK(headLed("static", 0, -1, 0).isEmpty());
    CHECK(headLed("static", 256, 0, 0).isEmpty());
    CHECK(headLed("bogus", 0, 0, 0).isEmpty());
    CHECK(oasis_limits::freshCurve(1, 1501));
    CHECK(!oasis_limits::freshCurve(1, 1502));
    CHECK(!oasis_limits::freshCurve(5, 4));
    CHECK(!oasis_limits::freshCurve(-1, -1));
    CHECK(!oasis_limits::freshCurve(5, -1));

    const QString address = "c0:10:20:30:40:5a";
    const auto preview = oasis({"set", address, "70", "90", "--dry-run"});
    CHECK(preview["ok"].toBool());
    CHECK(preview["dry_run"].toBool());
    CHECK(!preview["write_accepted"].toBool(true));
    CHECK(!preview.contains("address"));
    CHECK(oasis({"set", "saved", "50", "60", "--dry-run"})["ok"].toBool());
    const auto frames = preview["frames"].toArray();
    CHECK(frames.size() == 3);
    CHECK(frames.at(0) == "fe 1a 01 00 00 00 00 ef");
    CHECK(frames.at(1) == "fe 1c 01 5a 03 00 00 ef");
    CHECK(frames.at(2) == "fe 1b 01 46 00 00 00 ef");
    const auto light = oasis({"led", "saved", "breathe", "1", "52", "255", "--dry-run"});
    CHECK(light["ok"].toBool() && light["dry_run"].toBool());
    CHECK(light["action"] == "led" && light["led_mode"] == "breathe");
    CHECK(light["red"] == 1 && light["green"] == 52 && light["blue"] == 255);
    CHECK(light["accepted_frames"] == 0 && light["expected_frames"] == 1);
    CHECK(light["write_state"] == "not_sent" && !light["led_verified"].toBool(true));
    CHECK(!light["write_accepted"].toBool(true) && light["flow_ok"].isNull());
    CHECK(light["frames"].toArray() == QJsonArray{"fe 1e 01 01 34 ff 01 ef"});
    const QString target = "saved:" + newId();
    // This test never opens a Bluetooth connection or starts discovery.
    const QList<QStringList> invalidArgs{
        {}, {"saved", "--apply"}, {"forget"}, {"forget", "saved", "--apply"},
        {"remember", "invalid", "--apply"}, {"remember", address, "--apply"},
        {"remember", newId(), "--connect"}, {"remember", newId(), "--apply", "--connect"},
        {"remember", newId(), "--force", "--apply"}, {"remember", address, "--connect", "--apply"},
        {"connect"}, {"connect", target}, {"connect", "saved", "--apply"},
        {"connect", address, "--apply"}, {"connect", "saved:invalid", "--apply"},
        {"connect", target, "--dry-run"}, {"connect", target, "--apply", "--apply"},
        {"connect", target, "--discover"}, {"connect", "saved", "--discover", "--apply"},
        {"connect", target, "--connect", "--apply"}, {"connect", address, "--discover", "--apply"},
        {"connect", target, "--apply", "--discover"}, {"connect", target, "--discover", "--dry-run"},
        {"status", "saved:invalid"}, {"scan", "0"}, {"scan","31"}, {"scan", "abc"}, {"scan","2","3"},
        {"status","00:00:00:00:00:00"}, {"status","FF:FF:FF:FF:FF:FF"},
        {"status","00:00:00:00:00:7X"}, {"status",address,"--dry-run"},
        {"watch","saved"}, {"watch",address}, {"watch",target,"--apply"},
        {"set",address,"50","60"}, {"set",address,"50","60","--force"},
        {"set",address,"50","60","--dry-run","--apply"},
        {"led",target,"static","255","0","0"}, {"led",target,"static","0","0","0","--force"},
        {"led","saved","static","0","0","0","--apply"}, {"led",address,"off","0","0","0","--apply"},
        {"led",target,"static","-1","0","0","--dry-run"}, {"led",target,"static","0","0","256","--dry-run"},
        {"led",target,"static","000000000001","0","0","--dry-run"},
        {"led",target,"unknown","0","0","0","--dry-run"}, {"led",target,"off","1","0","0","--dry-run"},
        {"curve","saved","70","60","1","--apply"}, {"curve",target,"70","60","1","--dry-run"},
        {"curve",target,"50","59","1","--apply"}, {"curve",target,"70","60","-1","--apply"},
        {"curve",target,"50","60","9223372036854775808","--apply"}, {"curve",target,"50","60","1.0","--apply"},
        {"set",address,"50","101","--dry-run"}, {"set",address,"101","60","--dry-run"},
        {"set",address,"-1","60","--dry-run"}, {"set",address,"50","0","--dry-run"},
        {"set",address,"60","60.2","--dry-run"}, {"set",address,"4294967396","60","--dry-run"}};
    for (const auto &args : invalidArgs) {
        const auto out = oasis(args);
        CHECK(out["ok"].isBool() && !out["ok"].toBool());
        CHECK(out["action"] == args.value(0));
        CHECK(!out["message"].toString().isEmpty());
    }

    const auto own = Binding{address.toUpper(),mk2,newId()};
    CHECK(!savedBinding());
    CHECK(!oasis({"saved"})["saved"].toBool(true));
    CHECK(!oasis({"status","saved"})["ok"].toBool(true));
    CHECK(oasis({"connect",target,"--apply"})["failure_stage"]=="binding");
    saveBinding(own);
    const auto state = oasis({"saved"});
    CHECK(state["saved"].toBool() && state["id"] == own.id && state["model"] == mk2);
    CHECK(!QJsonDocument(state).toJson().contains(own.address.toLatin1()));
    CHECK(own.matches("saved") && own.matches("saved:" + own.id) && own.matches(address));
    CHECK(!own.matches("saved:" + newId()));
    CHECK(!oasis({"forget","saved:" + newId(),"--apply"})["ok"].toBool(true));
    const auto stale=oasis({"connect","saved:" + newId(),"--apply"});
    CHECK(stale["ok"]==false && stale["failure_stage"]=="binding" && stale["write_state"]=="not_sent");
    QLockFile guard(sandbox.filePath("keytempcontrol-oasis.lock"));
    CHECK(guard.tryLock());
    CHECK(!oasis({"forget","--apply"})["ok"].toBool(true));
    const auto blocked=oasis({"connect","saved:" + own.id,"--apply"});
    CHECK(blocked["ok"]==false && blocked["failure_stage"]=="lock");
    CHECK(blocked["handshake"]==false && blocked["write_accepted"]==false);
    CHECK(blocked["expected_frames"]==0 && blocked["accepted_frames"]==0 && blocked["flow_ok"].isNull());
    const auto busy = oasis({"led","saved:" + own.id,"off","0","0","0","--apply"});
    CHECK(!busy["ok"].toBool(true) && busy["write_state"] == "not_sent");
    CHECK(!busy["write_accepted"].toBool(true) && busy["accepted_frames"] == 0);
    CHECK(busy["expected_frames"] == 1 && busy["action"] == "led");
    CHECK(savedBinding()->id == own.id);
    guard.unlock();
    CHECK(oasis({"forget","saved:" + own.id,"--apply"})["ok"].toBool());
    CHECK(!savedBinding());
    QFile config(sandbox.filePath("KeyTempControl/oasis.json"));
    CHECK(config.open(QFile::WriteOnly));
    CHECK(config.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner));
    CHECK(config.write("bad") > 0);
    config.close();
    CHECK(!oasis({"saved"})["ok"].toBool(true));
    CHECK(oasis({"forget","--apply"})["ok"].toBool());
    CHECK(!config.exists());
    saveBinding(own);
    CHECK(config.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ReadOther));
    CHECK(!oasis({"saved"})["ok"].toBool(true));
    CHECK(oasis({"forget","--apply"})["ok"].toBool());

    const auto token = newId();
    const auto proof = digest(token,own.address,own.model);
    replaceTickets(sandbox.path(), {{token, proof}});
    CHECK(takeTicket(sandbox.path(),token) == proof);
    CHECK(!oasis({"remember",token,"--apply"})["ok"].toBool(true));
    replaceTickets(sandbox.path(), {{token, proof}});
    QFile tickets(sandbox.filePath("keytempcontrol-oasis-selection.json"));
    CHECK(tickets.open(QFile::ReadWrite));
    auto data = QJsonDocument::fromJson(tickets.readAll()).object();
    data["created"] = data.value("created").toInteger() - selectionSeconds;
    CHECK(tickets.resize(0) && tickets.seek(0));
    CHECK(tickets.write(QJsonDocument(data).toJson()) > 0);
    tickets.close();
    CHECK(!oasis({"remember",token,"--apply"})["ok"].toBool(true));
    CHECK(!tickets.exists());
}
