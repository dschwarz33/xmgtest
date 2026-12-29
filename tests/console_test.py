"""Exercise the CLI and a real offscreen GUI on an isolated session bus."""
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading
import time

# Keep each failed request bounded even if an unintended dialog opens.
CALL_TIMEOUT_S = 7
# Allow for the initial board probe and the first complete telemetry row.
READY_TIMEOUT_S = 7
# Synchronization always uses reported state, never a fixed sample count.
POLL_S = 0.1
# Match the existing private-session tests when D-Bus is unavailable.
SKIP = 77
METRICS = ("cpu_c", "gpu_c", "cpu_mhz", "cpu_w", "gpu_w")

ktc, gui = map(os.path.abspath, sys.argv[1:3])
if sys.argv[3:] != ["--private"]:
    if not shutil.which("dbus-run-session"):
        sys.exit(SKIP)
    with tempfile.TemporaryDirectory() as folder:
        env = dict(os.environ, HOME=folder, XDG_RUNTIME_DIR=folder,
                   XDG_CONFIG_HOME=folder, XDG_CACHE_HOME=folder,
                   XDG_STATE_HOME=folder, XDG_DATA_HOME=folder,
                   DBUS_SYSTEM_BUS_ADDRESS="unix:path=" + folder + "/absent",
                   QT_QPA_PLATFORM="offscreen", NO_AT_BRIDGE="1")
        for key in ("DISPLAY", "WAYLAND_DISPLAY", "DBUS_SESSION_BUS_ADDRESS", "QT_LINUX_ACCESSIBILITY_ALWAYS_ON"):
            env.pop(key, None)
        launcher = ["dbus-run-session", "--"]
        if subprocess.call(launcher + ["true"], env=env, timeout=CALL_TIMEOUT_S):
            sys.exit(SKIP)
        run_test = [sys.executable, "-B", __file__, ktc, gui, "--private"]
        sys.exit(subprocess.call(launcher + run_test, env=env))

# Refuse an accidental direct launch targeting the desktop, even under python -O.
if (not __debug__ or not os.environ.get("DBUS_SESSION_BUS_ADDRESS")
        or os.environ.get("DBUS_SYSTEM_BUS_ADDRESS") != "unix:path=" + str(Path.home() / "absent")
        or os.environ.get("QT_QPA_PLATFORM") != "offscreen"):
    sys.exit("A private test session with assertions enabled is required")
version = json.loads(subprocess.check_output([ktc, "--version"], timeout=CALL_TIMEOUT_S))["version"]


def decode(line):
    data = json.loads(line)
    assert data["api"] == 1 and data["version"] == version and data["command"] == "console", data
    assert isinstance(data["ok"], bool)
    return data


def command(*args, ok=True):
    result = subprocess.run([ktc, "console", *args], text=True, capture_output=True,
                            stdin=subprocess.DEVNULL, timeout=CALL_TIMEOUT_S)
    assert result.returncode in (0, 1, 2), (args, result.stderr)
    assert len(result.stdout.splitlines()) == 1, (args, result.stderr)
    data = decode(result.stdout)
    assert (result.returncode == 0) is data["ok"], (args, data)
    if ok is not None:
        assert data["ok"] is ok, (args, data)
    return data


def await_status(predicate):
    end = time.monotonic() + READY_TIMEOUT_S
    while time.monotonic() < end:
        assert process.poll() is None, process.communicate(timeout=CALL_TIMEOUT_S)
        reply = command("status", ok=None)
        if reply["ok"] and predicate(reply):
            return reply
        time.sleep(POLL_S)
    raise AssertionError(reply)


def changed(token):
    # Keep the syntax valid while targeting another session or revision.
    assert isinstance(token, str) and token
    return ("1" if token[0] == "0" else "0") + token[1:]


