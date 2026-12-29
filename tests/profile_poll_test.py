"""A delayed PowerProfiles service on a private bus must not stop sampling."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading
import time

try:
    import dbus
    import dbus.service
    from dbus.mainloop.glib import DBusGMainLoop
    from gi.repository import GLib
except ImportError:
    sys.exit(77)

if sys.argv[-1] != "--private-bus":
    if not shutil.which("dbus-run-session"):
        sys.exit(77)
    if subprocess.call(["dbus-run-session", "--", "true"]) != 0:
        sys.exit(77)
    sys.exit(subprocess.call(["dbus-run-session", "--", sys.executable, "-B",
                              __file__, *sys.argv[1:], "--private-bus"]))

DBusGMainLoop(set_as_default=True)
bus = dbus.SessionBus()
service = "org.freedesktop.UPower.PowerProfiles"
name = dbus.service.BusName(service, bus=bus, do_not_queue=True)
delay_seconds = 1.2


class SimulatedProfile(dbus.service.Object):
    queries = 0
    pause_us = 0
    resume_us = 0
    active = None
    calls = []
    invalid_query = None
    foreign = False
    delayed_set = False
    queued = None

    @dbus.service.method("org.freedesktop.DBus.Properties", in_signature="s", out_signature="a{sv}")
    def GetAll(self, interface):
        assert interface == service
        if self.active is None:
            raise dbus.exceptions.DBusException("GetAll unavailable")
        options = [{"Profile": dbus.String(p)} for p in ["balanced", "performance", "power-saver"]]
        holds = [{"Profile": "power-saver", "Reason": "other", "ApplicationId":"external"}] if self.foreign else []
        return {"ActiveProfile": self.active,
                "ActiveProfileHolds": dbus.Array(holds, signature="a{sv}"),
                "Profiles": dbus.Array(options, signature="a{sv}")}

    @dbus.service.method("org.freedesktop.DBus.Properties", in_signature="ss", out_signature="v")
    def Get(self, interface, key):
        assert interface == service and key == "ActiveProfile"
        if self.active is not None:
            self.calls.append("read")
            current = self.active
            if self.queued:
                self.active, self.queued = self.queued, None
            return dbus.String(current, variant_level=1)
        self.queries += 1
        if self.queries == self.invalid_query:
            return dbus.String("invalid", variant_level=1)
        if self.queries == 2:
            self.pause_us = time.monotonic_ns() // 1000
            time.sleep(delay_seconds)
            self.resume_us = time.monotonic_ns() // 1000
        return dbus.String("balanced" if self.queries == 1 else "performance", variant_level=1)

    @dbus.service.method("org.freedesktop.DBus.Properties", in_signature="ssv", out_signature="")
    def Set(self, interface, key, value):
        assert interface == service and key == "ActiveProfile"
        self.calls.append("write " + str(value))
        if self.delayed_set:
            self.queued = str(value)
        else:
            self.active = str(value)


def verify_changes(env):
    def change(args, expected, calls):
        server.calls.clear()
        result = subprocess.run([sys.argv[1], "profile", "set", *args, "--apply"], env=env,
                                capture_output=True, timeout=6)
        reply = json.loads(result.stdout)
        assert reply["ok"] is expected and (result.returncode == 0) == expected, reply
        assert server.calls == calls, (server.calls, reply)
        return reply

    server.active = "balanced"
    change(["performance", "--from", "invalid"], False, [])
    conflict = change(["performance", "--from", "power-saver"], False, ["read"])
    assert not conflict["changed"] and conflict["profile"] == "balanced"
    server.foreign = True
    held = change(["performance", "--from", "balanced"], False, ["read"])
    assert not held["changed"] and held["request"]["status"] == "failed"
    server.foreign = False
    request_id = "a78896fe-f4fb-4a62-b762-a05087b45f77"
    change(["performance", "--from", "balanced", "--owner", ":1.12345", "--request", request_id], False, [])
    success = change(["performance", "--from", "balanced"], True, ["read", "write performance", "read"])
    assert success["changed"] and success["profile"] == "performance"
    command = success["request"]
    assert command["status"] == "confirmed" and command["owner"] == bus.get_unique_name()
    assert command["mono_us"] <= command["before"]["mono_us"] <= command["reply_us"]
    assert command["before"]["energy"]["active"] == "balanced"
    change(["performance", "--from", "performance"], True, ["read"])
    change(["balanced"], True, ["read", "write balanced", "read"])
    server.delayed_set = True
    pinned = change(["performance", "--from", "balanced", "--owner", bus.get_unique_name(),
                     "--request", request_id], True, ["read", "write performance", "read", "read"])
    assert pinned["request"]["id"] == request_id and pinned["after"]["energy"]["active"] == "performance"
    server.delayed_set = False
    server.active = "invalid"
    change(["performance"], False, ["read"])
    server.active = None


server = SimulatedProfile(name, "/org/freedesktop/UPower/PowerProfiles")
loop = GLib.MainLoop()
thread = threading.Thread(target=loop.run, daemon=True)
thread.start()
try:
    with tempfile.TemporaryDirectory() as folder:
        env = dict(os.environ, HOME=folder, XDG_RUNTIME_DIR=folder,
                   DBUS_SYSTEM_BUS_ADDRESS=os.environ["DBUS_SESSION_BUS_ADDRESS"])
        verify_changes(env)
        if "--commands-only" in sys.argv:
            sys.exit(0)
        # Date a blocking query before the service receives it, even when the
        # response is delayed. A timestamp taken on return loses this interval.
        server.queries = 1
        status = subprocess.run([sys.argv[1], "status"], env=env, check=True,
                                capture_output=True, timeout=6)
        row = json.loads(status.stdout)["sample"]
        meta = row["quality"]["profile"]
        assert row["profile"] == "performance" and meta["state"] == "valid"
        assert 0 < meta["mono_us"] <= server.pause_us < server.resume_us <= row["mono_us"], meta
        assert meta["age_ms"] == (row["mono_us"] - meta["mono_us"]) // 1000
        server.queries = server.pause_us = server.resume_us = 0
        path = Path(folder) / "delay.jsonl"
        result = subprocess.run([sys.argv[1], "measure", "--seconds", "13", "--interval-ms", "250",
                                 "--output", str(path)], env=env, check=True, capture_output=True, timeout=22)
        reply = json.loads(result.stdout)
        assert reply["api"] == 1 and reply["ok"] and reply["command"] == "measure"
        rows = [json.loads(line) for line in path.read_bytes().splitlines()]
        assert len(rows) == reply["samples"] and len(rows) + reply["missed"] == 52
        assert server.queries == 2 and rows[-1]["profile"] == "performance"
        during = [r for r in rows if server.pause_us < r["begin_us"] < server.resume_us]
        assert len(during) >= 2, "No progress during delayed D-Bus response"
        assert all(r["profile"] == "balanced" for r in during)
        stamps = [r["quality"]["profile"]["mono_us"] for r in during]
        assert len(set(stamps)) == 1 and stamps[0] < server.pause_us
        assert rows[-1]["quality"]["profile"]["mono_us"] > stamps[0]
        # Two successful refreshes, one invalid reply and recovery.
        server.invalid_query = server.queries + 3
        subprocess.run([sys.argv[2]], env=env, check=True, timeout=8)
        assert server.queries == server.invalid_query + 1
        print("samples", len(rows), "missed", reply["missed"], "during delay", len(during))
finally:
    loop.quit()
    thread.join(timeout=2)
