"""A batch longer than 16384 indices kept whole, every way the title sends one.

src/nv2a_gl/nv2a_gl.c whole (test_main.c includes it), with the renderer's
units beside it and no surface, as tests/index_runs builds it: no GL call is
made, and the rest of the engine is left unresolved. A batch of 35580 indices, the longest seen (in the
Fortified Residential Zone), goes in as 16-bit and 32-bit index words one at
a time and in runs, as DRAW_ARRAYS ranges, and as inline vertices; each way
must keep all of it, in order. Up to upstream's 9d21bd8 the renderer kept the
first 16384 and dropped the rest, so rails, rafters, walkways and houses
were missing on Kibogaoka Hill and in the Fortified Residential Zone.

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
    print("big_batch: skipped, Linux only")
    sys.exit(77)   # skipped (tests/run_all.py)

root = pathlib.Path(__file__).resolve().parents[2]
cc = shlex.split(os.environ.get("CC", "gcc"))
here = root / "tests/big_batch"
# Link the production units once, including those compiled into the test itself.
included = {"nv2a_gl.c"}
sources = (here.parent / "renderer_sources.txt").read_text(encoding="utf-8").splitlines()
units = [root / "src/nv2a_gl" / name for name in sources if name not in included]

with tempfile.TemporaryDirectory(prefix="big-batch-") as directory:
    exe = str(pathlib.Path(directory) / "test")
    subprocess.run(cc + ["-O2", "-std=gnu11", "-w", "-no-pie", "-I", str(root / "src"), "-I", str(root / "src/input"), "-I", str(root / "src/nv2a_gl"),
                    "-I", str(root / "src/d3d"), str(here / "test_main.c"), *map(str, units), "-o", exe,
                    str(root / "src/platform/switches.c"), str(root / "src/platform/recomp_log.c"),
                    "-pthread",
                    "-Wl,--unresolved-symbols=ignore-all", "-lm"], check=True)
    run = subprocess.run([exe], capture_output=True, text=True, timeout=120)
print(run.stdout.strip())
if run.returncode != 0:
    raise SystemExit(f"big_batch: exit {run.returncode}\n{run.stderr}")
