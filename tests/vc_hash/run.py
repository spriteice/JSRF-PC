"""The renderer's content hash, without the game.

Cut by text: vc_hash from src/nv2a_gl/nv2a_vc.c, unchanged. nv2a_vc.c
doesn't link on its own: the renderer's header it takes needs SDL's and
GL's.

Takes vc_hash from src/nv2a_gl/nv2a_vc.c, verbatim, with the wider hash it
hands 256 bytes and more to (src/nv2a_gl/nv2a_hash.h), and checks the wider
hash's SSE2 and AVX2 ways against the same steps in plain C, that vc_hash's
own loop gives the hashes under 256 bytes it gave before (stated in
test_main.c), that every changed bit and every 64 bytes moved change the
hash, and that nothing is read past either end.

x86-64 Linux; requires GCC on PATH.
CC, when set, is the compiler instead of gcc.
Runs on: Linux
Runs alone: timing
"""
import os
import pathlib
import platform
import shlex
import subprocess
import sys
import tempfile

if not sys.platform.startswith("linux") or platform.machine() not in ("x86_64", "AMD64"):
    print("vc_hash: skipped, x86-64 Linux only")
    sys.exit(77)   # skipped (tests/run_all.py)

root = pathlib.Path(__file__).resolve().parents[2]
cc = shlex.split(os.environ.get("CC", "gcc"))
vc = (root / "src/nv2a_gl/nv2a_vc.c").read_text(encoding="utf-8")

hash_fn = vc[vc.index("static uint64_t vc_rotl("):vc.index("static uint64_t vc_mix(")]

source = ("""
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nv2a_hash.h"
""" + hash_fn + "\n" + (root / "tests/vc_hash/test_main.c").read_text(encoding="utf-8"))

with tempfile.TemporaryDirectory(prefix="vc_hash-") as directory:
    exe = str(pathlib.Path(directory) / "test")
    command = cc + ["-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-I", str(root / "src/nv2a_gl"),
               "-x", "c", "-", "-o", exe]
    subprocess.run(command, cwd=root, input=source, text=True, check=True)
    run = subprocess.run([exe], capture_output=True, text=True, timeout=300)
    print(run.stdout + run.stderr, end="")
    if run.returncode != 0:
        sys.exit(f"vc_hash: exit {run.returncode}")
