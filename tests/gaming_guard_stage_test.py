"""Nonprivileged rendering, policy mock and rollback tests. No real polkit calls."""
from pathlib import Path
import os
import shutil
import stat
import subprocess as sp
import sys
import tempfile

INSTALLER = Path(__file__).resolve().parents[1] / "tools" / "install-gaming-guard"
TEST_JS = r"""
const assert = require("node:assert/strict");
const fs = require("node:fs");
const vm = require("node:vm");
const os = require("node:os");
let rule, calls = 0;
const polkit = {
    addRule: (fn) => {rule = fn;},
    Result: {NO: "no", NOT_HANDLED: null},
    spawn(args) {
        ++calls;
        assert.equal(args[0], "/usr/libexec/ktc-scan-probe");
        assert.equal(args[1], String(process.getuid()));
        return "held-v1";
    }
};
vm.runInNewContext(fs.readFileSync(process.argv[1], "utf8"), {polkit});
const action = {id: "org.freedesktop.NetworkManager.wifi.scan"};
const account = {user: os.userInfo().username, local: true, active: true};
for (const diff of [{user: ""}, {local: false}, {active: false}])
    assert.equal(rule(action, {...account, ...diff}), null);
assert.equal(rule({id: "different"}, account), null);
assert.equal(calls, 0);
assert.equal(rule(action, account), "no");
assert.equal(calls, 1);
for (const value of ["", "held-v2", "held-v1 garbage", null]) {
    polkit.spawn = () => value;
    assert.equal(rule(action, account), null);
}
polkit.spawn = () => {throw Error();};
assert.equal(rule(action, account), null);
"""


def check(root, probe):
    dest = root / "stage"
    cmd = [sys.executable, "-I", str(INSTALLER), "--stage", str(dest)]
    setup = [*cmd, "--install", str(probe.parent)]
    remove = [*cmd, "--remove"]
    sp.run(setup, check=True, timeout=5)
    rule = dest / "usr/share/polkit-1/rules.d/35-ktc-gaming-scan.rules"
    config = dest / "usr/lib/tmpfiles.d/ktc-gaming-scan.conf"
    installed = dest / "usr/libexec/ktc-scan-probe"
    assert installed.read_bytes() == probe.read_bytes()
    assert stat.S_IMODE(installed.stat().st_mode) == 0o755
    assert rule.read_bytes().startswith(f"// ktc-scan-v1 {os.getuid()}\n".encode())
    assert f"u:{os.getuid()}:r--,u:polkitd:r--" in config.read_text()
    assert not any(b"@" in f.read_bytes() for f in (rule, config))
    assert sp.run(setup, timeout=5).returncode != 0
    node = shutil.which("node")
    if node:
        sp.run([node, "-e", TEST_JS, str(rule)], check=True, timeout=5)
    else:
        print("Node absent. JS policy mock omitted.")
    installed.write_bytes(b"modified")
    assert sp.run(remove, timeout=5).returncode != 0
    assert rule.exists() and installed.read_bytes() == b"modified"
    installed.write_bytes(probe.read_bytes())
    sp.run(remove, check=True, timeout=5)
    assert not any(p.is_file() for p in dest.rglob("*"))
    sp.run(remove, check=True, timeout=5)
    for remaining in ("manifest", "helper", "runtime"):
        with tempfile.TemporaryDirectory() as work:
            part = Path(work) / "stage"
            stage = [*cmd[:-1], str(part)]
            sp.run([*stage, "--install", str(probe.parent)], check=True, timeout=5)
            (part / rule.relative_to(dest)).unlink()
            if remaining != "runtime":
                (part / f"run/ktc-gaming-scan-{os.getuid()}").unlink()
            if remaining == "manifest":
                (part / installed.relative_to(dest)).unlink()
            sp.run([*stage, "--remove"], check=True, timeout=5)
            assert not any(p.is_file() for p in part.rglob("*"))


if __name__ == "__main__":
    if os.geteuid() == 0:
        sys.exit(77)
    with tempfile.TemporaryDirectory() as tmp:
        check(Path(tmp), Path(sys.argv[1]).resolve(strict=True))
