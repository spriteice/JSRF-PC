"""Compile the texture decode and check it texel for texel, without the game.

Cut by text: from src/nv2a_gl/nv2a_tex_decode.c, unchanged.
nv2a_tex_decode.c doesn't link on its own: the renderer's header it takes
needs SDL's and GL's.

Takes decode_texel, decode_level and the loops it uses from
src/nv2a_gl/nv2a_tex_decode.c, verbatim, and compares every format they decode,
swizzled and linear, against one texel at a time as they were decoded
before. Requires GCC on PATH.
CC, when set, is the compiler instead of gcc.
"""
import os
import pathlib
import shlex
import subprocess
import sys
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
cc = shlex.split(os.environ.get("CC", "gcc"))
decode = (root / "src/nv2a_gl/nv2a_tex_decode.c").read_text(encoding="utf-8")

texel = decode[decode.index("int fmt_is_dxt(uint32_t f)"):decode.index("/* A format with no alpha bits")]
level = decode[decode.index("int g_upload_bias_bg;"):decode.index("/*\n * The title's own mipmap chain")]
source = ("""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "d3d8_swizzle.h"
""" + texel + "\n" + level + (root / "tests/tex_decode/test_main.c").read_text(encoding="utf-8"))

with tempfile.TemporaryDirectory(prefix="tex_decode-") as directory:
    exe = str(pathlib.Path(directory) / "test.exe")
    command = cc + ["-std=gnu11", "-O2", "-Wall", "-Wextra", "-I", str(root / "src/d3d"),
               "-x", "c", "-", "-o", exe]
    subprocess.run(command, cwd=root, input=source, text=True, check=True)
    run = subprocess.run([exe], capture_output=True, text=True, timeout=120)
    print(run.stdout + run.stderr, end="")
    if run.returncode != 0:
        sys.exit(f"tex_decode: exit {run.returncode}")
