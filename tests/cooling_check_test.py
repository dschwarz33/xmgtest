"""Exercise both CLI paths using controlled offline fixtures, without hardware."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile


def sample(day, temperature, index):
    stamp = 1_000_000 + index * 500_000
    loaded = 4 <= index < 14
    fields = dict(cpu_c=(temperature if loaded else 45), gpu_c=(57 if loaded else 40),
                  cpu_mhz=4000, cpu_w=45, gpu_w=90, ac_online=True, cpu_boost=True,
                  profile="balanced", cpu_epp="balance_power", fan_mode="mainboard",
                  fan_errno=0, throughput=200, ambient_c=20)
    fans = {"ktc_xmg fan1": 3000, "ktc_xmg fan2": 3200}
    units = dict(cpu_c="°C", gpu_c="°C", ambient_c="°C", cpu_mhz="MHz", cpu_w="W",
                 gpu_w="W", cpu_boost="bool", ac_online="bool", fan_errno="count",
                 cpu_epp="text", profile="text", fan_mode="text", throughput="items/s")
    units.update({"fans." + key: "rpm" for key in fans})
    quality = {k: dict(mono_us=stamp, source="fixture", state="valid", unit=u, age_ms=0)
               for k, u in units.items()}
    return dict(fields, fans=fans, extra={}, quality=quality, events=[], seq=index + 1,
                schema=1, segment=0, boot_id="fixture", session_id=str(day),
                begin_us=stamp, mono_us=stamp, elapsed_ms=500 * index,
                time=f"2026-01-01T00:00:{index / 2:06.3f}Z")


def exercise(executable, root):
    def call(*args, ok=True):
        proc = subprocess.run([executable, *args], capture_output=True, text=True,
                              cwd=root, timeout=10)
        data = json.loads(proc.stdout)
        assert data["api"] == 1 and data["command"] == args[0] and data["ok"] is ok, data
        assert proc.returncode == (0 if ok else 1)
        return data

    recipe = Path(__file__).resolve().parents[1] / "docs" / "benchmark-example.json"
    protocol = json.loads(recipe.read_text(encoding="utf-8"))
    protocol.update(mode="cooling", firmware="test", driver="test", kernel="test",
                    stationary_basis="fixture", max_half_drift_k=0.25, technical_tolerance_k=2)
    for day, level in enumerate([59, 60, 61, 67, 68, 69, 65, 66, 67]):
        protocol["block_id"] = str(day)
        (root / "protocol.json").write_text(json.dumps(protocol))
        (root / "samples.jsonl").write_text("".join(
            json.dumps(sample(day, level, i)) + "\n" for i in range(19)))
        result = call("benchmark", "samples.jsonl", "protocol.json")
        assert result["comparable"] and result["thermal_curve"]["verified"], result
        (root / f"{day}.json").write_text(json.dumps(result))

    clean = call("reference", "clean.json", "Clean", "0.json", "1.json", "2.json")
    old = call("reference", "old.json", "Before", "3.json", "4.json", "5.json")
    compare = ("compare", "--reference", "clean.json")
    recent = ("6.json", "7.json", "8.json")
    ordinary = call(*compare, *recent)
    check = call(*compare, "--degraded", "old.json", *recent)
    assert check["reference_id"] == clean["version_id"] and check["degraded_id"] == old["version_id"]
    assert check["cohen_d"] == ordinary["cohen_d"] == 6
    assert check["cooling_check"]["state"] == "warning"
    assert call(*compare, "--degraded", "old.json", "7.json")["cooling_check"]["state"] == "repeat"
    call(*compare, "--degraded", "old.json", ok=False)
    call(*compare, "--degraded", "0.json", *recent, ok=False)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        exercise(Path(sys.argv[1]).resolve(), Path(directory))
