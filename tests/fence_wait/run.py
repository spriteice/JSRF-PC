"""Compile the game thread's wait for a fence and drive it without the game.

Cut by text: from port/overrides/ (gpu.c and runtime.c), with overrides.h's
GARG and D3D_DEVICE and the fence header gpu.c includes
(src/kernel/nv2a_pb_fence.h), unchanged, for the second program: none links
on its own.

Builds the push buffer's fences, src/kernel/nv2a_pb_fence.c, into
test_main.c (which reads the unit's own counts), with
src/platform/win32_compat.c's events (and src/platform/host_info.c's clock,
which the long waits' note reads), against a GPU thread that writes fences
the way the executor does (test_main.c, which is also the rest of the
engine the unit calls). Run once as it ships and once with
RECOMP_FENCE_WAIT=0. Then port/overrides/'s sub_00191440 (gpu.c) and
guest_call with guest_call_cdecl (runtime.c), verbatim, against stand-ins
for the game functions it calls (test_wrapper.c), the long wait's timing
among them. POSIX only (win32_compat.c is the Linux side); requires GCC on
PATH.
CC, when set, is the compiler instead of gcc.
Runs on: Linux
Runs alone: threads, timing
"""
import os
import pathlib
import re
import shlex
import subprocess
import sys
import tempfile

if os.name == "nt":
    print("fence_wait: skipped, POSIX only")
    sys.exit(77)   # skipped (tests/run_all.py)

root = pathlib.Path(__file__).resolve().parents[2]
cc = shlex.split(os.environ.get("CC", "gcc"))
overrides = root / "port/overrides"
header = (overrides / "overrides.h").read_text(encoding="utf-8")
runtime = (overrides / "runtime.c").read_text(encoding="utf-8")
gpu = (overrides / "gpu.c").read_text(encoding="utf-8")
here = root / "tests/fence_wait"


def cut(text, start, end):
    return text[text.index(start):text.index(end, text.index(start))]


garg = re.search(r"^#define GARG\(n\).*$", header, re.M).group(0)
d3d_device = re.search(r"^#define D3D_DEVICE\b.*$", header, re.M).group(0)
wrapper_source = ("""
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "platform/recomp_log.h"
#include "kernel/nv2a_pb_fence.h"
#include <stdlib.h>
#include <string.h>
static ptrdiff_t g_xbox_mem_offset;
static uint32_t g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi;
static int g_fp_top;
static double g_fp_stack[8];
#define MEM32(a) (*(uint32_t *)((uint8_t *)g_xbox_mem_offset + (uint32_t)(a)))
#define MEMW32(a, v) (MEM32(a) = (uint32_t)(v))
#define DEV   0x00200000u
#define FENCE 0x00300000u
#define STACK 0x003F0000u
void sub_001910E0(void);
""" + garg + "\n" + d3d_device + "\n"
    + cut(runtime, "/* A call of the game's code as its own code makes one", "/* ---- sub_00013A80")
    + gpu[gpu.index("/* ---- sub_00191440: D3D's wait"):]
    + (here / "test_wrapper.c").read_text(encoding="utf-8"))

with tempfile.TemporaryDirectory(prefix="fence_wait-") as directory:
    wait_exe = str(pathlib.Path(directory) / "wait")
    wrapper_exe = str(pathlib.Path(directory) / "wrapper")
    compat = str(pathlib.Path(directory) / "compat.o")
    subprocess.run(cc + ["-O2", "-std=gnu11", "-pthread", "-I", "src", "-I", "src/platform", "-c",
                    "src/platform/win32_compat.c", "-o", compat], cwd=root, check=True)
    subprocess.run(cc + ["-O2", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-pthread",
                    "-I", "src", "-I", "src/platform", "-I", "src/kernel", "-I", "src/nv2a_gl",
                    "tests/fence_wait/test_main.c", compat,
                    "src/platform/host_info.c", "src/platform/switches.c",
                    "src/platform/recomp_log.c", "-lm", "-o", wait_exe],
                   cwd=root, check=True)
    subprocess.run(cc + ["-O2", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-I", "src", "-x", "c", "-",
                    "src/platform/recomp_log.c", "-o", wrapper_exe], cwd=root, input=wrapper_source, text=True, check=True)
    runs = [("on", [wait_exe], "fence_wait: all cases pass"),
            ("off", [wait_exe, "off"], "fence_wait off: all cases pass"),
            ("wrapper", [wrapper_exe], "fence_wait wrapper: all cases pass")]
    for name, command, want in runs:
        env = {k: v for k, v in os.environ.items() if k != "RECOMP_FENCE_WAIT"}
        if name == "off":
            env["RECOMP_FENCE_WAIT"] = "0"
        try:
            run = subprocess.run(command, env=env, capture_output=True, text=True, timeout=120)
        except subprocess.TimeoutExpired:
            sys.exit(f"fence_wait {name}: no end in 120 s (a thread stuck: a wake-up lost, or a lock)")
        text = run.stdout + run.stderr
        print(text, end="")
        if run.returncode != 0 or want not in text:
            sys.exit(f"fence_wait {name}: exit {run.returncode}")
print("fence_wait: all three runs pass")
