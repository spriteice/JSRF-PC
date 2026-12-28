"""Compile port/xbe_check.c, the check of which build of the game the player's
files are, and give it made-up headers.

Built twice (test_main.c). As the launchers build it, which make the engine
from the player's files, it takes both supported builds' default.xbe, the
standalone US disc's and the European (PAL) one's, whatever else a patch or a
translation changed in it, and names each. As an engine made from one of them
does (JSRF_ENGINE_BUILD), it takes that one's only, and says of the other's
that the engine has to be built again. Neither takes another layout: a
section moved, one more, a table past the header's end, another base, another
game's, a file cut short or one that is no program; each is said for what it
is, the published European title among them.

Requires GCC on PATH. CC, when set, is the compiler instead of gcc.
"""
import os
import pathlib
import shlex
import subprocess
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
cc = shlex.split(os.environ.get("CC", "gcc"))

with tempfile.TemporaryDirectory(prefix="xbe_check-") as directory:
    for name, define in (("launcher", []), ("us engine", ["-DJSRF_ENGINE_BUILD=JSRF_BUILD_US"]),
                         ("pal engine", ["-DJSRF_ENGINE_BUILD=JSRF_BUILD_PAL"])):
        exe = str(pathlib.Path(directory) / name.replace(" ", "_"))
        subprocess.run(cc + ["-std=gnu11", "-Wall", "-Wextra", "-Iport", *define, "port/xbe_check.c",
                             "port/xiso.c", "tests/xbe_check/test_main.c", "-o", exe], cwd=root, check=True)
        run = subprocess.run([exe], capture_output=True, text=True, timeout=60)
        print(f"{name}: {'ok' if run.returncode == 0 else 'FAILED'}")
        if run.returncode:
            raise SystemExit(run.stdout + run.stderr)
print("xbe_check: all cases pass")