def shell(session):
    marker = Path.home() / "unexpected-command"
    # An overlong line must be rejected as a unit. Its suffix must never turn
    # into another command when the parser resumes at a buffer boundary.
    lines = ["help", "status", "read", "touch " + str(marker),
             "read; touch " + str(marker), "x" * 65536 + "show oasis --apply", "status", "exit"]
    result = subprocess.run([ktc, "console", "shell"], text=True, capture_output=True,
                            input="\n".join(lines + ["show oasis --apply", ""]), timeout=CALL_TIMEOUT_S)
    assert result.returncode == 1 and not marker.exists(), result.stderr
    replies = list(map(decode, result.stdout.splitlines()))
    assert [r["ok"] for r in replies] == [True, True, True, False, False, False, True, True]
    assert replies[1]["session_id"] == replies[2]["sample"]["session_id"] == session
    assert replies[6]["app"]["page"] == "dashboard"
    assert command("status")["app"]["page"] == "dashboard"
    # End-of-file must process a final unterminated line exactly once.
    eof = subprocess.run([ktc, "console", "shell"], text=True, capture_output=True,
                         input="\nhelp\n\nread", timeout=CALL_TIMEOUT_S)
    assert eof.returncode == 0, eof.stderr
    first, last = map(decode, eof.stdout.splitlines())
    assert first["ok"] and last["sample"]["session_id"] == session


def record(initial):
    token = initial["token"]
    assert not initial["active"] and not initial["unsaved"] and initial["samples"] == 0
    command("record", "start", token, ok=False)
    command("record", "start", changed(token), "--apply", ok=False)
    command("record", "stop", token, "--apply", ok=False)
    assert command("status")["app"]["recording"] == initial

    # Both processes hold the same revision. Only one may own the transition,
    # regardless of whether the second request arrives before or after commit.
    barrier = threading.Barrier(2, timeout=CALL_TIMEOUT_S)

    def start():
        barrier.wait()
        return command("record", "start", token, "--apply", ok=None)

    with ThreadPoolExecutor(max_workers=2) as pool:
        futures = [pool.submit(start) for _ in range(2)]
        outcomes = [future.result() for future in futures]
    winners = [reply for reply in outcomes if reply["ok"]]
    assert len(winners) == 1, outcomes
    active = winners[0]["app"]["recording"]
    assert active["active"] and active["token"] != token
    current = active["token"]
    command("record", "start", current, "--apply", ok=False)
    command("record", "stop", token, "--apply", ok=False)
    command("record", "stop", current, ok=False)
    live = await_status(lambda d: d["app"]["recording"]["samples"] > 0)["app"]["recording"]
    assert live["active"] and live["unsaved"] and live["token"] == current

    result = command("record", "stop", current, "--apply")["app"]["recording"]
    assert not result["active"] and result["unsaved"] and result["samples"] >= live["samples"]
    assert result["token"] not in (token, current)
    command("record", "stop", current, "--apply", ok=False)
    command("record", "stop", result["token"], "--apply", ok=False)
    # Even a current token must not replace an unsaved recording.
    command("record", "start", result["token"], "--apply", ok=False)
    assert command("status")["app"]["recording"] == result
    return result


def trace_control(session):
    initial = command("trace")["trace"]
    assert not initial["active"] and initial["available"]
    key = initial["token"]
    for args in ((key, "1", "3", "0"), (key, "0", "3", "0", "--apply"),
                 (key, "8001", "0", "0", "--apply"), (key, "1", "301", "0", "--apply"),
                 (key, "1", "1", "121", "--apply"), (key, "+1", "1", "0", "--apply"),
                 (changed(key), "1", "3", "0", "--apply")):
        command("trace", "start", *args, ok=False)
    assert command("trace")["trace"] == initial
    barrier = threading.Barrier(2, timeout=CALL_TIMEOUT_S)

    def start():
        barrier.wait()
        # The lowest threshold cannot trigger on positive integer CPPC readings.
        return command("trace", "start", key, "1", "3", "0", "--apply", ok=None)

    with ThreadPoolExecutor(max_workers=2) as pool:
        results = list(pool.map(lambda _: start(), range(2)))
    winners = [r for r in results if r["ok"]]
    assert len(winners) == 1, results
    live = winners[0]["app"]["trace"]
    assert live["active"] and live["token"] != key and live["below_mhz"] == 1
    assert (live["before_s"], live["after_s"]) == (3, 0)
    command("mark", session, "3", "0", "--apply", ok=False)
    command("trace", "stop", key, "--apply", ok=False)
    command("trace", "stop", live["token"], ok=False)
    assert command("trace")["trace"] == live
    stopped = command("trace", "stop", live["token"], "--apply")["app"]["trace"]
    assert not stopped["active"] and stopped["token"] not in (live["token"], key)
    command("trace", "stop", live["token"], "--apply", ok=False)


