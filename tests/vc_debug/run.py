"""The vertex cache's debugging switches: which RECOMP_GL_ switches turn it
off.

src/nv2a_gl/nv2a_vc_debug.c as it is, run with a few environments. A
RECOMP_GL_ switch that reads a draw's converted vertices back would read
nothing with the cache on, so any of them turns it off, but those on its
list, which read nothing back. With none set, or only those on the list, or
only switches of other prefixes, nothing turns the cache off; with any other
RECOMP_GL_ switch, set to anything, even "" or 0, that one does, by its
whole name, a listed name with more after it or cut short included.
Requires a C compiler on PATH (cc, or CC).
"""
import os
import pathlib
import shlex
import subprocess
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
cc = shlex.split(os.environ.get("CC", "cc"))

# (what the case is, the switches set, what nv2a_vc_debug_switch says)
CASES = (
    ("none set", {}, "none"),
    ("listed ones only", {"RECOMP_GL_SCALE": "2", "RECOMP_GL_PROFILE": "1",
                          "RECOMP_GL_UPSCALE_LOG": "1", "RECOMP_GL_VCACHE_MB": "256"}, "none"),
    ("other prefixes only", {"RECOMP_FPS": "30", "RECOMP_GLX": "1", "JSRF_CAM_LOG": "1"}, "none"),
    ("retired draw probes", {"RECOMP_GL_CHARDIAG": "1", "RECOMP_GL_CURTAIN": "log",
                             "RECOMP_GL_DARKHUNT": "1", "RECOMP_GL_DARKHUNT_AFTER": "10",
                             "RECOMP_GL_DARKHUNT_DROP": "1", "RECOMP_GL_DARKHUNT_TRIS": "5000",
                             "RECOMP_GL_HUGE": "1", "RECOMP_WATCH_SINTAB": "1"}, "none"),
    ("x-ray beside a retired probe", {"RECOMP_GL_CHARDIAG": "1", "RECOMP_GL_XRAY": "1"},
     "RECOMP_GL_XRAY"),
    ("one not listed", {"RECOMP_GL_SOMETHING_NEW": "1"}, "RECOMP_GL_SOMETHING_NEW"),
    ("one not listed, set to 0", {"RECOMP_GL_SOMETHING_NEW": "0"}, "RECOMP_GL_SOMETHING_NEW"),
    ("one not listed beside listed ones", {"RECOMP_GL_SCALE": "2", "RECOMP_GL_XRAY": "1"},
     "RECOMP_GL_XRAY"),
    ("a listed name with more after it", {"RECOMP_GL_SCALE_X": "1"}, "RECOMP_GL_SCALE_X"),
    ("a listed name cut short", {"RECOMP_GL_SCAL": "1"}, "RECOMP_GL_SCAL"),
)

with tempfile.TemporaryDirectory(prefix="vc-debug-") as tmp:
    exe = str(pathlib.Path(tmp) / "test")
    subprocess.run(cc + ["-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror",
                         f"-I{root / 'src/nv2a_gl'}",
                         str(root / "tests/vc_debug/test_main.c"), str(root / "src/nv2a_gl/nv2a_vc_debug.c"),
                         "-o", exe],
                   check=True)
    base = {k: v for k, v in os.environ.items()
            if not k.upper().startswith("RECOMP_") and not k.upper().startswith("JSRF_")}
    failed = []
    for what, switches, said in CASES:
        run = subprocess.run([exe], env=dict(base, **switches), capture_output=True, text=True, timeout=60)
        got = [l for l in run.stdout.splitlines() if l.startswith("[TEST] ")]
        if run.returncode != 0 or got != [f"[TEST] nv2a_vc_debug_switch: {said}"]:
            failed.append(f"{what}: expected {said}, got exit {run.returncode}, {got}")
    if failed:
        raise SystemExit("vc_debug:\n" + "\n".join(failed))
print("vc_debug: listed RECOMP_GL_ switches and other prefixes leave the vertex cache on; "
      "any other RECOMP_GL_ switch turns it off, by its whole name")
