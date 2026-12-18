"""Compile the freeze watch, the report thread it runs on and the [THREADS]
report, and stop the picture (test_main.c).

Cut by text from src/kernel/kernel_sched.c and kernel_thread.c, unchanged: kernel_report_thread,
which carries the guest lock's reports and the freeze watch,
kernel_freeze_watch, and the table of what each guest thread is doing with
kthread_report, the minute's [MEM] lines (kernel_memory_minute and
kernel_memory_stacks), and which guest stack a thread is on
(thread_guest_stack, xbox_thread_on_worker_stack) and the deepest it has
been at a kernel call (kthread_note_stack). Built with
src/platform/win32_compat.c's threads, against stubs for the guest lock's
reports, the counts the freeze report prints and the memory figures.
POSIX only (win32_compat.c is the Linux side); requires GCC on PATH.
CC, when set, is the compiler instead of gcc.
Runs on: Linux
Runs alone: threads, timing
"""
import os
import pathlib
import shlex
import subprocess
import sys
import tempfile

if os.name == "nt":
    print("thread_reports: skipped, POSIX only")
    sys.exit(77)   # skipped (tests/run_all.py)

root = pathlib.Path(__file__).resolve().parents[2]
cc = shlex.split(os.environ.get("CC", "gcc"))
sched = (root / "src/kernel/kernel_sched.c").read_text(encoding="utf-8")
thread = (root / "src/kernel/kernel_thread.c").read_text(encoding="utf-8")
here = root / "tests/thread_reports"


def cut(text, start, end):
    return text[text.index(start):text.index(end, text.index(start))]


source = ((here / "prelude.c").read_text(encoding="utf-8")
          + cut(thread, "static RECOMP_TLS uint32_t g_thread_stack_top", "struct bridge_thread_start {")
          + cut(sched, "#define KTHREAD_SLOTS 32", "/* Exposed so the crash handler")
          + "void kthread_report(void);\n"
          + cut(sched, "#define KERNEL_REPORT_MS 20", "void xbox_guest_lock_release(void)")
          + cut(sched, "static uint64_t last_apu_interrupt;", "\n") + "\n"
          + cut(sched, "/* Say so when the picture stops", "/* How long the guest has been stuck")
          + (here / "test_main.c").read_text(encoding="utf-8"))

with tempfile.TemporaryDirectory(prefix="thread_reports-") as directory:
    c = pathlib.Path(directory) / "thread_reports.c"
    c.write_text(source, encoding="utf-8")
    exe = str(pathlib.Path(directory) / "thread_reports")
    subprocess.run(cc + ["-O2", "-std=gnu11", "-Wall", "-Wextra", "-Wno-unused-function",
                         "-Wno-unused-parameter", "-Wno-comment", "-Werror", "-pthread",
                         "-I", "src", "-I", "src/platform", "-I", "src/kernel", str(c),
                         "src/platform/recomp_log.c", "src/platform/win32_compat.c", "src/platform/switches.c", "-lm",
                         "-o", exe], cwd=root, check=True)
    try:
        run = subprocess.run([exe], capture_output=True, text=True, timeout=60)
    except subprocess.TimeoutExpired:
        sys.exit("thread_reports: no end in 60 s")
    text = run.stdout + run.stderr
    print(text, end="")
    if run.returncode != 0 or "thread_reports: all cases pass" not in text:
        sys.exit(f"thread_reports: exit {run.returncode}")
