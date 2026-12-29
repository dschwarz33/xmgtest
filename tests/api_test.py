"""Exercise ktc as a subprocess. No live system bus, Bluetooth scan or control writes."""
import csv
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

API_VERSION = 1
COMMAND_TIMEOUT_S = 12
# A failed delivery is an execution error, even if the command has already completed.
IO_ERROR = 1
USAGE_ERROR = 2
INSTANCE = "02:00:00:00:00:01"
SAMPLE_KEYS = {
    "time", "elapsed_ms", "profile", "cpu_c", "cpu_mhz", "cpu_boost", "cpu_epp",
    "gpu_c", "gpu_pct", "gpu_w", "gpu_mhz", "gpu_fan_pct", "gpu_thermal", "fans", "extra",
}


def validate_sample(sample):
    assert SAMPLE_KEYS <= sample.keys(), sample
    assert sample["time"].endswith("Z")
    assert isinstance(sample["elapsed_ms"], int) and sample["elapsed_ms"] >= 0
    assert sample["profile"] is None  # isolated D-Bus
    for key in ("cpu_c", "cpu_mhz", "gpu_c", "gpu_pct", "gpu_w", "gpu_mhz", "gpu_fan_pct"):
        assert sample[key] is None or type(sample[key]) in (int, float)
    for key in ("cpu_boost", "gpu_thermal"):
        assert sample[key] is None or isinstance(sample[key], bool)
    assert isinstance(sample["fans"], dict)
    assert isinstance(sample["extra"], dict)


