"""Private, unprivileged update worker. Only the embedded copy is run by Qt."""
import contextlib
import fcntl
import json
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request
import http.client

REPO = "https://github.com/dschwarz33/xmgtest.git"
PREFIX = "refs/heads/release/v"
VERSION = re.compile(r"(?:0|[1-9]\d{0,5})(?:\.(?:0|[1-9]\d{0,5})){2}", re.ASCII)
COMMIT = re.compile("[0-9a-f]{40}")
# Time budgets in seconds for Git metadata, source download and local compilation.
CHECK_SECONDS, DOWNLOAD_SECONDS, BUILD_SECONDS = 25, 180, 1800
# Keep the desktop responsive on systems with many logical processors.
BUILD_JOBS = 4
# Install only user-space components. The running GUI is replaced last.
FILES = ("share/icons/hicolor/scalable/apps/keytempcontrol.svg",
         "share/applications/xmg-thermik.desktop", "share/systemd/user/ktc-watch.service",
         "bin/ktc-hud", "bin/ktc", "bin/xmg-thermik")


class Failure(Exception):
    pass


def emit(step, **values):
    print(json.dumps(dict(step=step, **values)), flush=True)


def version(value):
    if not VERSION.fullmatch(value):
        raise Failure("invalid")
    return tuple(map(int, value.split(".")))


def latest(refs):
    releases = []
    for line in refs.splitlines():
        sha, sep, ref = line.partition("\t")
        tag = ref.removeprefix(PREFIX)
        if sep and ref.startswith(PREFIX) and COMMIT.fullmatch(sha) and VERSION.fullmatch(tag):
            releases.append((version(tag), tag, sha))
    if not releases:
        raise Failure("empty")
    return max(releases)[1:]


def environment():
    # Ignore credentials, URL rewriting, custom hooks and project/toolchain
    # overrides from a developer's shell. Use only the fixed public HTTPS origin.
    return dict(HOME=str(Path.home()), PATH="/usr/bin:/bin", LC_ALL="C.UTF-8",
                GIT_CONFIG_NOSYSTEM="1", GIT_CONFIG_GLOBAL="/dev/null",
                GIT_TERMINAL_PROMPT="0", GIT_ALLOW_PROTOCOL="https",
                GIT_CONFIG_COUNT="1", GIT_CONFIG_KEY_0="http.followRedirects",
                GIT_CONFIG_VALUE_0="false", GIT_CEILING_DIRECTORIES="/tmp")


def run(args, cwd, stage, timeout=CHECK_SECONDS, **extra):
    emit(stage)
    env = environment()
    env.update(extra)
    try:
        job = subprocess.Popen(args, cwd=cwd, env=env, stdin=subprocess.DEVNULL,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                               start_new_session=True)
    except FileNotFoundError as error:
        raise Failure("missing") from error
    # Read bounded chunks so a verbose compiler cannot fill memory. A single
    # deadline covers output, silent phases and all spawned build processes.
    expired = threading.Event()

    def stop():
        expired.set()
        try:
            os.killpg(job.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass

    timer = threading.Timer(timeout, stop)
    timer.start()
    data = bytearray()
    last = 0
    try:
        with job.stdout:
            while chunk := job.stdout.readline(8192):
                if len(data) < 1024 * 1024:
                    data.extend(chunk)
                elif stage == "checking":
                    raise Failure("invalid")
                if stage == "building" and time.monotonic() - last >= 0.5:
                    match = re.match(rb"\[(\d{1,6})/(\d{1,6})\]", chunk)
                    if match:
                        emit(stage, done=int(match[1]), total=int(match[2]))
                        last = time.monotonic()
        result = job.wait()
    finally:
        timer.cancel()
        timer.join()
        if job.poll() is None:
            stop()
            job.wait()
    if expired.is_set():
        raise Failure("timeout")
    if result:
        raise Failure(stage)
    return data.decode("utf-8", errors="replace")


def check(cwd):
    return latest(run(["git", "ls-remote", "--refs", REPO, PREFIX + "*"], cwd, "checking"))


# Bound the plain text release notes by source bytes, lines and read timeout.
NOTES_BYTES = 64 * 1024
NOTES_LINES = 40
NOTES_SECONDS = 7


def notes(source, tag, current):
    result = []
    active = False
    for line in source.splitlines():
        if line.startswith("## "):
            name = line[3:].strip()
            if not active and name != tag:
                continue
            if not VERSION.fullmatch(name) or not version(current) < version(name) <= version(tag):
                break
            active = True
        if active and line.strip():
            clean = "".join(c for c in line if c.isprintable()).replace("**", "").replace('`', '')
            result.append(clean[:400])
            if len(result) == NOTES_LINES:
                break
    return result


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *args, **kwargs):
        return None


def changelog(sha, tag, current):
    if not COMMIT.fullmatch(sha) or version(tag) <= version(current):
        return []
    url = f"https://raw.githubusercontent.com/dschwarz33/xmgtest/{sha}/CHANGELOG.md"
    try:
        # Never pass credentials or follow a redirect from the fixed endpoint.
        opener = urllib.request.build_opener(urllib.request.ProxyHandler({}), NoRedirect)
        with opener.open(url, timeout=NOTES_SECONDS) as response:
            return notes(response.read(NOTES_BYTES).decode("utf-8", "replace"), tag, current)
    except (OSError, ValueError, http.client.HTTPException):
        return []


