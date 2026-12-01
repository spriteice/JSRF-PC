"""Compile the texture decode and check it texel for texel, without the game.

Builds src/nv2a_gl/nv2a_tex_decode.c whole, as it is (test_main.c includes
it, for decode_texel, its own), and compares every format decode_level
decodes, swizzled and linear, against one texel at a time as they were
decoded before. Requires GCC on PATH.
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

with tempfile.TemporaryDirectory(prefix="tex_decode-") as directory:
    exe = str(pathlib.Path(directory) / "test.exe")
    command = cc + ["-std=gnu11", "-O2", "-Wall", "-Wextra", "-pthread",
                    "-I", str(root / "src"), "-I", str(root / "src/nv2a_gl"), "-I", str(root / "src/d3d"),
                    str(root / "tests/tex_decode/test_main.c"), str(root / "src/platform/switches.c"),
                    str(root / "src/platform/recomp_log.c"), "-o", exe]
    subprocess.run(command, cwd=root, check=True)
    run = subprocess.run([exe], capture_output=True, text=True, timeout=120)
    print(run.stdout + run.stderr, end="")
    if run.returncode != 0:
        sys.exit(f"tex_decode: exit {run.returncode}")
