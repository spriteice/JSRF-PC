"""The title's main thread on the stack a port gives it, and on the default.

Compile src/kernel/kernel_game_thread.c against test guest memory
(test_main.c). By default the thread's routine runs on along the entry point's
stack. Once xbox_SetGameThreadEsp has given it an address in the console's
system region, the routine is entered with exactly that esp, its return
address and two arguments on the stack, and the thread's lower limit is the
region's; the entry point's esp comes back when it returns. An esp outside
the region, unaligned, or with no room for the arguments is refused, and so
is a second one. On Linux the memory is src/platform/win32_compat.c's, on
Windows the system's. Requires GCC on PATH, including MinGW on Windows.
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
sources = ["tests/game_thread_stack/test_main.c", "src/kernel/kernel_game_thread.c"]
if os.name == "nt":
    flags = []
else:
    sources.append("src/platform/win32_compat.c")
    flags = ["-pthread"]

with tempfile.TemporaryDirectory(prefix="game_thread_stack-") as directory:
    exe = pathlib.Path(directory) / "test.exe"
    subprocess.run(cc + ["-O2", "-std=gnu11", "-Wall", "-Wextra", *flags,
                         "-Isrc", "-Isrc/platform", "-Isrc/kernel",
                         *sources, "-lm", "-o", exe], cwd=root, check=True)
    run = subprocess.run([exe], capture_output=True, text=True)
    print(run.stdout + run.stderr, end="")
    if run.returncode or "game_thread_stack: all cases pass" not in run.stdout:
        sys.exit(f"game_thread_stack: exit {run.returncode}")
