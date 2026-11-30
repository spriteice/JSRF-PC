"""src/kernel/kernel_init.c: the kernel's log, xbox_log, each place limited.

A line at ERROR, WARN or INFO is written at most ten times in a second of the
clock from the place in the code that logs it; the rest are held back and
counted, and said: by the next line from that place, by the log's own thread
every ten seconds (recomp_log_report_now does it at once here), and at the
process's end. Builds test_main.c, which has the unit built in so that it can
set the unit's clock, with src/platform/recomp_log.c and
src/platform/switches.c, and runs each case as its own process in a folder of
its own, whose xbox_kernel.log this reads afterwards:

- flood: 10,000 lines from one place: ten a second written, and every other
  one counted, so the lines written and the counts said add up to 10,000; 3
  lines from another place all written; the report says what was held, so
  one more a second later comes with nothing held before it.
- threads: 4 threads, 2,500 lines each from one place: the same sum.
- levels: with XBOX_LOG_LEVEL 3, 100 DEBUG lines from one place all written,
  and 100 INFO lines from another limited.
- exit: 100 lines from one place, and the process's end says the rest.
- late: 100 lines from one place, every other one's clock a second behind
  (a thread that read the clock just before it turned, and logs after
  another thread's line in the next second): 10 written, as the second never
  goes back; then one in the second after, led by the 90 held. Before the
  fix, each late line took the second back and its count started again, so
  all 100 were written; the threads case showed it only now and then, under
  the thread sanitizer (GitHub's run 176).

Why: in two of b3's Ally X plays a guest loop logged about 8,900 lines from
one place in under a second, more than a thread's log ring holds, and 6,134
were dropped (b3 row 11). It starts threads, so tests/run_all.py --tsan runs
it. Requires GCC (MinGW on Windows) on PATH; CC, when set, is the compiler.
Runs alone: threads, timing
"""
import os
import pathlib
import re
import shlex
import subprocess
import sys
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
cc = shlex.split(os.environ.get("CC", "gcc"))
failures = []
LINE = re.compile(r"\[\d\d:\d\d:\d\d\.\d\d\d\] (ERROR|WARN |INFO |DEBUG|TRACE) \[(\S+) *\] (.*)")
LEAD = re.compile(r"(\d+) more like the next held back, at most 10 a second")
SAID = re.compile(r"(\d+) more held back, at most 10 a second, of: (.*)")


def check(name, ok, detail=""):
    print(f"{'ok  ' if ok else 'FAIL'}  {name}" + ("" if ok or not detail else f"\n      {detail}"))
    if not ok:
        failures.append(name)


def run(exe, work, case, env_extra=None):
    folder = work / case
    folder.mkdir()
    env = {k: v for k, v in os.environ.items() if k != "XBOX_LOG_LEVEL"}
    env.update(env_extra or {})
    out = subprocess.run([exe, case], cwd=folder, env=env, stdout=subprocess.PIPE,
                         stderr=subprocess.PIPE, timeout=120)
    err = out.stderr.decode("utf-8", "replace")
    # A sanitizer's report goes to the case's stderr: shown here, where
    # tests/run_all.py looks for it.
    for mark in ("WARNING: ThreadSanitizer", "ERROR: AddressSanitizer", "ERROR: LeakSanitizer", "runtime error:"):
        if mark in err:
            print(err[err.index(mark) - 200 if err.index(mark) > 200 else 0:])
            check(f"{case}: no sanitizer report", False)
            break
    if out.returncode != 0:
        check(f"{case}: exit 0", False, f"exit {out.returncode}\n{err[-2000:]}")
    log = folder / "xbox_kernel.log"
    text = log.read_bytes().decode("utf-8", "replace") if log.exists() else ""
    lines = [LINE.fullmatch(l) for l in text.replace("\r\n", "\n").split("\n") if l]
    if None in lines:
        check(f"{case}: every line of xbox_kernel.log whole", False, repr(text[:300]))
        lines = [m for m in lines if m]
    stdout = out.stdout.decode("utf-8", "replace")
    m = re.search(r"seconds (\d+)", stdout)
    return [x.group(3) for x in lines], int(m.group(1)) if m else 0


