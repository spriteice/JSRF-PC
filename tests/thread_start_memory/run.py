"""Compare guest stack tops, TIBs and the next allocation across worker schedules.

Each process starts with a fresh heap. Link the production thread bridge,
handle table, runtime allocator and heap with synthetic guest routines and TLS.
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
sources = ["tests/thread_start_memory/test_main.c", "tests/common/kernel_stand_ins.c",
           "src/kernel/kernel_thread.c", "src/kernel/kernel_handle.c",
           "src/kernel/xbox_runtime.c", "src/kernel/xbox_heap.c", "src/kernel/xbox_virtual.c",
           "src/kernel/guest_callers.c",
           "src/platform/recomp_log.c", "src/platform/switches.c"]
if os.name != "nt":
    sources.append("src/platform/win32_compat.c")

env = os.environ.copy()
env.pop("RECOMP_WORKERS", None)  # inline workers bypass thread creation
env.pop("RECOMP_HEAP_GUARD", None)  # the fixture uses ordinary host RAM
layouts = {}
with tempfile.TemporaryDirectory(prefix="thread_start_memory-") as directory:
    exe = str(pathlib.Path(directory) / "thread_start_memory.exe")
    subprocess.run(cc + ["-O2", "-std=gnu11", "-Wall", "-Wextra", "-Wno-comment",
                         "-Wno-unused-parameter", "-pthread", "-DSTAND_IN_KERNEL_BRIDGE",
                         "-DSTAND_IN_KERNEL_APC", "-Isrc", "-Isrc/platform", "-Isrc/kernel",
                         *sources, "-lm", "-o", exe], cwd=root, check=True)
    for order in ("early", "reverse"):
        run = subprocess.run([exe, order], env=env, stdout=subprocess.PIPE,
                             text=True, timeout=60)
        print(f"{order}: {run.stdout}", end="")
        if run.returncode or not run.stdout.startswith("guest addresses "):
            sys.exit(f"thread_start_memory: {order} failed (exit {run.returncode})")
        layouts[order] = run.stdout

if layouts["early"] != layouts["reverse"]:
    sys.exit("thread_start_memory: worker scheduling changed guest addresses")
print("thread_start_memory: all cases pass")
