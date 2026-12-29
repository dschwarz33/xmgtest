"""End-to-end test on an isolated D-Bus. No Bluetooth hardware or system bus."""
import json
import stat
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

try:
    import dbus
    import dbus.mainloop.glib
    import dbus.service
    from gi.repository import GLib
except ImportError as error:
    print(f"Optional D-Bus test modules unavailable: {error}")
    sys.exit(77)

if not shutil.which("dbus-daemon"):
    print("No local dbus-daemon")
    sys.exit(77)

MAC = "C0:10:20:30:40:5A"
OTHER = "C0:10:20:30:40:5B"
CACHED = "C0:10:20:30:40:5C"
COLLISION = "C1:20:30:40:40:5A"
HCI = "/org/bluez/hci0"
DEVICE = HCI + "/dev_" + MAC.replace(":", "_")
SERVICE = DEVICE + "/service0001"
TX = SERVICE + "/char0002"
RX = SERVICE + "/char0003"
ADAPTER_IFACE = "org.bluez.Adapter1"
DEVICE_IFACE = "org.bluez.Device1"
SERVICE_IFACE = "org.bluez.GattService1"
CHAR_IFACE = "org.bluez.GattCharacteristic1"
PROPERTIES = "org.freedesktop.DBus.Properties"
HELLO = "7377"
METER = "fe320000000000ef"
ENABLE = "fe1a0100000000ef"
PUMP = "fe1c015a030000ef"
FAN = "fe1b0146000000ef"
LED = "fe1e01ff340100ef"
LED_OFF = "fe1e0000000000ef"


def uuid(code):
    return f"6e40000{code}-b5a3-f393-e0a9-e50e24dcca9e"


class State:
    connected = False
    advertisement = "updated"
    model = "LCT22002"
    notifying = False
    timing = "immediate"
    reject = None
    disconnect_on = None
    change_on = None
    duplicate = False
    reject_connect = False
    absent_until_scan = False
    change_binding = None
    missing_state = False
    reject_stop = False
    reply = b"CoolingSystem FW V2.0.0.4"
    meter_reply = bytes.fromhex("fe320002000000ef")
    service_id = uuid(1)
    events = []
    objects = {}