def count(messages, pattern, fmt):
    """The lines written from a place, and the counts said of it held back:
    a lead line counts for the place's line after it; a report names its
    place's format."""
    written, held = 0, 0
    for i, msg in enumerate(messages):
        if re.fullmatch(pattern, msg):
            written += 1
        lead = LEAD.fullmatch(msg)
        if lead and i + 1 < len(messages) and re.fullmatch(pattern, messages[i + 1]):
            held += int(lead.group(1))
        said = SAID.fullmatch(msg)
        if said and said.group(2) == fmt:
            held += int(said.group(1))
    return written, held


with tempfile.TemporaryDirectory(prefix="kernel_log-") as directory:
    work = pathlib.Path(directory)
    exe = str(work / "test.exe")
    sources = ["tests/kernel_log/test_main.c", "src/platform/recomp_log.c", "src/platform/switches.c"]
    if os.name != "nt":
        sources.append("src/platform/win32_compat.c")
    # -Wno-comment: kernel.h has a "/*" inside a comment, which is upstream's.
    subprocess.run(cc + ["-std=gnu11", "-O2", "-Wall", "-Wextra", "-Wno-comment", "-Wno-unused-parameter",
                         "-pthread", "-Isrc", "-Isrc/platform", "-Isrc/kernel", *sources, "-lm", "-o", exe],
                   cwd=root, check=True)

    # flood
    messages, seconds = run(exe, work, "flood")
    check("flood: the layer's own first lines", messages[:1] == ["=== Xbox Kernel Replacement Layer initializing ==="],
          repr(messages[:1]))
    written, held = count(messages, r"flood A ([0-9]|[1-9][0-9]{1,3})", "flood A %d")
    check("flood: 10,000 from one place, the lines written and the counts said add up",
          written + held == 10000, f"{written} written, {held} said held")
    check("flood: at most ten a second written, and the first ten", 10 <= written <= 10 * seconds,
          f"{written} written over {seconds} s of the clock")
    check("flood: another place's 3 lines all written",
          [m for m in messages if m.startswith("place B")] == ["place B 0", "place B 1", "place B 2"])
    check("flood: the report says what the place held",
          any(SAID.fullmatch(m) and SAID.fullmatch(m).group(2) == "flood A %d" for m in messages))
    last = messages.index("flood A 10000") if "flood A 10000" in messages else -1
    check("flood: one more a second later, with nothing held before it",
          last > 0 and not LEAD.fullmatch(messages[last - 1]), repr(messages[last - 1:last + 1]))

    # threads
    messages, seconds = run(exe, work, "threads")
    written, held = count(messages, r"thread [0-3] line \d+", "thread %d line %d")
    check("threads: 4 threads' 10,000 lines from one place, the lines written and the counts said add up",
          written + held == 10000, f"{written} written, {held} said held")
    check("threads: at most ten a second written", 10 <= written <= 10 * seconds,
          f"{written} written over {seconds} s of the clock")

    # levels
    messages, seconds = run(exe, work, "levels", {"XBOX_LOG_LEVEL": "3"})
    debug = [m for m in messages if m.startswith("debug ")]
    check("levels: DEBUG isn't limited, 100 of 100 written", debug == [f"debug {i}" for i in range(100)],
          f"{len(debug)} written")
    written, held = count(messages, r"info \d+", "info %d")
    check("levels: INFO is, and the lines written and the counts said add up to 100",
          written + held == 100 and 10 <= written <= 10 * seconds, f"{written} written, {held} said held")

    # exit
    messages, seconds = run(exe, work, "exit")
    written, held = count(messages, r"at the end \d+", "at the end %d")
    check("exit: the process's end says what was held", written + held == 100 and held > 0
          and SAID.fullmatch(messages[-1] if messages else ""), f"{written} written, {held} said held")

    # late
    messages, seconds = run(exe, work, "late")
    late = [m for m in messages if re.fullmatch(r"late \d+", m)]
    check("late: a line late for its second counts in the next one, so 10 of 100 written",
          late[:-1] == [f"late {i}" for i in range(10)], f"{len(late)} written: {late[:12]}")
    check("late: the second after writes its line, led by the 90 held",
          messages[-2:] == ["90 more like the next held back, at most 10 a second", "late 100"],
          repr(messages[-2:]))

if failures:
    sys.exit(f"kernel_log: {len(failures)} failed: {', '.join(failures)}")
print("kernel_log: all cases pass")
