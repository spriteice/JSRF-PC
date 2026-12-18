"""Exercise the production APU window, timer query and VP without an audio device.
Requires GCC on PATH, including MinGW on Windows. CC overrides gcc.
Runs alone: threads
"""
import os
import pathlib
import shlex
import subprocess
import sys
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
cc = shlex.split(os.environ.get("CC", "gcc"))

with tempfile.TemporaryDirectory(prefix="apu_registers-") as directory:
    exe = str(pathlib.Path(directory) / "test.exe")
    command = cc + ["-std=gnu11", "-O2", "-Isrc/apu", "-Isrc",
                    "tests/apu_registers/test_main.c", "src/platform/recomp_log.c", "src/apu/apu_core.c",
                    "src/apu/apu_output.c", "src/apu/apu_pacing.c", "src/apu/apu_mixer.c",
                    "src/apu/apu_vp.c", "src/apu/apu_dsp.c",
                    "src/apu/apu_channels.c", "src/apu/apu_gpfx.c", "src/platform/switches.c",
                    "-pthread", "-o", exe]
    if sys.platform != "win32":
        command += ["src/platform/win32_compat.c", "-lm", "-lpthread"]
    else:
        command += ["-lwinmm"]  # apu_core.c's waveOut output, as src/apu/CMakeLists.txt links it
    subprocess.run(command, cwd=root, check=True)
    for irq, hold in ((0, 0), (1, 0), (0, 1), (1, 1)):
        env = dict(os.environ, RECOMP_APU_STATS="1")
        for name, enabled in (("RECOMP_APU_SAMPLE_IRQ", irq), ("RECOMP_APU_SEQUENCER_HOLD", hold)):
            env.pop(name, None)
            if enabled:
                env[name] = "1"
        run = subprocess.run([exe, str(irq), str(hold)], env=env,
                             capture_output=True, text=True, timeout=60)
        if (run.returncode or run.stderr.count("sequencer write 0x2008 data 0x00000800") != 4
                or "sequencer write 0x200C data 0x00000000" not in run.stderr):
            sys.exit(f"apu_registers: {irq=} {hold=} exit {run.returncode}\n{run.stdout}{run.stderr}")
        print(f"{irq=} {hold=} {run.stdout.strip()}")