class Bluez(dbus.service.Object):
    @dbus.service.method("org.freedesktop.DBus.ObjectManager", in_signature="", out_signature="a{oa{sa{sv}}}")
    def GetManagedObjects(self):
        devices = {
            HCI: {ADAPTER_IFACE: {"Powered": True}},
            HCI + "/cached": {DEVICE_IFACE: {"Name": "CoolingSystem LCT21001", "Address": CACHED,
                                             "Adapter": dbus.ObjectPath(HCI), "RSSI": dbus.Int16(-42)}},
            HCI + "/collision": {DEVICE_IFACE: {"Name": "CoolingSystem LCT22002", "Address": COLLISION,
                                                "Adapter": dbus.ObjectPath(HCI), "RSSI": dbus.Int16(-50)}},
            DEVICE: {DEVICE_IFACE: {"Name": "CoolingSystem " + State.model, "Address": MAC,
                                    "Connected": State.connected, "ServicesResolved": State.connected,
                                    "Adapter": dbus.ObjectPath(HCI), "RSSI": dbus.Int16(-57)}},
            HCI + "/other": {DEVICE_IFACE: {"Name": "Not a cooler", "Alias": "CoolingSystem LCT22002",
                                            "Address": OTHER, "Adapter": dbus.ObjectPath(HCI)}},
            SERVICE: {SERVICE_IFACE: {"UUID": State.service_id, "Device": dbus.ObjectPath(DEVICE)}},
            TX: {CHAR_IFACE: {"UUID": uuid(2), "Service": dbus.ObjectPath(SERVICE),
                              "Flags": dbus.Array(["write"], signature="s")}},
            RX: {CHAR_IFACE: {"UUID": uuid(3), "Service": dbus.ObjectPath(SERVICE),
                              "Flags": dbus.Array(["notify"], signature="s"), "Notifying": State.notifying,
                              "Value": dbus.ByteArray(b"CoolingSystem FW V2.0.0.1")}},
        }
        if State.duplicate:
            devices[HCI + "/duplicate"] = devices[DEVICE]
        if State.missing_state:
            del devices[DEVICE][DEVICE_IFACE]["Connected"]
        if State.absent_until_scan and "scan" not in State.events:
            del devices[DEVICE]
        return devices

    @dbus.service.signal("org.freedesktop.DBus.ObjectManager", signature="oa{sa{sv}}")
    def InterfacesAdded(self, path, interfaces):
        pass

    @dbus.service.method(ADAPTER_IFACE, in_signature="a{sv}", out_signature="")
    def SetDiscoveryFilter(self, options):
        assert options["Transport"] == "le"

    @dbus.service.method(ADAPTER_IFACE, in_signature="", out_signature="")
    def StartDiscovery(self):
        State.events.append("scan")
        assert self is State.objects[HCI]

        def announce():
            # The preexisting foreign OASIS has a stronger, cached RSSI.
            # An unrelated alias notification must not qualify it as live.
            State.objects[HCI + "/cached"].PropertiesChanged(DEVICE_IFACE, {"Alias": "Cooler"}, [])
            if State.advertisement == "collision":
                State.objects[HCI + "/collision"].PropertiesChanged(DEVICE_IFACE, {"RSSI": dbus.Int16(-52)}, [])
            if State.advertisement in ("updated","collision"):
                State.objects[DEVICE].PropertiesChanged(DEVICE_IFACE, {"RSSI": dbus.Int16(-57)}, [])
            elif State.advertisement == "added":
                node = self.GetManagedObjects()[DEVICE]
                State.objects["/"].InterfacesAdded(DEVICE, node)
            return False

        GLib.timeout_add(75, announce)

    @dbus.service.method(ADAPTER_IFACE, in_signature="", out_signature="")
    def StopDiscovery(self):
        State.events.append("stop")

    @dbus.service.method(DEVICE_IFACE, in_signature="", out_signature="")
    def Connect(self):
        assert self is State.objects[DEVICE]
        State.events.append("connect")
        if State.reject_connect:
            raise dbus.exceptions.DBusException("simulated", name="org.bluez.Error.InProgress")
        State.connected = True

    @dbus.service.method(DEVICE_IFACE, in_signature="", out_signature="")
    def Disconnect(self):
        State.connected = False
        State.events.append("disconnect")

    @dbus.service.method(CHAR_IFACE, in_signature="", out_signature="")
    def StartNotify(self):
        State.notifying = True
        State.events.append("subscribe")
        if State.timing == "mk2_start":
            self.PropertiesChanged(CHAR_IFACE, {"Value": dbus.ByteArray(bytes.fromhex("fe310502ef"))}, [])
        if State.timing == "before_sw":
            self.PropertiesChanged(CHAR_IFACE, {"Value": dbus.ByteArray(State.reply)}, [])

    @dbus.service.method(CHAR_IFACE, in_signature="", out_signature="")
    def StopNotify(self):
        State.notifying = False
        State.events.append("unsubscribe")
        if State.reject_stop:
            raise dbus.exceptions.DBusException("simulated", name="org.bluez.Error.Failed")

    @dbus.service.method(CHAR_IFACE, in_signature="aya{sv}", out_signature="")
    def WriteValue(self, data, options):
        assert self is State.objects[TX]
        assert options["type"] == "request" and State.notifying
        frame = bytes(data).hex()
        State.events.append(frame)
        if frame == State.disconnect_on:
            State.connected = False
        if frame == State.change_on:
            State.model = "LCT21001"
        if frame == METER and State.change_binding:
            State.change_binding()
        if frame == State.reject:
            if frame == METER:
                # Even a matching notification cannot undo a GATT failure.
                State.objects[RX].PropertiesChanged(CHAR_IFACE, {"Value": dbus.ByteArray(State.meter_reply)}, [])
            raise dbus.exceptions.DBusException("simulated", name="org.bluez.Error.Failed")
        if frame == HELLO:
            payload = State.reply if State.timing != "before_sw" else None
        elif frame == (ENABLE if State.timing == "before_meter" else METER):
            payload = State.meter_reply
        else:
            return
        if payload:
            def notify():
                State.objects[RX].PropertiesChanged(CHAR_IFACE, {"Value": dbus.ByteArray(payload)}, [])
                return False

            if frame == METER and State.timing == "stale_curve":
                # Within the flow timeout, but too late to use the temperature sample.
                GLib.timeout_add(1550, notify)
            elif frame == METER and State.timing == "missing_post" and FAN in State.events:
                return
            elif State.timing == "delayed":
                GLib.timeout_add(50, notify)
            else:
                # A matching notification can arrive before WriteValue returns.
                notify()
                if State.timing == "duplicate" and frame == METER:
                    other = bytes.fromhex("fe320001000000ef")
                    State.objects[RX].PropertiesChanged(CHAR_IFACE, {"Value": dbus.ByteArray(other)}, [])

    @dbus.service.signal(PROPERTIES, signature="sa{sv}as")
    def PropertiesChanged(self, iface, properties, invalid):
        pass


