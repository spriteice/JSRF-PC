"""A reference capture gives the game zeroed heap blocks, as the native port does.

The game reads some fields before writing them, so bytes left by a previous
allocation can change the run: a scatter effect's variant, which sets how many
numbers a loop draws from the player's random generator, and a new track car's
draw depth, read before its first draw writes it. Link port/heap_zero.c against
test guest memory and check the exact range cleared, including failed and
zero-size allocations. Each environment gets a fresh process because the
setting is read once.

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
here = root / "tests/capture_heap_zero"
cc = shlex.split(os.environ.get("CC", "gcc")) + ["-std=gnu11", "-O2"]
env = dict(os.environ)
env.pop("JSRF_PLAY_STRICT", None)
env.pop("JSRF_CAPTURE_DIR", None)

with tempfile.TemporaryDirectory(prefix="capture_heap_zero-") as directory:
    exe = pathlib.Path(directory) / "test.exe"
    subprocess.run(cc + ["-Iport", here / "test_main.c", "port/heap_zero.c", "-o", exe],
                   cwd=root, check=True)
    cases = [
        ("reference capture", dict(JSRF_PLAY_STRICT="1", JSRF_CAPTURE_DIR=directory), "on"),
        ("no strict playback", dict(JSRF_CAPTURE_DIR=directory), "off"),
        ("strict must be exactly 1", dict(JSRF_PLAY_STRICT="10", JSRF_CAPTURE_DIR=directory), "off"),
        ("no capture directory", dict(JSRF_PLAY_STRICT="1"), "off"),
        ("normal play", {}, "off"),
    ]
    ok = True
    for label, settings, expected in cases:
        run = subprocess.run([exe, expected], env=dict(env, **settings))
        print(f"{'FAIL' if run.returncode else 'ok  '}  {label}")
        if run.returncode:
            ok = False
    if not ok:
        sys.exit(1)
