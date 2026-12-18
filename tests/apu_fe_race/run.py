"""Run 20 independent title, VP and handler races against production MMIO.
Runs alone: threads
"""
import os
import pathlib
import re
import shlex
import subprocess
import sys
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
cc = shlex.split(os.environ.get("CC", "gcc"))
base = {k: v for k, v in os.environ.items() if not k.startswith("RECOMP_APU_")}

with tempfile.TemporaryDirectory(prefix="apu_fe_race-") as directory:
    exe = str(pathlib.Path(directory) / "test.exe")
    command = cc + ["-std=gnu11", "-O2", "-DNDEBUG", "-Isrc/apu", "-Isrc",
                    "tests/apu_fe_race/test_main.c", "src/platform/recomp_log.c",
                    "src/platform/switches.c", "src/apu/apu_core.c", "src/apu/apu_output.c",
                    "src/apu/apu_pacing.c", "src/apu/apu_mixer.c", "src/apu/apu_vp.c",
                    "src/apu/apu_dsp.c", "src/apu/apu_channels.c", "src/apu/apu_gpfx.c",
                    "-pthread", "-o", exe]
    command += ["-lwinmm"] if sys.platform == "win32" else ["src/platform/win32_compat.c", "-lm"]
    subprocess.run(command, cwd=root, check=True)

    def run(env, *args):
        result = subprocess.run([exe, *args], env=env, capture_output=True, text=True, timeout=30)
        if result.returncode:
            sys.exit(f"apu_fe_race: exit {result.returncode}\n{result.stdout}{result.stderr}")
        return result.stderr

    for i in range(20):
        log = run(dict(base, RECOMP_APU_STATS="1"))
        exits = re.findall(r"(reuse|out) v=5 gen=(\d+) frame=\d+ reports=1 reads=1", log)
        want = [("reuse" if n % 2 else "out", str(n)) for n in range(1, 65)]
        if (exits != want or "[CHECK]" in log or log.count("owner=80001234") != 32
                or log.count("req=73 ") != 64 or "start v=5 gen=2 req=73 " not in log
                or "off v=5 gen=2 req=73 " not in log):
            sys.exit(f"apu_fe_race repetition {i + 1}\n{log}")
    log = run(base, "inject")
    before, marker, after = log.partition("injected\n")
    if (not marker or "[CHECK]" in before or after.count("[CHECK]") != 1
            or "idle report for active voice 5 gen=1" not in after or "req=" in log):
        sys.exit(f"apu_fe_race handler diagnostic\n{log}")
print("apu_fe_race: 20/20 repetitions and active-at-read check passed")
