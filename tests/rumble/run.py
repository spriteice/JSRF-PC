"""Check XID output reports and sustained SDL motor commands.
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

with tempfile.TemporaryDirectory(prefix="rumble-") as directory:
    hook_exe = str(pathlib.Path(directory) / "hook")
    hold_exe = str(pathlib.Path(directory) / "hold")
    subprocess.run(cc + ["-O2", "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                    "-I", "port", "-I", "src", "-I", "src/input",
                    "src/platform/recomp_log.c", "src/usb/usb_gamepad.c", "src/platform/switches.c", "tests/rumble/test_hook.c",
                    "-pthread", "-o", hook_exe], cwd=root, check=True)
    subprocess.run(cc + ["-O2", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-I", "src/input",
                    "src/input/rumble_hold.c", "tests/rumble/test_hold.c",
                    "-o", hold_exe], cwd=root, check=True)
    for name, exe in (("hook", hook_exe), ("hold", hold_exe)):
        run = subprocess.run([exe], capture_output=True, text=True, timeout=60)
        print(run.stdout + run.stderr, end="")
        if run.returncode != 0:
            sys.exit(f"rumble {name}: exit {run.returncode}")
print("rumble: both pass")
