"""Runs of index words handed over whole, against the same words one at a time.

The walk: src/kernel/nv2a_pb_scan.c as it is, over random commands
(test_walk.c), once with RECOMP_PB_SCAN, where it hands over each word on its
own, and once without, where it hands over runs of index words whole: the
executor must be handed the same words, with DMA_GET where it was, both ways.

The renderer: src/nv2a_gl/nv2a_gl.c whole (test_gl.c includes it), with its
units and no surface, so it never starts and no GL call is made. Its GL and
the rest of the engine are left out and their names left unresolved:
anything that reached one would crash, and the test would fail. A run through
nv2a_gl_indices must leave its state as the same words through
nv2a_gl_method do: every byte of it but the two batch buffers, and of those
the part in use, as nothing reads past it (at the batch limits the state is
over 20 MB, too much to copy whole for every run). It is built at the
renderer's own batch limits (MAX_INDICES, MAX_INLINE), where a list is filled
past 16384 to its end, and again with them set at build time (-D, which
nv2a_gl_units.h takes in place of its own) to the renderer's OLD_BATCH_MAX
(nv2a_diag.c), the 16384 they were before upstream's 9d21bd8, where the many
runs at random fill a list now and then. Both builds are of the files as
they are.

Linux, with the EGL and GL headers (libegl-dev, libgl-dev); requires GCC on
PATH.
CC, when set, is the compiler instead of gcc.
Runs on: Linux
Runs alone: timing
"""
import os
import pathlib
import re
import shlex
import subprocess
import sys
import tempfile

if not sys.platform.startswith("linux"):
    print("index_runs: skipped, Linux only")
    sys.exit(77)   # skipped (tests/run_all.py)

root = pathlib.Path(__file__).resolve().parents[2]
cc = shlex.split(os.environ.get("CC", "gcc"))
here = root / "tests/index_runs"
# Link the production units once, including those compiled into the test itself.
included = {"nv2a_gl.c"}
sources = (here.parent / "renderer_sources.txt").read_text(encoding="utf-8").splitlines()
units = [root / "src/nv2a_gl" / name for name in sources if name not in included]

with tempfile.TemporaryDirectory(prefix="index-runs-") as directory:
    tmp = pathlib.Path(directory)
    walk = str(tmp / "walk")
    subprocess.run(cc + ["-O2", "-std=c11", "-Wall", "-Wextra", "-Werror", "-pthread",
                    "-I", str(root / "src"), str(here / "test_walk.c"),
                    str(root / "src/kernel/nv2a_pb_scan.c"),
                    str(root / "src/platform/switches.c"),
                    str(root / "src/platform/recomp_log.c"), "-o", walk], check=True)
    logs = {}
    for name in ("scan", "whole"):
        env = {k: v for k, v in os.environ.items() if k not in ("RECOMP_PB_SCAN", "RECOMP_PB_NOCALL")}
        env["RECOMP_PB_EXEC"] = "1"
        if name == "scan":
            env["RECOMP_PB_SCAN"] = "1"
        log = tmp / (name + ".log")
        run = subprocess.run([walk, str(log), name], env=env, capture_output=True, text=True, timeout=120)
        if run.returncode != 0:
            raise SystemExit(f"index_runs walk ({name}): exit {run.returncode}\n{run.stdout}")
        print("index_runs walk,", run.stdout.strip())
        logs[name] = log.read_text().splitlines()
    for n, (a, b) in enumerate(zip(logs["scan"], logs["whole"])):
        if a != b:
            raise SystemExit(f"index_runs walk: line {n} differs: one at a time '{a}', whole '{b}'")
    if len(logs["scan"]) != len(logs["whole"]):
        raise SystemExit(f"index_runs walk: {len(logs['scan'])} lines one at a time, "
                         f"{len(logs['whole'])} whole")
    print("index_runs walk: the same", len(logs["scan"]), "lines of log both ways")

    # The old limits, which size the state the renderer and its units
    # share, set for the whole build: the header's #ifndef rounds take them
    # in place of its own.
    diag = (root / "src/nv2a_gl/nv2a_diag.c").read_text(encoding="utf-8")
    old = re.search(r"^#define OLD_BATCH_MAX\s+(\d+)u?\b", diag, flags=re.M)
    if not old:
        raise SystemExit("index_runs: nv2a_diag.c no longer defines OLD_BATCH_MAX")
    header = (root / "src/nv2a_gl/nv2a_gl_units.h").read_text(encoding="utf-8")
    for limit in ("MAX_INDICES", "MAX_INLINE"):
        if not re.search(rf"^#ifndef {limit}\n#define {limit}\b", header, flags=re.M):
            raise SystemExit(f"index_runs: nv2a_gl_units.h no longer lets a build set {limit}")
    limits = [f"-D{limit}={old.group(1)}u" for limit in ("MAX_INDICES", "MAX_INLINE")]
    # The renderer's own limits, then OLD_BATCH_MAX's.
    for name, first in (("the renderer's limits", []), ("OLD_BATCH_MAX", limits)):
        gl = str(tmp / "gl")
        subprocess.run(cc + ["-O2", "-std=gnu11", "-w", "-no-pie"] + first
                       + ["-I", str(root / "src"), "-I", str(root / "src/input"),
                          "-I", str(root / "src/nv2a_gl"),
                          "-I", str(root / "src/d3d"), str(here / "test_gl.c"),
                          *(str(p) for p in units),
                          str(root / "src/platform/recomp_log.c"), "-o", gl,
                          str(root / "src/platform/switches.c"), "-pthread",
                          "-Wl,--unresolved-symbols=ignore-all", "-lm"], check=True)
        run = subprocess.run([gl], capture_output=True, text=True, timeout=120)
        print(f"index_runs renderer, {name}:", run.stdout.strip())
        if run.returncode != 0:
            raise SystemExit(f"index_runs renderer, {name}: exit {run.returncode}\n{run.stderr}")
print("index_runs: all cases pass")