def verify(binary, expected, cwd):
    try:
        reply = json.loads(run([str(binary), "--version"], cwd, "verifying"))
        if (reply.get("ok") is not True or reply.get("command") != "--version"
                or reply.get("api") != 1 or reply.get("version") != expected):
            raise Failure("mismatch")
    except (ValueError, AttributeError) as error:
        raise Failure("mismatch") from error


def prepare(work, prefix, current, tag, sha):
    if version(tag) <= version(current) or not COMMIT.fullmatch(sha):
        raise Failure("invalid")
    if check(work) != (tag, sha):
        raise Failure("changed")
    verify(prefix / "bin/ktc", current, work)
    run(["git", "init", "-q", "--template="], work, "download")
    run(["git", "fetch", "--no-tags", "--depth=1", REPO, PREFIX + tag],
        work, "download", DOWNLOAD_SECONDS)
    if run(["git", "rev-parse", "FETCH_HEAD"], work, "download").strip() != sha:
        raise Failure("changed")
    run(["git", "checkout", "--detach", "--quiet", sha], work, "download")
    metadata = (work / "CMakeLists.txt").read_text(encoding="utf-8")
    if not re.search(r"^project\(KeyTempControl VERSION " + re.escape(tag)
                     + r" LANGUAGES CXX\)$", metadata, re.MULTILINE):
        raise Failure("mismatch")
    build, stage = work / "build", work / "stage"
    run(["cmake", "-S", ".", "-B", str(build), "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
         "-DBUILD_TESTING=OFF", "-DKTC_HISTORY_DIR:PATH=", "-DCMAKE_INSTALL_PREFIX=" + str(prefix)],
        work, "configure", DOWNLOAD_SECONDS)
    run(["cmake", "--build", str(build), "--parallel", str(BUILD_JOBS),
         "--target", "KeyTempControl", "ktc-hud"], work, "building", BUILD_SECONDS)
    run(["cmake", "--install", str(build)], work, "staging", DESTDIR=str(stage))
    staged = stage / prefix.relative_to("/")
    verify(staged / "bin/ktc", tag, work)
    return staged


def install(staged, prefix, validate=None):
    # Prepare each replacement and hard-link the old inode on its own
    # filesystem before replacing any target. Running executables remain valid.
    pending, applied = [], []
    try:
        for name in FILES:
            source, dest = staged / name, prefix / name
            if (not source.is_file() or source.is_symlink() or source.stat().st_size == 0
                    or dest.is_symlink() or (dest.exists() and not dest.is_file())
                    or not dest.resolve().is_relative_to(prefix.resolve())):
                raise Failure("staging")
            dest.parent.mkdir(parents=True, exist_ok=True)
            folder = Path(tempfile.mkdtemp(prefix=".ktc-", dir=dest.parent))
            backup = folder / "old" if dest.exists() else None
            pending.append((folder, dest, backup))
            if backup:
                os.link(dest, backup)
            new = folder / "new"
            shutil.copyfile(source, new)
            new.chmod(0o755 if name.startswith("bin/") else 0o644)
        for folder, dest, backup in pending:
            os.replace(folder / "new", dest)
            applied.append((folder, dest, backup))
        if validate:
            validate()
    except BaseException:
        failed = False
        for folder, dest, backup in reversed(applied):
            try:
                if backup:
                    os.replace(backup, dest)
                else:
                    dest.unlink()
            except OSError:
                # Keep the original in its private backup on rollback failure.
                pending.remove((folder, dest, backup))
                failed = True
        if failed:
            raise Failure("rollback")
        raise
    finally:
        for folder, _, _ in pending:
            shutil.rmtree(folder, ignore_errors=True)


def cancel(_signal, _frame):
    raise Failure("cancelled")


def main(args):
    os.umask(0o077)
    signal.signal(signal.SIGTERM, cancel)
    if len(args) not in (2, 4):
        raise Failure("invalid")
    action, current = args[:2]
    version(current)
    with tempfile.TemporaryDirectory(prefix="xmg-update-", dir="/tmp") as folder:
        work = Path(folder)
        if action == "check" and len(args) == 2:
            tag, sha = check(work)
            emit("candidate", version=tag, commit=sha)
            for line in changelog(sha, tag, current):
                emit("note", text=line, commit=sha)
            return
        if action != "prepare" or len(args) != 4 or os.geteuid() == 0:
            raise Failure("invalid")
        tag, sha = args[2:]
        prefix = Path.home() / ".local"
        with contextlib.ExitStack() as cleanup:
            lock = os.open(prefix, os.O_DIRECTORY | os.O_RDONLY)
            cleanup.callback(os.close, lock)
            try:
                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except BlockingIOError as error:
                raise Failure("busy") from error
            staged = prepare(work, prefix, current, tag, sha)
            emit("ready")
            # EOF, shutdown without confirmation and cancellation leave every
            # installed file alone. Qt commits only after a normal safe stop.
            if sys.stdin.readline(32) != "install\n":
                return
            signal.signal(signal.SIGTERM, signal.SIG_IGN)
            verify(prefix / "bin/ktc", current, work)
            emit("installing")
            install(staged, prefix, lambda: verify(prefix / "bin/ktc", tag, work))
            emit("installed", version=tag)


if __name__ == "__main__":
    try:
        main(sys.argv[1:])
    except Failure as error:
        emit("failed", reason=str(error))
        sys.exit(1)
    except (OSError, ValueError):
        emit("failed", reason="io")
        sys.exit(1)
