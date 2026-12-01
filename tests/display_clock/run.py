"""Frame pacing in step with the display's refreshes as the kernel counts
them, without a display.

src/nv2a_gl/nv2a_display_clock.c as it is, with the kernel's side of it
(open, ioctl, close and the clock) played by test_main.c: cards, the displays
on them and when they refresh. With it, frame_pace's step that paces by it,
src/nv2a_gl/nv2a_pace_lock.c as it is, given the presenter's lock as
pres_lock would. A game hands over 60 frames a second to a compositor that
shows the newest finished one at each refresh; each case says how many
refreshes the frames stayed on screen. And the
next refresh after a time, which the input latency log asks for.

Linux, with the kernel's headers (linux-libc-dev); requires GCC on PATH.
CC, when set, is the compiler instead of gcc.
Runs on: Linux
Runs alone: timing
"""
import os
import pathlib
import shlex
import subprocess
import sys
import tempfile

if not sys.platform.startswith("linux"):
    print("display_clock: skipped, Linux only")
    sys.exit(77)   # skipped (tests/run_all.py)

root = pathlib.Path(__file__).resolve().parents[2]
cc = shlex.split(os.environ.get("CC", "gcc"))

with tempfile.TemporaryDirectory(prefix="display-clock-") as directory:
    exe = str(pathlib.Path(directory) / "test")
    subprocess.run(cc + ["-O2", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-DNV2A_GL_USE_SDL=1",
                    "-pthread", "-I", str(root / "src/nv2a_gl"), "-I", str(root / "src"),
                    "tests/display_clock/test_main.c", "src/nv2a_gl/nv2a_pace_lock.c",
                    "src/platform/switches.c", "src/platform/recomp_log.c",
                    "-o", exe, "-lm"],
                   cwd=root, check=True)
    env = {k: v for k, v in os.environ.items() if not k.startswith("RECOMP_PACE")}
    run = subprocess.run([exe], capture_output=True, text=True, timeout=120, env=env)
    print(run.stdout + run.stderr, end="")
    if run.returncode != 0:
        raise SystemExit(f"display_clock: exit {run.returncode}")
