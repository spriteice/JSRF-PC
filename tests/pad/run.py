"""Exercise controls, scripts and playback on the guest's XPP state.
Requires GCC on PATH, including MinGW on Windows, and POSIX threads there
(winpthreads).
CC, when set, is the compiler instead of gcc.
Runs alone: timing
"""
import os
import pathlib
import shlex
import subprocess
import sys
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
cc = shlex.split(os.environ.get("CC", "gcc"))

with tempfile.TemporaryDirectory(prefix="pad-") as directory:
    exe = str(pathlib.Path(directory) / "pad")
    subprocess.run(cc + ["-O2", "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                    "-I", "port", "-I", "src", "-I", "src/input",
                    "src/platform/recomp_log.c", "port/pad.c", "src/platform/switches.c", "tests/pad/test_main.c",
                    "-pthread", "-o", exe], cwd=root, check=True)
    run = subprocess.run([exe], capture_output=True, text=True, timeout=60)
    print(run.stdout + run.stderr, end="")
    if run.returncode != 0 or "pad: all cases pass" not in run.stdout:
        sys.exit(f"pad: exit {run.returncode}")
