"""A reference capture's checkpoints with a picture, and of the state alone.

With a picture a checkpoint's pass must present exactly one, so a pass that
presents nothing, as most do while a stage loads, stops the capture. With
JSRF_CAPTURE_STATE_ONLY=1 any pass can be a checkpoint, and no picture is read
back. Both wait for the GPU before and after the pass, so that the snapshot is
of finished work, and both stop if it doesn't finish. The line a checkpoint
ends with is what the driver of the captures reads (port/capture.c).

Requires GCC on PATH, including MinGW on Windows.
CC, when set, is the compiler instead of gcc.
"""
import os
import pathlib
import shlex
import subprocess
import sys
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
here = root / "tests/capture_state"
cc = shlex.split(os.environ.get("CC", "gcc")) + ["-std=gnu11", "-O2"]
env = dict(os.environ)
env.pop("JSRF_CAPTURE_STATE_ONLY", None)

PICTURE = "[CAPTURE] tick 7: RGB24 frame captured"
STATE = "[CAPTURE] tick 7: state captured"
PRESENTS = "[CAPTURE] tick 7: expected one complete 640x480 present"
BEFORE = "[CAPTURE] tick 7: GPU did not finish earlier commands"
AFTER = "[CAPTURE] tick 7: GPU did not finish this pass"

with tempfile.TemporaryDirectory(prefix="capture_state-") as directory:
    exe = pathlib.Path(directory) / "test.exe"
    subprocess.run(cc + ["-Iport", here / "test_main.c", "port/capture.c", "-o", exe], cwd=root, check=True)
    only = dict(JSRF_CAPTURE_STATE_ONLY="1")
    # The label, the settings, the pass's presents, how many of the two waits for the GPU succeed, the line it ends
    # with, and the pictures read back.
    cases = [
        ("one present", {}, 1, 2, PICTURE, 1),
        ("no present", {}, 0, 2, PRESENTS, 0),
        ("two presents", {}, 2, 2, PRESENTS, 1),
        ("state only must be exactly 1", dict(JSRF_CAPTURE_STATE_ONLY="10"), 0, 2, PRESENTS, 0),
        ("state only, no present", only, 0, 2, STATE, 0),
        ("state only, one present", only, 1, 2, STATE, 0),
        ("state only, two presents", only, 2, 2, STATE, 0),
        ("the GPU busy before the pass", {}, 1, 0, BEFORE, 0),
        ("the GPU busy after the pass", {}, 1, 1, AFTER, 1),
        ("state only, the GPU busy before the pass", only, 1, 0, BEFORE, 0),
        ("state only, the GPU busy after the pass", only, 1, 1, AFTER, 0),
    ]
    ok = True
    for label, settings, presents, waits, line, pictures in cases:
        run = subprocess.run([exe, str(presents), str(waits)], env=dict(env, JSRF_CAPTURE_DIR=directory, **settings),
                             capture_output=True, text=True)
        captured = line in (PICTURE, STATE)
        good = (run.returncode == 0) == captured and run.stderr.splitlines() == [line]
        good = good and run.stdout.split() == ["picture"] * pictures
        print(f"{'ok  ' if good else 'FAIL'}  {label}")
        if not good:
            print(run.stdout + run.stderr)
            ok = False
    if not ok:
        sys.exit(1)
