"""Link the game's restart, and see what the new run is handed.

port/restart.c as it is, with test_main.c, which stands in for what
recomp_restart_self calls before it restarts (developer_restart and
playback_restart, which do nothing here). The first run opens files as the
engine does and restarts; the second checks that none of them came across,
and that standard output -- the launchers' log -- did. Off Windows it runs
twice more: with descriptors marked one at a time, as where close_range is
missing (test_main.c's close_range fails as the kernel's does there), and
with a restart that fails, which must leave the files open.
Requires GCC on PATH, including MinGW on Windows.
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
# variant: (extra compiler flags, case, lines its output must have)
variants = {"restart": ([], "restart", ["second run: nothing came across"])}
if sys.platform != "win32":
    variants["restart_loop"] = (["-DRESTART_TEST_LOOP"], "restart",
                                ["first run: marked one at a time",
                                 "second run: nothing came across"])
    variants["failed"] = ([], "failed", ["first run: all still open"])
    if sys.platform.startswith("linux"):
        variants["restart"][2].insert(0, "first run: marked by close_range")

with tempfile.TemporaryDirectory(prefix="restart-") as directory:
    work = pathlib.Path(directory)
    for name, (flags, case, want) in variants.items():
        exe = str(work / (name + ".exe"))
        command = cc + ["-std=c11", "-Wall", "-Wextra", *flags, f"-I{root / 'src'}", f"-I{root / 'port'}",
                        str(root / "port/restart.c"), str(root / "tests/restart/test_main.c"),
                        str(root / "src/platform/recomp_log.c"), "-o", exe]
        subprocess.run(command, cwd=root, check=True)
        env = dict(os.environ, RESTART_TEST_DIR=directory)
        env.pop("RESTART_TEST_RUN", None)
        run = subprocess.run([exe, case], env=env, capture_output=True, text=True, timeout=60)
        if run.returncode != 0:
            raise SystemExit(f"{name}: exit {run.returncode}\n{run.stdout}{run.stderr}")
        for line in want:
            if line not in run.stdout:
                raise SystemExit(f"{name}: no '{line}' in the output:\n{run.stdout}{run.stderr}")
        print(f"ok {name}")
print("restart: all", len(variants), "cases pass")
