"""Exercise guest virtual memory and pool calls with the production heap and guard."""
import os
import pathlib
import shlex
import subprocess
import sys
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
cc = shlex.split(os.environ.get("CC", "gcc"))
sources = ["tests/virtual_memory/test_main.c", "src/kernel/xbox_virtual.c",
           "src/kernel/kernel_memory.c", "src/kernel/kernel_handle.c", "src/kernel/xbox_runtime.c",
           "src/kernel/xbox_heap.c", "src/kernel/xbox_contig.c", "src/kernel/guest_callers.c",
           "src/platform/recomp_log.c", "src/platform/switches.c"]
if os.name != "nt":
    sources.append("src/platform/win32_compat.c")

with tempfile.TemporaryDirectory(prefix="virtual_memory-") as directory:
    exe = str(pathlib.Path(directory) / "virtual_memory.exe")
    subprocess.run(cc + ["-O2", "-std=gnu11", "-Wall", "-Wextra", "-Wno-unused-parameter",
                         "-pthread", "-Isrc", "-Isrc/platform", "-Isrc/kernel",
                         *sources, "-lm", "-o", exe], cwd=root, check=True)
    for mode in ("off", "on"):
        env = dict(os.environ, RECOMP_HEAP_CHECK="1")
        env.pop("RECOMP_HEAP_GUARD", None)
        if mode == "on":
            env["RECOMP_HEAP_GUARD"] = "1"
        run = subprocess.run([exe], env=env, capture_output=True, text=True, timeout=60)
        print(run.stdout, end="")
        if run.returncode or f"virtual_memory: guard {mode}: all cases pass" not in run.stdout:
            print(run.stderr, end="")
            sys.exit(f"virtual_memory: guard {mode}: exit {run.returncode}")
