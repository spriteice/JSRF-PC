"""The OpenGL backend (src/nv2a_gl/nv2a_gfx_gl.c) on a real GL, without a window.

Compiled as the engine builds it, with SMAA, the uniform table and the shader
cache it links against, and the vertex and combiner emitters for the tests
that draw their programs, and driven through its device interface by each test_*.c here on a
headless EGL context (context.h). With them, the frame's fit into the window
(nv2a_fit.c, with nv2a_scale.c), which test_fit.c calls itself on the same
context: OpenGL 3.3 core (Mesa's llvmpipe will do). Requires a C compiler on PATH (cc, or CC) and the EGL and
GL headers and libraries: Linux.
Runs on: Linux
"""
import os
import pathlib
import shlex
import subprocess
import sys
import tempfile

if os.name == "nt":
    print("gl_backend: skipped, Linux only (EGL)")
    sys.exit(77)   # skipped (tests/run_all.py)

root = pathlib.Path(__file__).resolve().parents[2]
gl = root / "src/nv2a_gl"
cc = shlex.split(os.environ.get("CC", "cc"))

with tempfile.TemporaryDirectory(prefix="gl-backend-") as tmp:
    for test in sorted((root / "tests/gl_backend").glob("test_*.c")):
        exe = str(pathlib.Path(tmp) / test.stem)
        subprocess.run(cc + ["-std=c11", "-O1", "-Wall", "-Wextra", "-D_POSIX_C_SOURCE=200809L",
                             "-pthread", "-I" + str(gl), "-I" + str(root / "src"), "-o", exe,
                             str(test), str(gl / "nv2a_gfx_gl.c"), str(gl / "nv2a_smaa.c"),
                             str(gl / "nv2a_uniforms.c"), str(gl / "nv2a_shader_cache.c"),
                             str(gl / "nv2a_vsh.c"), str(gl / "nv2a_psh.c"),
                             str(gl / "nv2a_fit.c"), str(gl / "nv2a_scale.c"),
                             str(gl / "nv2a_wide.c"), str(gl / "nv2a_upscale_glsl.c"),
                             str(root / "src/platform/recomp_log.c"),
                             str(root / "src/platform/switches.c"),
                             "-lEGL", "-lGL", "-lm"],
                       check=True)
        subprocess.run([exe], check=True, timeout=60)
