"""A frame the title spends loading is shown at its flip, not held.

src/nv2a_gl/nv2a_flip.c as it is, the flip gl_method's FLIP_STALL asks,
with test_main.c flipping it through JSRF's frames: two display buffers it
alternates and an off-screen surface it draws into. On a normal frame the
title copies the last off-screen frame into a display buffer, clears the
off-screen surface (which ends a pass) and draws the scene. On a frame spent
loading it copies and clears but draws no scene, so nothing is drawn after
the pass ends. The copied buffer is still the console's next picture: those
flips must be shown, and a flip with nothing drawn at all, not even a copy,
must still be held and paced. When the loading frames end, one line says
how many there were and what was shown.
Requires a C compiler on PATH (cc, or CC).
"""
import os
import pathlib
import shlex
import subprocess
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
cc = shlex.split(os.environ.get("CC", "cc"))

with tempfile.TemporaryDirectory(prefix="flip-load-") as tmp:
    exe = str(pathlib.Path(tmp) / "test")
    subprocess.run(cc + ["-std=gnu11", "-O1", "-Wall", "-Wextra",
                         f"-I{root / 'src'}", f"-I{root / 'src/nv2a_gl'}",
                         str(root / "tests/flip_load/test_main.c"), str(root / "src/nv2a_gl/nv2a_flip.c"),
                         str(root / "src/platform/recomp_log.c"), "-o", exe],
                   check=True)
    env = {k: v for k, v in os.environ.items() if not k.startswith("RECOMP_")}
    run = subprocess.run([exe], env=env, capture_output=True, text=True, timeout=60)
    lines = run.stderr.splitlines()
    if run.returncode != 0:
        raise SystemExit("flip_load: " + "\n".join(l for l in lines if l.startswith("[FAIL]")))
    burst = [l for l in lines if "[GL]" in l]
    if len(burst) != 1 or "3 frame(s) in a row drew no scene" not in burst[0] \
            or "surface 00200000" not in burst[0]:
        raise SystemExit("flip_load: expected one line for the 3 loading frames, "
                         "ending on surface 00200000, got:\n" + "\n".join(burst))
print("flip_load: loading frames shown with the buffer they copied into, "
      "an empty flip held and paced, one line for the run")
