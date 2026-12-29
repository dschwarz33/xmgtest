"""Isolate the launcher's XDG folder and verify the actual Exec line, without logging in."""
import fcntl
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ktc = Path(sys.argv[1]).resolve(strict=True)
gui = Path(sys.argv[2]).resolve(strict=True)
timeout_s = 6

with tempfile.TemporaryDirectory() as name:
    root = Path(name)
    env = dict(os.environ, HOME=name, XDG_CONFIG_HOME=name, XDG_RUNTIME_DIR=name)
    directory = root/"autostart"
    entry = directory/"xmg-thermik.desktop"

    def run(*args, ok=True, binary=ktc):
        process = subprocess.run([binary, "autostart", *args], env=env, text=True,
                                 capture_output=True, timeout=timeout_s)
        reply = json.loads(process.stdout)
        assert reply["api"] == 1 and reply["command"] == "autostart"
        assert reply["ok"] == ok == (process.returncode == 0), (reply, process.stderr)
        return reply.get("enabled")

    assert run("status") is False and run("off", "--apply") is False
    for args in [("on",), ("off",), ("on", "extra"), ("status", "--apply"), ("other", "--apply")]:
        run(*args, ok=False)
    assert not directory.exists()
    assert run("on", "--apply") is True and run("status") is True
    lines = entry.read_text().splitlines()
    assert [s for s in lines if s.startswith("Exec=")] == [f'Exec="{gui}" --autostart']
    assert entry.stat().st_mode & 0o077 == 0
    if shutil.which("desktop-file-validate"):
        subprocess.run(["desktop-file-validate", entry], check=True, timeout=timeout_s)

    initial = entry.stat()
    assert run("on", "--apply") is True
    assert initial.st_ino == entry.stat().st_ino and initial.st_mtime_ns == entry.stat().st_mtime_ns
    fd = os.open(directory, os.O_RDONLY | os.O_DIRECTORY)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX)
        run("off", "--apply", ok=False)
    finally:
        os.close(fd)
    assert run("status") is True
    assert run("off", "--apply") is False and not entry.exists()
    # Never replace an unrelated file or remove a target reached via symlink.
    foreign = b"[Desktop Entry]\nHidden=true\n"
    entry.write_bytes(foreign)
    for command in ("on", "off"):
        assert run(command, "--apply", ok=False) is None and entry.read_bytes() == foreign
    target = root/"other"
    entry.rename(target)
    entry.symlink_to(target)
    run("off", "--apply", ok=False)
    assert entry.is_symlink() and target.read_bytes() == foreign
    entry.unlink()
    os.mkfifo(entry)
    run("status", ok=False)
    entry.unlink()
    directory.rmdir()
    directory.symlink_to(root)
    run("on", "--apply", ok=False)
    directory.unlink()
    # The executable path must remain a single argument, even in a nonstandard prefix.
    for folder in ("Bin mit Leerzeichen", "Bin%f"):
        path = root/folder
        path.mkdir()
        binary = shutil.copy2(ktc, path)
        run("on", "--apply", binary=binary, ok=False)
        assert not entry.exists()
        image = shutil.copy2(gui, path)
        if "%" in folder:
            run("on", "--apply", binary=binary, ok=False)
            assert not entry.exists()
        else:
            assert run("on", "--apply", binary=binary) is True
            assert f'Exec="{image}" --autostart' in entry.read_text().splitlines()
            assert run("off", "--apply", binary=binary) is False
