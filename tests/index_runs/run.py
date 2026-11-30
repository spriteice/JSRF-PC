"""Runs of index words handed over whole, against the same words one at a time.

Cut by text: not a piece but all of src/nv2a_gl/nv2a_gl.c and the units
beside it, built twice: as they are, and with MAX_INDICES and MAX_INLINE
(nv2a_gl_units.h) set to OLD_BATCH_MAX (nv2a_diag.c, below), each linked
with their GL and the rest of the engine left unresolved. They don't link
on their own.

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
past 16384 to its end, and again with them put back to the renderer's
OLD_BATCH_MAX, the 16384 they were before upstream's 9d21bd8, where the many
runs at random fill a list now and then.

Linux, with the EGL and GL headers (libegl-dev, libgl-dev); requires GCC on
PATH.
CC, when set, is the compiler instead of gcc.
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
# The renderer's units beside nv2a_gl.c: each file there that takes their
# shared header, nv2a_gl_units.h.
units = sorted(p for p in (root / "src/nv2a_gl").glob("*.c")
               if p.name != "nv2a_gl.c" and '#include "nv2a_gl_units.h"' in p.read_text(encoding="utf-8"))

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

    # The renderer and its units copied beside the header with the old
    # limits, which sizes the state they share: a unit takes the header
    # from its own folder first.
    diag = (root / "src/nv2a_gl/nv2a_diag.c").read_text(encoding="utf-8")
    old = re.search(r"^#define OLD_BATCH_MAX\s+(\d+)u?\b", diag, flags=re.M)
    if not old:
        raise SystemExit("index_runs: nv2a_diag.c no longer defines OLD_BATCH_MAX")
    header = (root / "src/nv2a_gl/nv2a_gl_units.h").read_text(encoding="utf-8")
    header, limits = re.subn(r"^#define (MAX_INDICES|MAX_INLINE)\b.*$", r"#define \g<1> " + old.group(1),
                             header, flags=re.M)
    if limits != 2:
        raise SystemExit("index_runs: nv2a_gl_units.h no longer defines MAX_INDICES and MAX_INLINE")
    (tmp / "old").mkdir()
    (tmp / "old" / "nv2a_gl_units.h").write_text(header, encoding="utf-8")
    for path in [root / "src/nv2a_gl/nv2a_gl.c", *units]:
        (tmp / "old" / path.name).write_text(path.read_text(encoding="utf-8"), encoding="utf-8")
    # The renderer's own limits (from src), then OLD_BATCH_MAX's.
    for name, first, folder in (("the renderer's limits", [], root / "src/nv2a_gl"),
                                ("OLD_BATCH_MAX", ["-I", str(tmp / "old")], tmp / "old")):
        gl = str(tmp / "gl")
        subprocess.run(cc + ["-O2", "-std=gnu11", "-w", "-no-pie"] + first
                       + ["-I", str(root / "src"), "-I", str(root / "src/input"),
                          "-I", str(root / "src/nv2a_gl"),
                          "-I", str(root / "src/d3d"), str(here / "test_gl.c"),
                          *(str(folder / p.name) for p in units),
                          str(root / "src/platform/recomp_log.c"), "-o", gl,
                          str(root / "src/platform/switches.c"), "-pthread",
                          "-Wl,--unresolved-symbols=ignore-all", "-lm"], check=True)
        run = subprocess.run([gl], capture_output=True, text=True, timeout=120)
        print(f"index_runs renderer, {name}:", run.stdout.strip())
        if run.returncode != 0:
            raise SystemExit(f"index_runs renderer, {name}: exit {run.returncode}\n{run.stderr}")
print("index_runs: all cases pass")
