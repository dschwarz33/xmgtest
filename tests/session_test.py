"""Isolated per-user D-Bus, runtime and export. No hardware writes."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

ktc, hud, gui = sys.argv[1:4]
if sys.argv[4:]!=["--private-bus"]:
    if not shutil.which("dbus-run-session"):
        sys.exit(77)
    result = subprocess.run(["dbus-run-session","--",sys.executable,"-B",__file__,ktc,hud,gui,"--private-bus"])
    if result.returncode and result.returncode != 77:
        # Do not hide a test failure if the isolated bus itself works.
        if subprocess.call(["dbus-run-session","--","true"]) != 0:
            sys.exit(77)
    sys.exit(result.returncode)

with tempfile.TemporaryDirectory() as folder:
    target = Path(folder)/"incident"
    state = Path(folder)/"state"
    env = dict(os.environ, XDG_RUNTIME_DIR=folder, XDG_STATE_HOME=str(state),
               DBUS_SYSTEM_BUS_ADDRESS="unix:path="+folder+"/absent", HOME=folder)
    env.update(QT_QPA_PLATFORM="offscreen", XDG_CONFIG_HOME=folder, XDG_DATA_HOME=folder)
    env.pop("DISPLAY", None)
    env.pop("WAYLAND_DISPLAY", None)
    def open_again(*args):
        subprocess.run([gui,*args], env=env, check=True, timeout=5)
    def command(*args, ok=True):
        p=subprocess.run([ktc,*args],text=True,capture_output=True,env=env,timeout=10)
        data=json.loads(p.stdout)
        assert (p.returncode==0)==ok and data["ok"]==ok, (args,data,p.stderr)
        return data
    def status():
        return subprocess.check_output([hud],text=True,env=env,timeout=5).strip()
    assert status()=="DIAGNOSE NICHT AKTUELL"
    command("mark","-1","0",ok=False)
    silent=command("watch","--poe2","--on-stutter","--seconds","1","--output",str(target))
    assert "folder" not in silent and not target.exists()
    assert silent["gameplay"]["valid_intervals"]==0 and silent["gameplay"]["incidents"] is None
    owner=subprocess.Popen([ktc,"watch","--hud","--output",str(target),"--seconds","15"],
        env=env,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True)
    try:
        for _ in range(50):
            if status()!="DIAGNOSE NICHT AKTUELL": break
            time.sleep(.1)
        assert status()!="DIAGNOSE NICHT AKTUELL"
        command("watch","--seconds","1",ok=False)
        time.sleep(1.2)
        command("mark","3","2")
        command("mark","0","0",ok=False)
        out,err=owner.communicate(timeout=12)
        answer=json.loads(out)
        assert owner.returncode==0 and answer["post_complete"], (answer,err)
        assert status()=="DIAGNOSE NICHT AKTUELL"
        assert (target.stat().st_mode & 0o077)==0
        assert {p.name for p in target.iterdir()}=={"samples.csv","samples.jsonl","events.jsonl","metadata.json"}
        result=command("replay",str(target))
        assert result["events"]["marker"]==1 and result["samples"]>=3
        events=list(map(json.loads,(target/"events.jsonl").read_text().splitlines()))
        marker=next(e for e in events if e["kind"]=="marker")
        meta=json.loads((target/"metadata.json").read_text())
        assert meta["first_us"]<marker["mono_us"] and meta["last_us"]>=marker["mono_us"]+2_000_000
        command("watch","--output",str(target),ok=False)
    finally:
        if owner.poll() is None:
            owner.terminate()
            owner.wait(timeout=5)

    command("watch","--service","--output",str(Path(folder)/"forbidden"),ok=False)
    command("session","status",ok=False)
    command("session","snapshot",ok=False)
    command("session","retry",ok=False)
    command("session","bogus",ok=False)
    # An occupied or unsafe HUD destination must not stop the session service.
    occupied=Path(folder)/"ktc-hud-v1"
    occupied.symlink_to(target/"metadata.json")
    process=subprocess.Popen([ktc,"watch","--service","--hud","--seconds","20"],
        env=env,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True)
    try:
        def wait_for(accept):
            limit=time.monotonic()+6
            info={}
            while time.monotonic()<limit:
                assert process.poll() is None, process.communicate()
                result=subprocess.run([ktc,"session","status"],capture_output=True,text=True,
                                      timeout=5,env=env)
                if result.returncode==0:
                    info=json.loads(result.stdout)["capabilities"]
                    if accept(info): return info
                time.sleep(.08)
            raise AssertionError(info)
        first=wait_for(lambda c:c["can_mark"])
        assert first["mode"]=="service" and first["ready"] and not first["hud"]
        assert first["hud_requested"] and first["hud_error"] and occupied.is_symlink()
        open_again("--autostart")  # A live service already owns this session.
        assert first["saved_count"]==0 and first["age_ms"]>=0 and first["host"]["kernel"]
        sample=command("session","snapshot")["sample"]
        assert sample["seq"]>=first["seq"] and sample["session_id"]==first["session_id"]
        assert sample["sources"].keys()==first["sources"].keys()
        assert command("console","health")["app"] is None
        assert command("console","history","300")["session_id"]==first["session_id"]
        assert command("console","events")["mode"]=="service"
        command("console","trace",ok=False)
        assert not (state/"ktc").exists(), "state directory created without a mark"
        command("session","retry",ok=False)
        command("watch","--service","--seconds","1",ok=False)
        command("mark","301","0",ok=False)
        command("mark","2","121",ok=False)
        command("mark","0","1")
        command("mark","0","0",ok=False)
        one=wait_for(lambda c:c["saved_count"]==1)
        first_folder=Path(one["last_folder"])
        assert first_folder.parent==state/"ktc"/"incidents" and one["post_complete"]
        assert first_folder.stat().st_mode & 0o077==0
        assert command("replay",str(first_folder))["events"]["marker"]==1
        # If the destination becomes unsafe, keep the incident for manual retry.
        first_folder.parent.chmod(0o755)
        command("mark","1","0")
        blocked=wait_for(lambda c:c["last_error"])
        assert not blocked["can_mark"] and not blocked["writing"] and blocked["can_retry"]
        old_incident=blocked["incident_id"]
        assert old_incident
        assert blocked["saved_count"]==1 and len(list(first_folder.parent.iterdir()))==1
        command("mark","1","0",ok=False)
        first_folder.parent.chmod(0o700)
        command("session","retry")
        two=wait_for(lambda c:c["saved_count"]==2)
        second_folder=Path(two["last_folder"])
        assert two["can_mark"] and not two["last_error"] and first_folder!=second_folder
        assert command("replay",str(second_folder))["events"]["marker"]==1
        assert len(list(first_folder.parent.iterdir()))==2
        def event_id(folder):
            events=(Path(folder)/"events.jsonl").read_text().splitlines()
            return next(e["incident_id"] for e in map(json.loads,events) if e["kind"]=="marker")
        assert event_id(second_folder)==old_incident
        # Reproduce an old retry button while another failed incident is held
        # by the same service. The API acts on the explicitly displayed ID.
        saved=two["saved_count"]
        if shutil.which("gdbus"):
            def retry(incident):
                return subprocess.check_output(["gdbus","call","--session","--dest","de.ktc.Diagnostics1",
                    "--object-path","/Telemetry","--method","de.ktc.Diagnostics1.RetryIncidentFor",
                    two["session_id"],incident],env=env,text=True,timeout=5).strip()
            first_folder.parent.chmod(0o755)
            command("mark","2","0")
            current=wait_for(lambda c:c["can_retry"])["incident_id"]
            assert current and current!=old_incident
            first_folder.parent.chmod(0o700)
            assert retry(old_incident)=="(false,)"
            waiting=command("session","status")["capabilities"]
            assert waiting["can_retry"] and waiting["incident_id"]==current
            assert waiting["saved_count"]==saved and len(list(first_folder.parent.iterdir()))==saved
            assert retry(current)=="(true,)"
            saved+=1
            published=wait_for(lambda c:c["saved_count"]==saved)
            assert event_id(published["last_folder"])==current
            assert command("replay",published["last_folder"])["events"]["marker"]==1
        command("mark","2","120")
        process.terminate()
        out,err=process.communicate(timeout=6)
        done=json.loads(out)
        assert process.returncode==0 and done["saved_count"]==saved+1 and not done["post_complete"],(done,err)
        assert command("replay",done["last_folder"])["host"]["post_complete"] is False
        assert occupied.is_symlink() and occupied.exists()
    finally:
        if process.poll() is None:
            process.terminate()
            process.wait(timeout=5)

    # Use the same private bus for a fresh, minimized application. Starting a
    # second copy must forward the view or leave the first instance untouched.
    assert command("autostart","on","--apply")["enabled"]
    process=subprocess.Popen([gui,"--autostart"],env=env,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True)
    try:
        initial=wait_for(lambda c:c["mode"]=="gui" and c["ready"])
        assert initial["can_mark"] and initial["bound_actions"] and not initial["pending"]
        open_again("--autostart")
        open_again()
        open_again("--curves")
        sample=command("session","snapshot")["sample"]
        assert sample["session_id"]==initial["session_id"]
        assert "present" not in sample
        assert process.poll() is None
    finally:
        if process.poll() is None:
            process.terminate()
            process.wait(timeout=5)