def simulate(private, env):
    dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
    conn = dbus.bus.BusConnection(private)
    name = dbus.service.BusName("org.bluez", bus=conn)
    State.objects = {p: Bluez(name, p) for p in ["/", HCI, HCI + "/cached", HCI + "/collision", DEVICE, SERVICE, TX, RX]}

    def run(*args):
        State.events.clear()
        loop = GLib.MainLoop()
        with subprocess.Popen([sys.argv[1], *args], env=env, text=True, stdout=subprocess.PIPE) as child:
            def poll():
                if child.poll() is None:
                    return True
                loop.quit()
                return False

            GLib.timeout_add(20, poll)
            loop.run()
            out = json.loads(child.stdout.read())
            assert (child.returncode == 0) == out["ok"], out
            assert args[0] == out["action"], out
            assert not any(mac in str(out) for mac in (MAC, OTHER, CACHED, COLLISION))
            return out


    registry = Path(env["XDG_CONFIG_HOME"]) / "KeyTempControl" / "oasis.json"
    selection = Path(env["XDG_RUNTIME_DIR"]) / "keytempcontrol-oasis-selection.json"

    def ticket(kind="updated"):
        State.advertisement = kind
        scan = run("scan", "1")
        assert scan["ok"] and scan["selection_seconds"] == 90, scan
        assert State.events == ["scan", "stop"]
        assert len(scan["devices"]) == 1, scan
        only = scan["devices"][0]
        assert only["model"] == State.model and only["label"].endswith("40:5A")
        assert not only["saved"] and only["rssi_dbm"] == -57
        assert stat.S_IMODE(selection.stat().st_mode) == 0o600
        assert MAC not in selection.read_text() and CACHED not in selection.read_text()
        return only["token"]

    def remember(token):
        return run("remember", token, "--apply")

    State.advertisement = None
    assert not run("saved")["saved"] and not State.events
    assert not run("status", CACHED)["ok"] and not State.events
    assert not run("set", MAC, "70", "90", "--apply")["ok"] and not State.events
    assert not remember(CACHED)["ok"] and not State.events
    assert run("scan", "1")["devices"] == [] and not selection.exists()
    State.advertisement = "collision"
    ambiguous = run("scan", "1")["devices"]
    assert len(ambiguous) == 2 and all(d["ambiguous"] and "token" not in d for d in ambiguous)
    assert not selection.exists()
    selected = ticket()
    State.advertisement = "collision"
    assert not remember(selected)["ok"] and State.events == ["scan","stop"]
    stale = ticket("added")
    valid = ticket()
    assert not remember(stale)["ok"] and not State.events
    State.advertisement = None
    assert not remember(valid)["ok"] and State.events == ["scan", "stop"]
    assert not remember(valid)["ok"] and not State.events
    assert not registry.exists()

    State.service_id = uuid(4)
    assert not remember(ticket())["ok"]
    assert State.events == ["scan", "stop", "connect", "disconnect"]
    State.service_id = uuid(1)
    good = State.reply
    for bad in (b"", b"Unknown device 1.0.0.1"):
        State.reply = bad
        assert not remember(ticket())["ok"]
        assert State.events == ["scan", "stop", "connect", "subscribe", HELLO, "unsubscribe", "disconnect"]
        assert not registry.exists()

    # Real Mk2 replies. StartNotify can emit an unrelated meter update.
    State.reply = b"MCU F/W Version: 2.0.0.4"
    State.meter_reply = bytes.fromhex("fe320501ef")
    State.timing = "mk2_start"

    # A retained first link must not save an unverified device or accept
    # a failed flow read, even when the owner has confirmed the scan token.
    State.reject = METER
    first_token = ticket()
    failed = run("remember", first_token, "--connect", "--apply")
    assert not failed["ok"] and failed["handshake"] and failed["failure_stage"] == "flow"
    assert not registry.exists() and not State.connected
    assert State.events == ["scan", "stop", "connect", "subscribe", HELLO, METER, "unsubscribe", "disconnect"]
    assert not run("remember", first_token, "--connect", "--apply")["ok"] and not State.events
    State.reject = None

    def conflicting_binding():
        # Another process replaced the file outside the cooperating lock.
        registry.parent.mkdir(mode=0o700, exist_ok=True)
        registry.write_text(json.dumps({"version": 1, "model": State.model, "address": MAC, "id": "a" * 32}))
        registry.chmod(0o600)

    State.change_binding = conflicting_binding
    conflict = run("remember", ticket(), "--connect", "--apply")
    assert not conflict["ok"] and conflict["failure_stage"] == "binding"
    assert State.events == ["scan", "stop", "connect", "subscribe", HELLO, METER, "unsubscribe", "disconnect"]
    assert not State.connected and json.loads(registry.read_text())["id"] == "a" * 32
    registry.unlink()
    State.change_binding = None
    paired = run("remember", ticket(), "--connect", "--apply")
    assert paired["ok"] and paired["saved"] and paired["handshake"] and paired["connection_retained"]
    assert paired["flow_code"] == 1 and not paired["flow_ok"] and paired["write_state"] == "not_sent"
    assert State.events == ["scan", "stop", "connect", "subscribe", HELLO, METER, "unsubscribe"]
    assert State.connected and not State.notifying
    assert run("forget", "saved:" + paired["id"], "--apply")["ok"] and State.connected
    State.connected = False
    registration = remember(ticket())
    assert registration["firmware"] == State.reply.decode("ascii")
    assert registration["flow_code"] == 1 and registration["flow_ok"] is False
    assert registration["accepted_frames"] == 0 and not registration["write_accepted"]
    State.timing = "immediate"
    assert registration["ok"] and registration["saved"] and registration["handshake"]
    assert State.events == ["scan", "stop", "connect", "subscribe", HELLO, METER, "unsubscribe", "disconnect"]
    assert stat.S_IMODE(registry.stat().st_mode) == 0o600
    assert json.loads(registry.read_text())["address"] == MAC
    assert not selection.exists()
    state = run("saved")
    assert not State.events and state["id"] == registration["id"]
    strict = "saved:" + state["id"]

    def connect(target=strict, discover=False):
        response = run("connect", target, *(["--discover"] if discover else []), "--apply")
        assert not response["write_accepted"] and response["write_state"] == "not_sent"
        assert response["accepted_frames"] == response["expected_frames"] == 0
        assert not response["setpoints_verified"]
        return response

    # A stored ID is required. Pairing and setpoint writes are forbidden.
    # Discovery requires separate approval even on a lost connection.
    assert not connect("saved:" + paired["id"])["ok"] and not State.events
    assert not connect("saved:" + paired["id"], discover=True)["ok"] and not State.events
    State.absent_until_scan = True
    assert not connect()["ok"] and not State.events
    State.advertisement = None
    assert not connect(discover=True)["ok"] and State.events == ["scan", "stop"]
    State.advertisement = "updated"
    assert connect(discover=True)["ok"] and State.connected
    assert State.events == ["scan", "stop", "connect", "subscribe", HELLO, METER, "unsubscribe"]
    State.absent_until_scan = False
    assert connect(discover=True)["ok"] and State.connected
    assert State.events == ["subscribe", HELLO, METER, "unsubscribe"]
    State.connected = False
    State.duplicate = True
    assert not connect()["ok"] and not State.events
    State.duplicate = False
    State.missing_state = True
    assert not connect()["ok"] and not State.events
    State.missing_state = False
    State.model = "LCT21001"
    assert not connect()["ok"] and not State.events
    State.model = "LCT22002"
    State.reject_connect = True
    assert not connect()["ok"] and State.events == ["connect"]
    State.reject_connect = False
    State.advertisement = None
    State.reject_stop = True
    assert not connect()["ok"] and not State.connected
    assert State.events == ["connect", "subscribe", HELLO, METER, "unsubscribe", "disconnect"]
    State.reject_stop = False
    original = registry.read_bytes()
    State.change_binding = conflicting_binding
    conflict = connect()
    assert not conflict["ok"] and conflict["failure_stage"] == "binding"
    assert conflict["flow_ok"] is None and "flow_code" not in conflict
    assert State.events == ["connect", "subscribe", HELLO, METER, "unsubscribe", "disconnect"]
    assert not State.connected and json.loads(registry.read_text())["id"] == "a" * 32
    registry.write_bytes(original)
    State.change_binding = None
    State.timing = "before_sw"
    timeout = connect()
    assert not timeout["ok"] and not timeout["handshake"] and not State.connected
    assert State.events == ["connect", "subscribe", HELLO, "unsubscribe", "disconnect"]
    State.timing = "immediate"
    State.reject = METER
    incomplete = connect()
    assert not incomplete["ok"] and incomplete["handshake"] and incomplete["meter_error"]
    assert State.events == ["connect", "subscribe", HELLO, METER, "unsubscribe", "disconnect"]
    State.reject = None
    State.change_on = HELLO
    changed = connect()
    assert not changed["ok"] and State.connected
    assert State.events == ["connect", "subscribe", HELLO, "unsubscribe"]
    State.change_on = None
    State.model = "LCT22002"
    State.connected = False
    State.disconnect_on = METER
    lost = connect()
    assert not lost["ok"] and not lost.get("connection_retained") and not State.connected
    assert lost["flow_ok"] is None and "flow_code" not in lost
    assert State.events == ["connect", "subscribe", HELLO, METER, "unsubscribe"]
    State.disconnect_on = None
    keep = connect()
    assert keep["ok"] and keep["handshake"] and keep["connection_retained"] and State.connected
    assert keep["id"] == state["id"] and keep["model"] == State.model and keep["flow_code"] == 1
    assert keep["flow_ok"] is False and not State.notifying
    assert State.events == ["connect", "subscribe", HELLO, METER, "unsubscribe"]
    State.meter_reply = bytes.fromhex("fe320502ef")
    checked = connect()
    assert checked["flow_ok"] is True and checked["connection_retained"]
    assert State.events == ["subscribe", HELLO, METER, "unsubscribe"]
    State.reject = HELLO
    assert not connect()["ok"] and State.connected
    assert State.events == ["subscribe", HELLO, "unsubscribe"]
    State.reject = None
    State.connected = False
    State.advertisement = "updated"

    def curve(target=strict, stamp=None):
        if stamp is None:
            stamp = time.clock_gettime_ns(time.CLOCK_BOOTTIME) // 1_000_000
        return run("curve", target, "70", "90", str(stamp), "--apply")

    def led(target=strict):
        return run("led", target, "static", "255", "52", "1", "--apply")

    inactive = curve()
    assert inactive["failure_stage"] == "connection"
    assert not inactive["ok"] and inactive["write_state"] == "not_sent" and not State.events
    assert not run("watch", strict)["ok"] and not State.events
    State.meter_reply = bytes.fromhex("fe320502ef")
    checked = run("status", strict)
    assert checked["flow_code"] == 2 and checked["flow_ok"] is True
    assert checked["connection_retained"] is False
    assert checked["accepted_frames"] == 0 and not checked["write_accepted"]
    assert State.events == ["scan", "stop", "connect", "subscribe", HELLO, METER, "unsubscribe", "disconnect"]
    State.meter_reply = bytes.fromhex("fe310502ef")
    push = run("status", strict)
    assert push["flow_ok"] is None and "flow_code" not in push
    State.reply = good
    State.meter_reply = bytes.fromhex("fe320002000000ef")
    wrong = "saved:" + ("f" * 32)
    assert not led(wrong)["ok"] and not State.events
    assert not curve(wrong)["ok"] and not State.events
    assert not run("watch", wrong)["ok"] and not State.events
    assert not remember(state["id"])["ok"] and not State.events
    assert not run("forget", wrong, "--apply")["ok"] and not State.events
    assert not run("set", wrong, "70", "90", "--apply")["ok"] and not State.events
    assert not run("set", CACHED, "70", "90", "--apply")["ok"] and not State.events
    assert not run("status", OTHER)["ok"] and not State.events
    State.model = "LCT21001"
    assert not run("status", strict)["ok"] and State.events == ["scan", "stop"]
    State.model = "LCT22002"
    assert run("status", strict)["flow_ok"] is True
    assert State.events == ["scan", "stop", "connect", "subscribe", HELLO, METER, "unsubscribe", "disconnect"]
    assert run("set", strict, "70", "90", "--dry-run")["dry_run"] and not State.events
    response = run("set", strict, "70", "90", "--apply")
    assert response["ok"] and response["write_accepted"] and response["flow_ok"]
    assert not response["setpoints_verified"] and response["id"] == state["id"]
    assert State.events == ["scan", "stop", "connect", "subscribe", HELLO, ENABLE, PUMP, FAN,
                            METER, "unsubscribe"]
    assert response["write_state"] == "accepted" and response["expected_frames"] == response["accepted_frames"] == 3
    watched = run("watch", strict)
    assert watched["ok"] and watched["handshake"] and watched["flow_ok"] and watched["id"] == state["id"]
    assert "failure_stage" not in watched and "failure_stage" not in response
    assert watched["connection_retained"] and response["connection_retained"]
    assert watched["write_state"] == "not_sent" and State.connected
    assert State.events == ["subscribe", HELLO, METER, "unsubscribe"]
    assert run("status", strict)["ok"] and State.connected
    assert State.events == ["subscribe", HELLO, METER, "unsubscribe"]
    State.disconnect_on = METER
    dropped = curve()
    assert not dropped["ok"] and dropped["write_state"] == "not_sent" and not State.connected
    assert State.events == ["subscribe", HELLO, METER, "unsubscribe"]
    State.connected = True
    assert not run("watch", strict)["ok"] and not State.connected
    assert State.events == ["subscribe", HELLO, METER, "unsubscribe"]
    State.connected = True
    State.disconnect_on = PUMP
    dropped = curve()
    assert not dropped["ok"] and dropped["write_state"] == "partial" and not State.connected
    assert dropped["accepted_frames"] == 2 and not dropped["write_accepted"]
    assert State.events == ["subscribe", HELLO, METER, ENABLE, PUMP, "unsubscribe"]
    State.connected = True
    State.disconnect_on = None

    # Head LED writes do not enable or change the pump, fan or flash memory.
    light = led()
    assert light["ok"] and light["write_accepted"] and not light["led_verified"] and light["flow_ok"]
    assert light["expected_frames"] == light["accepted_frames"] == 1 and light["id"] == state["id"]
    assert State.events == ["subscribe", HELLO, LED, METER, "unsubscribe"]
    State.meter_reply = bytes.fromhex("fe320501ef")
    dark = run("led", strict, "off", "0", "0", "0", "--apply")
    assert dark["ok"] and dark["write_accepted"] and dark["flow_ok"] is False
    assert State.events == ["subscribe", HELLO, LED_OFF, METER, "unsubscribe"]
    blocked = curve()
    assert blocked["failure_stage"] == "pre_flow"
    assert not blocked["ok"] and blocked["pre_flow_code"] == 1 and blocked["write_state"] == "not_sent"
    assert blocked["flow_ok"] is None and "flow_code" not in blocked
    assert State.events == ["subscribe", HELLO, METER, "unsubscribe"]
    State.meter_reply = bytes.fromhex("fe310002000000ef")
    spontaneous = curve()
    assert not spontaneous["ok"] and spontaneous["pre_flow_code"] is None and spontaneous["meter_error"]
    assert State.events == ["subscribe", HELLO, METER, "unsubscribe"]
    State.meter_reply = bytes.fromhex("fe320502ef")
    State.reject = HELLO
    unverified = led()
    assert not unverified["ok"] and not unverified["handshake"] and unverified["write_state"] == "not_sent"
    assert State.events == ["subscribe", HELLO, "unsubscribe"]
    State.reject = METER
    rejected = curve()
    assert not rejected["ok"] and rejected["pre_flow_code"] is None and rejected["meter_error"]
    assert State.events == ["subscribe", HELLO, METER, "unsubscribe"]
    light = led()
    assert light["ok"] and light["write_accepted"] and light["flow_ok"] is None and light["meter_error"]
    assert "flow_code" not in light and not light["led_verified"]
    assert State.events == ["subscribe", HELLO, LED, METER, "unsubscribe"]
    State.reject = LED
    uncertain = led()
    assert not uncertain["ok"] and uncertain["write_state"] == "uncertain" and uncertain["accepted_frames"] == 0
    assert uncertain["handshake"] and not uncertain["write_accepted"] and uncertain["id"] == state["id"]
    assert State.events == ["subscribe", HELLO, LED, "unsubscribe"]
    State.reject = PUMP
    partial = curve()
    assert not partial["ok"] and partial["write_state"] == "partial" and partial["accepted_frames"] == 1
    assert partial["id"] == state["id"] and not partial["write_accepted"] and partial["pre_flow_code"] == 2
    assert "flow_code" not in partial and partial["flow_ok"] is None
    assert State.events == ["subscribe", HELLO, METER, ENABLE, PUMP, "unsubscribe"]
    State.reject = None
    assert not curve(stamp=1)["ok"] and not State.events
    State.timing = "stale_curve"
    expired = curve()
    assert expired["failure_stage"] == "sample"
    assert not expired["ok"] and expired["pre_flow_code"] == 2 and expired["write_state"] == "not_sent"
    assert State.events == ["subscribe", HELLO, METER, "unsubscribe"]
    State.timing = "missing_post"
    unconfirmed = curve()
    assert not unconfirmed["ok"] and unconfirmed["write_accepted"] and unconfirmed["pre_flow_code"] == 2
    assert "flow_code" not in unconfirmed and unconfirmed["flow_ok"] is None and unconfirmed["meter_error"]
    assert State.events == ["subscribe", HELLO, METER, ENABLE, PUMP, FAN, METER, "unsubscribe"]
    State.timing = "immediate"
    control = curve()
    assert control["ok"] and control["write_accepted"] and not control["setpoints_verified"]
    assert control["pre_flow_code"] == control["flow_code"] == 2 and control["flow_ok"]
    assert control["sample_boot_ms"] > 0 and control["accepted_frames"] == control["expected_frames"] == 3
    assert State.events == ["subscribe", HELLO, METER, ENABLE, PUMP, FAN, METER, "unsubscribe"]
    State.meter_reply = bytes.fromhex("fe320002000000ef")
    # These signals are valid frames but belong to earlier phases of the same
    # connection. Never reuse them to authorize writes or confirm later flow.
    State.timing = "before_sw"
    early = run("set", strict, "70", "90", "--apply")
    assert not early["ok"] and not early.get("handshake"), early
    assert State.events == ["subscribe", HELLO, "unsubscribe"]
    State.timing = "before_meter"
    early = run("set", strict, "70", "90", "--apply")
    assert early["handshake"] and early["write_accepted"] and early["accepted_frames"] == 3
    assert early["flow_ok"] is None and "flow_code" not in early, early
    assert State.events == ["subscribe", HELLO, ENABLE, PUMP, FAN, METER, "unsubscribe"]
    for timing in ("delayed", "duplicate"):
        State.timing = timing
        status = run("status", strict)
        assert status["ok"] and status["handshake"] and status["flow_ok"], status
        assert State.events == ["subscribe", HELLO, METER, "unsubscribe"]
    State.timing = "immediate"
    State.advertisement = None
    assert run("scan", "1")["devices"][0]["connected"]
    assert run("forget", strict, "--apply")["ok"] and not State.events
    assert not registry.exists() and not selection.exists() and State.connected
    assert not run("saved")["saved"] and not State.events
    assert not run("status", MAC)["ok"] and not State.events
    assert run("scan", "1")["devices"] == []


with tempfile.TemporaryDirectory() as tmp:
    socket = Path(tmp) / "sim.sock"
    proc_env = {**os.environ, "XDG_RUNTIME_DIR": tmp, "HOME": tmp, "XDG_CONFIG_HOME": tmp}
    command = ["dbus-daemon", "--session", "--address=unix:path=" + str(socket),
               "--nofork", "--nopidfile", "--print-address=1"]
    with subprocess.Popen(command, env=proc_env, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as daemon:
        try:
            address = daemon.stdout.readline().decode().strip()
            if not address:
                error = daemon.stderr.read().decode()
                print(error)
                sys.exit(77 if "Operation not permitted" in error else 1)
            assert address.startswith("unix:path=" + str(socket) + ",")
            simulate(address, {**proc_env, "KTC_TEST_ADDRESS": address, "DBUS_SYSTEM_BUS_ADDRESS": address,
                               "DBUS_SESSION_BUS_ADDRESS": address})
            print("Mock BlueZ: discovery, retained links, handshake, LED, curve guards, partial writes and flow OK")
        finally:
            daemon.terminate()
