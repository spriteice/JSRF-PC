"""Compile frame pacing's spin margin and its absolute sleep, and drive them
without the game.

Cut by text: from src/nv2a_gl/nv2a_pace.c and src/nv2a_gl/nv2a_gl_units.h,
unchanged. nv2a_pace.c doesn't link on its own: the renderer's header it
takes needs SDL's and GL's.

Takes pace_margin, pace_margin_learn and pace_sleep_until from
src/nv2a_gl/nv2a_pace.c, verbatim, with the pacing report's counters
(struct Nv2aPaceStats, nv2a_gl_units.h). Linux only, as they are. Requires
GCC on PATH.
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

root = pathlib.Path(__file__).resolve().parents[2]
cc = shlex.split(os.environ.get("CC", "gcc"))
units_h = (root / "src/nv2a_gl/nv2a_gl_units.h").read_text(encoding="utf-8")
pace_c = (root / "src/nv2a_gl/nv2a_pace.c").read_text(encoding="utf-8")

if not sys.platform.startswith("linux"):
    print("pace_spin: skipped (Linux only)")
    raise SystemExit(77)   # skipped (tests/run_all.py)

stats = units_h[units_h.index("struct Nv2aPaceStats {\n    uint64_t frames, late, restarts"):]
stats = stats[:stats.index("};") + len("};")]
if "\nstruct Nv2aPaceStats g_pace_st;\n" not in pace_c:
    raise SystemExit("pace_spin: nv2a_pace.c doesn't define g_pace_st")
stats += "\nstruct Nv2aPaceStats g_pace_st;"
spin = pace_c[pace_c.index("#if defined(__linux__)\n#include <errno.h>\n"):
              pace_c.index("void frame_pace(void)")]
source = ("""
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "platform/switches.h"
static double mono_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}
""" + stats + "\n" + spin + (root / "tests/pace_spin/test_main.c").read_text(encoding="utf-8"))

with tempfile.TemporaryDirectory(prefix="pace_spin-") as directory:
    exe = str(pathlib.Path(directory) / "test.exe")
    command = cc + ["-std=c11", "-Wall", "-Wextra", "-pthread", "-Isrc", "-x", "c", "-",
                    "src/platform/switches.c", "src/platform/recomp_log.c", "-o", exe]
    subprocess.run(command, cwd=root, input=source, text=True, check=True)
    for fixed in (None, "1200"):
        env = dict(os.environ)
        env.pop("RECOMP_PACE_SPIN_US", None)
        if fixed:
            env["RECOMP_PACE_SPIN_US"] = fixed
        run = subprocess.run([exe], capture_output=True, text=True, timeout=60, env=env)
        print(run.stdout + run.stderr, end="")
        if run.returncode != 0:
            raise SystemExit(f"pace_spin: exit {run.returncode}")