def exercise(binary, root):
    # A dead, private address prevents requests from reaching BlueZ or power-profiles.
    address = "unix:path=" + str(root / "no-bus")
    env = dict(os.environ, DBUS_SYSTEM_BUS_ADDRESS=address, DBUS_SESSION_BUS_ADDRESS=address,
               XDG_RUNTIME_DIR=str(root), XDG_CONFIG_HOME=str(root / "config"), HOME=str(root))
    env.pop("DISPLAY", None)
    env.pop("WAYLAND_DISPLAY", None)

    def run(*args, ok=True, code=None):
        proc = subprocess.run([binary, *args], cwd=root, env=env, stdin=subprocess.DEVNULL,
                              capture_output=True, text=True, timeout=COMMAND_TIMEOUT_S)
        assert proc.returncode in (0, 1, USAGE_ERROR), (args, proc.returncode, proc.stderr)
        assert len(proc.stdout.splitlines()) == 1, (args, proc.stdout, proc.stderr)
        data = json.loads(proc.stdout)
        command = args[0] if args else "help"
        if command == "--require-version" and ok:
            command = args[3]
        assert data["command"] == command, data
        assert data["api"] == API_VERSION
        assert re.fullmatch(r"\d+\.\d+\.\d+", data["version"])
        assert type(data["message"]) is str and data["message"]
        assert data["ok"] is ok and (proc.returncode == 0) == ok, (args, data)
        if code is not None:
            assert proc.returncode == code, (args, data)
        return data

    def reject_output(*args, request=None):
        # A buffered write may appear to succeed and fail only at flush.
        with open("/dev/full", "wb") as full:
            proc = subprocess.run([binary, *args], cwd=root, env=env, input=request,
                                  stdout=full, stderr=subprocess.PIPE, timeout=COMMAND_TIMEOUT_S)
        assert proc.returncode == IO_ERROR, (args, proc.returncode, proc.stderr)

    metadata = run("--version")
    assert metadata["message"] == metadata["version"]
    reject_output("--version")
    reject_output("console", "help")
    reject_output("console", "shell", request=b"help\nexit\n")
    assert run("--require-version", str(API_VERSION), metadata["version"], "oasis", "saved")["saved"] is False
    # Use a harmless local write target to verify mismatched requests never dispatch.
    for api, version in (("0", metadata["version"]), (str(API_VERSION), "0.0.0")):
        run("--require-version", api, version, "autostart", "on", "--apply", ok=False, code=USAGE_ERROR)
        assert not list((root / "config").rglob("*.desktop"))
    run("--require-version", str(API_VERSION), metadata["version"], ok=False, code=USAGE_ERROR)
    assert run()["message"] == run("--help")["message"]
    for args in (("bogus",), ("status", "extra"), ("--version", "--bad")):
        assert run(*args, ok=False, code=USAGE_ERROR)["reason"] == "usage"

    info = run("status")
    validate_sample(info["sample"])
    assert info["sample"]["elapsed_ms"] == 0
    for cooling in (info["cooling"], run("fans", "status")):
        assert cooling["ok"] and cooling["manual_pwm"] == (cooling["control"]["mode"] == "program")
        assert type(cooling["can_control"]) is bool
        assert cooling["readable"] is bool(cooling["rpm"])
        assert isinstance(cooling["choices"], list)
        driver = cooling["driver"]
        assert type(driver["read_only"]) is bool and isinstance(driver["active"], bool)
        assert driver["status"] and isinstance(driver["notebook_rpm"], dict)
        assert set(driver["notebook_rpm"]) <= {"fan1", "fan2"}
    run("profile", "status", ok=False)
    # No valid --apply arguments. Exercise opt-in checks even if the builder has a real fan.
    for args in (("fans", "set", "cool", "--from", "balanced"),
                 ("fans", "set", "manual", "--force"),
                 ("fans", "test"), ("fans", "run", "--seconds", "5"),
                 ("fans", "run", "--seconds", "0", "--apply"),
                 ("fans", "run", "--seconds", "3601", "--apply"),
                 ("profile", "set", "performance"),
                 ("profile", "set", "invalid", "--dry-run"),
                 ("oasis", "scan", "0"),
                 ("oasis", "set", INSTANCE, "70", "80"),
                 ("oasis", "set", INSTANCE, "70", "101", "--dry-run"),
                 ("oasis", "set", "invalid", "70", "80", "--dry-run")):
        run(*args, ok=False)
    assert run("oasis", "saved")["saved"] is False
    run("oasis", "status", INSTANCE, ok=False)
    run("oasis", "set", INSTANCE, "70", "80", "--apply", ok=False)
    run("oasis", "forget", "saved", ok=False)
    run("oasis", "remember", "invalid", "--apply", ok=False)
    assert not run("oasis", "saved")["saved"]
    preview = run("oasis", "set", INSTANCE, "70", "80", "--dry-run")
    assert preview["dry_run"] and preview["write_accepted"] is False
    assert INSTANCE not in json.dumps(preview) and "address" not in preview and len(preview["frames"]) == 3

    for flags in (("--seconds", "0"), ("--seconds", "-1"), ("--seconds", "3601"),
                  ("--seconds", "bad"), ("--seconds", "9999999999999"),
                  ("--interval-ms", "199"), ("--interval-ms", "5001"),
                  ("--seconds", "1", "--interval-ms", "2000"),
                  ("--seconds", "1", "--interval-ms", "700"),
                  ("--seconds", "1", "--seconds", "2"),
                  ("--poe2", "--poe2"), ("--output", "no.txt"), ("--output",),
                  ("--nonexistent", "bad")):
        rejected = run("measure", *flags, ok=False, code=USAGE_ERROR)
        assert rejected["reason"] == "usage" and "file" not in rejected
    assert not (root / "no.txt").exists()

    for args in (("--poe2",), ("--output", "missing-game"),
                 ("--poe2", "--on-stutter", "--output", "duplicate"), ("--poe2", "--service")):
        rejected = run("watch", "--on-stutter", *args, ok=False)
        assert "folder" not in rejected and "Sitzungsbus" not in rejected["message"]
    assert not (root / "missing-game").exists() and not (root / "duplicate").exists()

    for suffix, interval in (("csv", 500), ("jsonl", 200)):
        destination = root / ("Aufnahme 1." + suffix)
        out = run("measure", "--seconds", "1", "--interval-ms", str(interval),
                  "--output", destination.name, "--poe2")
        assert out["file"] == str(destination)
        assert out["gameplay"]["valid_intervals"] == 0 and out["gameplay"]["incidents"] is None
        if suffix == "jsonl":
            assert run("replay", destination.name)["gameplay"] == out["gameplay"]
            reject_output("replay", destination.name)
        assert not out["interrupted"]
        assert out["samples"] > 0 and out["samples"] + out["missed"] == 1000 // interval
        assert out["last"]["elapsed_ms"] == out["elapsed_ms"]
        assert "cpu_below_1ghz_samples" in out["summary"]
        assert "gpu_thermal_samples" in out["summary"]
        assert destination.stat().st_mode & 0o077 == 0
        validate_sample(out["last"])
        with destination.open(encoding="utf-8-sig", newline="") as stream:
            if suffix == "csv":
                rows = list(csv.DictReader(stream, delimiter=";"))
                assert SAMPLE_KEYS <= rows[0].keys()
                assert all(None not in row and row["profile"] == "" for row in rows)
                assert all(isinstance(json.loads(row["fans"]), dict) for row in rows)
            else:
                rows = [json.loads(line) for line in stream]
                assert rows[-1] == out["last"]
                for row in rows:
                    validate_sample(row)
        assert len(rows) == out["samples"]
        elapsed = [int(row["elapsed_ms"]) for row in rows]
        assert elapsed == sorted(set(elapsed))
        old = destination.read_bytes()
        run("measure", "--seconds", "1", "--output", destination.name, ok=False)
        assert destination.read_bytes() == old
    assert not list(root.glob(".ktc-*"))


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit("api_test.py PATH_TO_KTC")
    with tempfile.TemporaryDirectory(prefix="ktc-test-") as tmp:
        exercise(Path(sys.argv[1]).resolve(strict=True), Path(tmp))