def diagnostics(session):
    health = command("health")
    assert health["system"]["session_id"] == health["session_id"] == session
    assert health["seq"] == health["system"]["seq"] >= health["self"]["seq"]
    assert health["app"]["page"] == "dashboard"
    assert command("selftest")["checks"]["profile"] != "valid"
    assert "gpu_enforced_limit_w" in command("limits")["limits"]
    assert "fans" in command("cooling")["cooling"]
    runtime = command("self")["self"]
    assert runtime["buffers"]["history_rows"] > 0
    assert runtime["process"]["rss_mib"] > 0 and runtime["process"]["threads"] > 0
    assert runtime["delivery"]["last_cycle_us"] >= 0
    assert set(runtime["readers"]) == {"gpu", "board", "peripheral"}
    for reader in runtime["readers"].values():
        assert reader["requests"] == sum(reader[k] for k in (
            "completed", "timeouts", "cancelled", "protocol_errors", "io_errors", "start_errors", "pending"))
    for args in (("history", "0"), ("history", "301"), ("history", "1", "--apply"),
                 ("history", "-1"), ("history", "1", "--stream"), ("events", "01"), ("health", "--apply")):
        command(*args, ok=False)
    hist = command("history", "300")
    assert not hist["complete"] and not hist["covered_start"]
    rows = hist["samples"]
    assert len(rows) == hist["summary"]["samples"] >= 2
    assert rows[-1]["seq"] == hist["last_seq"] and rows[-1]["offset_ms"] == 0
    assert all(r["session_id"] == session and "journal" not in r and "age_ms" not in r for r in rows)
    assert all(a["seq"] < b["seq"] for a, b in zip(rows, rows[1:]))
    assert "samples" not in command("history", "30", "--summary")
    assert all(row["activity"] for row in command("events")["events"])
    assert command("events", "30")["session_id"] == session


# Help and input validation work offline. No command starts a second reader.
command()
general_help = json.loads(subprocess.check_output([ktc, "help"], timeout=CALL_TIMEOUT_S))["message"]
console_lines = [line.strip() for line in general_help.splitlines() if line.strip().startswith("console ")]
assert len(console_lines) == 2 and console_lines[1].startswith("console health|"), console_lines
assert r"\n" not in general_help

command("help")
for invalid in (("read",), ("status",), ("watch", "0"), ("watch", "-1"),
                ("watch", "2147483648"), ("watch", "3601"), ("watch", "+1"), ("watch", "01"),
                ("watch", "1", "--apply"), ("watch", "1", "--stream", "--stream"),
                ("shell", "--apply"), ("invalid",), ("help", "--apply")):
    command(*invalid, ok=False)

