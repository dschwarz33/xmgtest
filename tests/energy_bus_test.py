"""Exercise real Qt signal delivery using only private, read-only fake services."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading

try:
    import dbus
    import dbus.service
    from dbus.mainloop.glib import DBusGMainLoop
    from gi.repository import GLib
except ImportError:
    sys.exit(77)

if "--private" not in sys.argv:
    if not shutil.which("dbus-run-session"):
        sys.exit(77)
    sys.exit(subprocess.call(["dbus-run-session", "--", sys.executable, "-B", __file__, sys.argv[1], "--private"]))

DBusGMainLoop(set_as_default=True)
bus = dbus.SessionBus()
power = "org.freedesktop.UPower.PowerProfiles"
props = "org.freedesktop.DBus.Properties"
tuned = "com.redhat.tuned"
loop = GLib.MainLoop()


class Provider(dbus.service.Object):
    active = "balanced"
    actual = "balanced"
    reads = 0

    @dbus.service.signal(props, signature="sa{sv}as")
    def PropertiesChanged(self, interface, changed, invalidated):
        pass

    def change(self):
        # Both edges are shorter than a sensor interval. Keep both signals.
        for name in ("power-saver", "balanced", "performance"):
            self.active = name
            self.PropertiesChanged(power, {"ActiveProfile": dbus.String(name)}, [])
        return False

    @dbus.service.method(props, in_signature="s", out_signature="a{sv}")
    def GetAll(self, interface):
        assert interface == power
        self.reads += 1
        if self.reads == 1:
            GLib.timeout_add(500, self.change)
        return {"ActiveProfile": self.active, "PerformanceDegraded": "",
                "Profiles": dbus.Array([{"Profile": self.active, "Driver": "tuned"}], signature="a{sv}"),
                "ActiveProfileHolds": dbus.Array([], signature="a{sv}")}


class Tuned(dbus.service.Object):
    @dbus.service.method(tuned + ".control", out_signature="s")
    def active_profile(self):
        # The first post-change GetAll is still ahead of TuneD.
        if ppd.active == "unknown":
            return "throughput-performance"
        if ppd.reads >= 3:
            ppd.actual = "xmg-leistung"
        return ppd.actual


ppd = Provider(dbus.service.BusName(power, bus=bus), "/org/freedesktop/UPower/PowerProfiles")
backend = Tuned(dbus.service.BusName(tuned, bus=bus), "/Tuned")
thread = threading.Thread(target=loop.run, daemon=True)
thread.start()
try:
    with tempfile.TemporaryDirectory() as folder:
        dest = Path(folder, "rows.jsonl")
        env = dict(os.environ, HOME=folder, XDG_RUNTIME_DIR=folder,
                   DBUS_SYSTEM_BUS_ADDRESS=os.environ["DBUS_SESSION_BUS_ADDRESS"])
        subprocess.run([sys.argv[1], "measure", "--seconds", "3", "--interval-ms", "250",
                       "--output", str(dest)], env=env, check=True, timeout=9, stdout=subprocess.PIPE)
        rows = [json.loads(x) for x in dest.read_text().splitlines()]
        changes = [e for r in rows for e in r["events"] if e["kind"] == "energy_changed"]
        assert [e["message"].split()[-1] for e in changes] == ["power-saver", "balanced", "performance"], changes
        assert [e["value"] for e in changes] == ["power-saver", "balanced", "performance"]
        assert all(e["owner"] == bus.get_unique_name() for e in changes)
        assert rows[-1]["profile"] == "performance"
        assert rows[-1]["energy"]["tuned"] == "xmg-leistung"
        assert rows[-1]["energy"]["holds"] == []
        assert 3 <= ppd.reads <= 8, ppd.reads
        subprocess.run([sys.argv[1], "replay", str(dest)], env=env, check=True, timeout=4, stdout=subprocess.PIPE)
        ppd.active = "unknown"
        other = Path(folder, "parent.jsonl")
        subprocess.run([sys.argv[1], "measure", "--seconds", "2", "--interval-ms", "500",
                        "--output", str(other)], env=env, check=True, timeout=6, stdout=subprocess.PIPE)
        row = json.loads(other.read_text().splitlines()[-1])
        assert row["energy"]["active"] == "unknown"
        assert row["energy"]["tuned"] == "throughput-performance"
        assert row["energy"]["verification"] == "partial"
        assert "expected_tuned" not in row["energy"]
finally:
    loop.quit()
    thread.join(timeout=2)
