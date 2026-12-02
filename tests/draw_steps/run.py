"""The draw's steps, as do_draw_body takes them, one by one.

src/nv2a_gl/nv2a_draw.c whole (test_main.c includes it), with nv2a_gl.c and
the renderer's other units beside it and no surface, so it never starts and
no GL call is made. Its GL and the rest of the engine are left out and their
names left unresolved: anything that reached one would crash, and the test
would fail. The device is a stand-in in test_main.c, which logs what it is
handed. Each step must do with the state the title's methods leave what the
draw did before it was cut into steps: the indices, the vertex count after
quads, the layout of what the program reads, the order the vertices are
gathered in, the window clip, widescreen's decisions, and the draw call.

Linux, with the EGL and GL headers (libegl-dev, libgl-dev); requires GCC on
PATH.
CC, when set, is the compiler instead of gcc.
Runs on: Linux
"""
import os
import pathlib
import shlex
import subprocess
import sys
import tempfile

if not sys.platform.startswith("linux"):
    print("draw_steps: skipped, Linux only")
    sys.exit(77)   # skipped (tests/run_all.py)

root = pathlib.Path(__file__).resolve().parents[2]
cc = shlex.split(os.environ.get("CC", "gcc"))
here = root / "tests/draw_steps"
# The renderer's units, but nv2a_draw.c, which test_main.c includes: nv2a_gl.c
# and each file beside it that takes their shared header, nv2a_gl_units.h;
# and the units of their own the steps here reach: widescreen's maths, and
# the see-through fix with the uniform table it keeps a program's in.
units = sorted(p for p in (root / "src/nv2a_gl").glob("*.c")
               if p.name != "nv2a_draw.c"
               and '#include "nv2a_gl_units.h"' in p.read_text(encoding="utf-8"))
units += [root / "src/nv2a_gl" / name for name in ("nv2a_wide.c", "nv2a_seethru.c", "nv2a_uniforms.c")]

with tempfile.TemporaryDirectory(prefix="draw-steps-") as directory:
    exe = str(pathlib.Path(directory) / "steps")
    subprocess.run(cc + ["-O2", "-std=gnu11", "-w", "-no-pie", "-I", str(root / "src"),
                         "-I", str(root / "src/input"), "-I", str(root / "src/nv2a_gl"),
                         "-I", str(root / "src/d3d"), str(here / "test_main.c"), *map(str, units),
                         str(root / "src/platform/switches.c"), str(root / "src/platform/recomp_log.c"),
                         "-o", exe, "-pthread", "-Wl,--unresolved-symbols=ignore-all", "-lm"], check=True)
    run = subprocess.run([exe], capture_output=True, text=True, timeout=120)
    print(run.stdout.strip())
    if run.returncode != 0:
        raise SystemExit(f"draw_steps: exit {run.returncode}\n{run.stderr}")