process = subprocess.Popen([gui], stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
try:
    state = await_status(lambda data: data.get("mode") == "gui" and data.get("session_id"))
    session = state["session_id"]
    oasis = state["app"]["oasis"]
    assert oasis["phase"] == "off" and not oasis["fresh"]
    assert oasis["flow_code"] is None and oasis["flow_ok"] is None and oasis["last_write"] is None
    sample = command("read")["sample"]
    assert sample["session_id"] == session and sample["seq"] >= 1
    assert sample["profile"] is None  # The system bus is deliberately unreachable.
    for metric in METRICS:
        assert sample[metric] is None or type(sample[metric]) in (int, float)
    assert isinstance(sample["fans"], dict)
    assert not {"journal", "events", "host", "network"}.intersection(sample)
    command("show", "oasis", ok=False)
    command("show", "bogus", "--apply", ok=False)
    command("show", "oasis", "--apply", "extra", ok=False)
    assert command("status")["app"]["page"] == state["app"]["page"]
    gaming = command("status")["app"]["gaming"]
    assert gaming["mode"] == "off" and not gaming["guard_ready"] and not gaming["probing"]
    assert not {"ssid", "bssid", "uuid", "gateway", "executable", "address"}.intersection(gaming)
    assert not command("status")["app"]["oasis"]["auto_connect"]
    pages = command("help")["pages"]
    assert len(set(pages)) == len(pages) and {"oasis", "dashboard", "performance", "network", "gaming", "benchmark",
                                              "processes", "update", "gamermode", "measurements"}.issubset(pages)
    for page in [p for p in pages if p != "dashboard"] + ["dashboard"]:
        assert command("show", page, "--apply")["app"]["page"] == page
        assert command("status")["app"]["page"] == page
        if page == "benchmark":
            assert not command("status")["app"]["benchmark_active"]
    shell(session)
    wrong = subprocess.run([ktc, "--require-version", "1", "0.19.0", "console", "shell"],
                           input="show oasis --apply\n", text=True, capture_output=True, timeout=CALL_TIMEOUT_S)
    assert wrong.returncode and not json.loads(wrong.stdout)["ok"]
    assert command("status")["app"]["page"] == "dashboard"
    trace_control(session)
    held = record(state["app"]["recording"])
    assert held["bytes"] > 0
    watch = command("watch", "2")
    summary = watch["summary"]
    assert summary["samples"] >= 2 and watch["gaps"] >= 0
    for metric in METRICS:
        limits = summary[metric]
        if limits is not None:
            assert 0 < limits["count"] <= summary["samples"]
            assert limits["min"] <= limits["mean"] <= limits["max"]
    assert isinstance(watch["complete"], bool)
    assert command("read")["sample"]["seq"] > sample["seq"]
    diagnostics(session)
    command("mark", changed(session), "1", "0", "--apply", ok=False)
    command("mark", session, "1", "0", ok=False)
    command("mark", session, "301", "0", "--apply", ok=False)
    command("mark", session, "1", "0", "--apply")
    command("mark", session, "1", "0", "--apply", ok=False)
    final = command("status")
    command("trace", "start", final["app"]["trace"]["token"], "1", "1", "0", "--apply", ok=False)
    assert not final["app"]["trace"]["available"]
    assert command("history", "30", "--summary")["ok"]
    assert command("status")["unsaved"]
    assert final["session_id"] == session and final["app"]["recording"] == held
    assert final["app"]["oasis"]["phase"] == "off"
    # End the sender only after the first row is on stdout. A reader must not
    # turn a lost session into a successful measurement, or block on a new one.
    import select
    with subprocess.Popen([ktc, "console", "watch", "15", "--stream"],
                          text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as reader:
        try:
            assert select.select([reader.stdout], [], [], CALL_TIMEOUT_S)[0]
            line = decode(reader.stdout.readline())
            assert line["sample"]["session_id"] == session
            process.terminate()
            lines, errors = reader.communicate(timeout=CALL_TIMEOUT_S)
            report = decode(lines.splitlines()[-1])
            assert reader.returncode == 1 and not report["ok"] and not report["complete"], errors
            assert report["session_id"] == session and report["summary"]["samples"] >= 1
        finally:
            if reader.poll() is None:
                reader.kill()
finally:
    if process.poll() is None:
        process.terminate()
    try:
        process.communicate(timeout=CALL_TIMEOUT_S)
    except subprocess.TimeoutExpired:
        process.kill()
        process.communicate(timeout=CALL_TIMEOUT_S)
        raise
command("read", ok=False)
