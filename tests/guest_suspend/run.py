"""Build the guest lock's handling of suspend and resume and drive it.

Cut by text: from src/kernel/kernel_sched.c, unchanged:
guest_lock_hand_over_to_resumed and kernel_call_blocks. kernel_sched.c
holds the guest lock itself, which the test stands in for, and the hand-over
the test records is a static of its.

Links the handle table, src/kernel/kernel_handle.c, and the threads,
src/kernel/kernel_thread.c (bridge_NtSuspendThread and
bridge_NtResumeThread, xbox_thread_guest_priority, xbox_thread_is_current,
xbox_NtSuspendThread and xbox_NtResumeThread, with the suspend and resume
they call), with src/platform/win32_compat.c's threads. With the two pieces
of kernel_sched.c above, verbatim, they run against a guest lock that is a
plain mutex and a hand-over that is recorded rather than made (the stand-ins
below and test_main.c). What else kernel_thread.c calls of the rest of the
engine is left unresolved, as tests/big_batch does: nothing here reaches it,
and anything that did would crash. POSIX only (win32_compat.c is the Linux
side); requires GCC on PATH.
CC, when set, is the compiler instead of gcc.
Runs on: Linux
Runs alone: threads
"""
import os
import pathlib
import shlex
import subprocess
import sys
import tempfile

if os.name == "nt":
    print("guest_suspend: skipped, POSIX only")
    sys.exit(77)   # skipped (tests/run_all.py)

root = pathlib.Path(__file__).resolve().parents[2]
cc = shlex.split(os.environ.get("CC", "gcc"))
sched = (root / "src/kernel/kernel_sched.c").read_text(encoding="utf-8")
here = root / "tests/guest_suspend"


def cut(text, start, end):
    return text[text.index(start):text.index(end, text.index(start))]


source = ("""
#define _GNU_SOURCE
#include <pthread.h>
#include <sched.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "platform/recomp_log.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "xbox_winnt.h"
#include "kernel/kernel.h"
#include "kernel/kernel_bridge.h"

/* Guest memory and the guest registers the bridges use. */
static uint8_t g_guest[0x10000];
ptrdiff_t g_xbox_mem_offset;
RECOMP_TLS uint32_t g_eax, g_ecx, g_edx, g_esp;

uint32_t gcs_caller(void) { return 0; }
void xbox_log(int level, const char *subsystem, const char *fmt, ...)
{
    (void)level; (void)subsystem; (void)fmt;
}

/* The guest lock: a mutex, with each thread's gives and takes counted. */
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
RECOMP_TLS int kernel_sched_guest_holds, t_in_callback;
static __thread int t_releases, t_acquires;
static __thread unsigned char t_irql;
KIRQL xbox_KeCurrentIrql(void) { return t_irql; }
void xbox_guest_lock_acquire(void)
{
    if (kernel_sched_guest_holds) return;
    pthread_mutex_lock(&g_lock);
    kernel_sched_guest_holds = 1;
    t_acquires++;
}
void xbox_guest_lock_release(void)
{
    if (!kernel_sched_guest_holds) return;
    kernel_sched_guest_holds = 0;
    t_releases++;
    pthread_mutex_unlock(&g_lock);
}

/* The hand-over, recorded. */
static unsigned long g_resume_handoffs, g_resume_handoff_timeouts;
static int g_hand_overs, g_hand_over_even, g_hand_over_counters_ok;
static void guest_lock_hand_over(int even_if_none_queued,
                                 unsigned long *handoffs, unsigned long *timeouts)
{
    g_hand_overs++;
    g_hand_over_even = even_if_none_queued;
    g_hand_over_counters_ok = handoffs == &g_resume_handoffs
                           && timeouts == &g_resume_handoff_timeouts;
}
""" + cut(sched, "/* After a resume that let go a thread above the caller's priority", "/* Called from the function-entry trace hook")
    + cut(sched, "/* Kernel calls that can block:", "\n\n/* ---- what each guest thread is doing")
    + "\n"
    + (here / "test_main.c").read_text(encoding="utf-8"))

with tempfile.TemporaryDirectory(prefix="guest_suspend-") as directory:
    exe = str(pathlib.Path(directory) / "guest_suspend")
    compat = str(pathlib.Path(directory) / "compat.o")
    subprocess.run(cc + ["-O2", "-std=gnu11", "-pthread", "-I", "src", "-I", "src/platform", "-c",
                    "src/platform/win32_compat.c", "-o", compat], cwd=root, check=True)
    # -Wno-comment: kernel.h has a "/*" inside a comment, which is upstream's.
    units = []
    for name in ("src/kernel/kernel_handle.c", "src/kernel/kernel_thread.c"):
        obj = str(pathlib.Path(directory) / (pathlib.Path(name).stem + ".o"))
        # as the runtime builds them, with its headers and its warnings
        subprocess.run(cc + ["-O2", "-std=gnu11", "-Wall", "-Wextra", "-pthread", "-I", "src",
                             "-I", "src/platform", "-I", "src/kernel", "-c", name, "-o", obj],
                       cwd=root, check=True)
        units.append(obj)
    # -Wno-comment: kernel.h has a "/*" inside a comment, which is upstream's.
    # -no-pie, as tests/big_batch: a position-independent program's names
    # left unresolved stop it loading (clang's), where these are only never
    # called.
    subprocess.run(cc + ["-O2", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-comment",
                    "-pthread", "-I", "src", "-I", "src/platform", "-I", "src/kernel",
                    "-x", "c", "-", "-x", "none", *units, compat, "src/platform/switches.c",
                    "src/platform/recomp_log.c", "-no-pie", "-Wl,--unresolved-symbols=ignore-all", "-lm",
                    "-o", exe],
                   cwd=root, input=source, text=True, check=True)
    env = {k: v for k, v in os.environ.items()
           if k not in ("RECOMP_SUSPEND_REAL",)}
    try:
        run = subprocess.run([exe], env=env, capture_output=True, text=True, timeout=60)
    except subprocess.TimeoutExpired:
        sys.exit("guest_suspend: no end in 60 s (a thread parked holding the guest lock, "
                 "or a resume lost)")
    text = run.stdout + run.stderr
    print(text, end="")
    if run.returncode != 0 or "guest_suspend: all cases pass" not in text:
        sys.exit(f"guest_suspend: exit {run.returncode}")
