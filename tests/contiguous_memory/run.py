"""Check the contiguous allocator, its guest bridges and concurrent readers.
Runs alone: threads
"""
import os
import pathlib
import shlex
import subprocess
import sys
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
cc = shlex.split(os.environ.get("CC", "gcc"))
sources = ["tests/contiguous_memory/test_main.c", "src/kernel/xbox_virtual.c",
           "src/kernel/kernel_memory.c", "src/kernel/kernel_handle.c", "src/kernel/xbox_runtime.c",
           "src/kernel/xbox_heap.c", "src/kernel/xbox_contig.c", "src/kernel/guest_callers.c",
           "src/platform/recomp_log.c", "src/platform/switches.c"]
if os.name != "nt":
    sources.append("src/platform/win32_compat.c")

with tempfile.TemporaryDirectory(prefix="contiguous_memory-") as directory:
    exe = str(pathlib.Path(directory) / "contiguous_memory.exe")
    subprocess.run(cc + ["-O2", "-std=gnu11", "-Wall", "-Wextra", "-Wno-unused-parameter",
                         "-pthread", "-Isrc", "-Isrc/platform", "-Isrc/kernel",
                         *sources, "-lm", "-o", exe], cwd=root, check=True)
    run = subprocess.run([exe], capture_output=True, text=True, timeout=90)
    print(run.stdout, end="")
    if run.returncode or "contiguous_memory: all cases pass" not in run.stdout.splitlines():
        print(run.stderr, end="")
        sys.exit(f"contiguous_memory: exit {run.returncode}")
