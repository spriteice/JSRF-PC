"""src/platform/recomp_log.c: the log, written by a thread of its own.

Builds the unit with test_main.c and runs each case as its own process, its
stderr a file, which is the log this reads afterwards:

- order: 8 threads' 2,000 lines each all written, each line whole and each
  thread's in its order; and two threads taking turns, 1,000 lines, in the
  order they took them, so the order by the clock holds across threads.
- full: one thread's ring filled while the logger is held: the lines it
  kept are whole and in order, those it dropped are as many as it counted,
  and the log says how many on which thread and for which destination.
- wake: distinguish an actual notification from the ordinary timer drain,
  at the threshold, above it and after draining.
- destinations: mixed drops followed by kernel-only drops on a reused ring.
- sync: with the logger held, no line is in the file before
  recomp_log_sync() and all 4,000 are once it returns.
- crash and crash_busy: a fault, the handler calling recomp_log_end() as the
  engine's do: every line logged before it is in the log, the handler's own
  line after them; with 4 threads still logging at the fault, each thread's
  lines from its first on, in order, none missing.
- exit and exit_now: the game's exit (the atexit handler) and
  recomp_log_end() before _exit(), with the logger held: every line.
- limits: RECOMP_LOG_FIRST (3 of 10) and RECOMP_LOG_EVERY (one each 100 ms,
  the next led by how many were held back).
- report: recomp_log_on_report takes four functions and refuses a fifth;
  each is called once, before the [LOG] line (recomp_log_report_now, as the
  log's own thread does every ten seconds).
- reuse: 40 threads one after another: their rings are given back, so few
  are made.
- direct: started direct (as RECOMP_LOG_DIRECT starts it), a line is
  written before the call returns.
- bytes: the same pieces through the rings and written at once (as before
  recomp_log_start) make the same bytes, in the log and in a file of its
  own (recomp_log_file), CR LF on Windows included.

It starts threads, so tests/run_all.py --tsan runs it, and it is to pass 20
runs in a row on Linux and on Windows before a commit that changes the unit.
Requires GCC (MinGW on Windows) on PATH; CC, when set, is the compiler.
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
sanitizer = os.environ.get("TEST_SANITIZER")
failures = []


def check(name, ok, detail=""):
    print(f"{'ok  ' if ok else 'FAIL'}  {name}" + ("" if ok or not detail else f"\n      {detail}"))
    if not ok:
        failures.append(name)


def run(exe, work, *args, expect_exit=0):
    run.n = getattr(run, "n", 0) + 1
    log = work / f"log-{run.n}-{args[0]}.txt"
    with open(log, "wb") as err:
        out = subprocess.run([exe, *[a.replace("{log}", str(log)) for a in args]], stdout=subprocess.PIPE,
                             stderr=err, timeout=120)
    text = log.read_bytes().decode("utf-8", "replace")
    # A sanitizer's report goes to the case's stderr, this log: shown here,
    # where tests/run_all.py looks for it.
    for mark in ("WARNING: ThreadSanitizer", "ERROR: AddressSanitizer", "ERROR: LeakSanitizer", "runtime error:"):
        if mark in text:
            print(text[text.index(mark) - 200 if text.index(mark) > 200 else 0:])
            check(f"{args[0]}: no sanitizer report", False)
            break
    if expect_exit is not None and out.returncode != expect_exit:
        check(f"{args[0]}: exit {expect_exit}", False, f"exit {out.returncode}\n{text[-2000:]}")
    return out.stdout.decode("utf-8", "replace"), text, log


def lines_of(text):
    return re.sub(r"(?m)^@[IWE](?::[\w-]+)?(?:\{[^}\n]+\})? ", "", text).replace("\r\n", "\n").split("\n")


with tempfile.TemporaryDirectory(prefix="recomp_log-") as directory:
    work = pathlib.Path(directory)
    exe = str(work / "test.exe")
    command = cc + ["-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-Isrc", "-DRECOMP_LOG_TEST",
                    "tests/recomp_log/test_main.c", "src/platform/recomp_log.c", "-o", exe]
    if os.name != "nt":
        command.append("-pthread")
    subprocess.run(command, cwd=root, check=True)

    # order
    out, text, _ = run(exe, work, "order")
    lines = lines_of(text)
    check("order: the log says how it is written",
          lines[0].startswith("[LOG] each line goes into its thread's ring"), lines[0])
    seen = {t: [] for t in range(8)}
    bad = [l for l in lines if l.startswith("[T]")
           and not re.fullmatch(r"\[T\] \d \d+ and some more text, as a log line has", l)]
    for l in lines:
        m = re.fullmatch(r"\[T\] (\d) (\d+) and some more text, as a log line has", l)
        if m:
            seen[int(m.group(1))].append(int(m.group(2)))
    check("order: each line whole", not bad, repr(bad[:3]))
    check("order: every thread's 2,000 lines, in its order",
          all(seen[t] == list(range(2000)) for t in seen),
          ", ".join(f"thread {t}: {len(v)}" for t, v in seen.items()))
    turns = [l for l in lines if l.startswith("[P] ")]
    want = [f"[P] {r % 2} {r}" for r in range(1000)]
    check("order: two threads' turns in the order taken", turns == want,
          f"{len(turns)} lines; first wrong: {next((a for a, b in zip(turns, want) if a != b), None)}")

    # full
    out, text, _ = run(exe, work, "full")
    m = re.search(r"logged (\d+) dropped (\d+)", out)
    logged, dropped = (int(m.group(1)), int(m.group(2))) if m else (0, 0)
    kept = [l for l in lines_of(text) if l.startswith("[F] ")]
    numbers = [int(l.split()[1]) for l in kept]
    check("full: what was kept is whole",
          all(re.fullmatch(r"\[F\] \d{6} \.{80}", l) for l in kept) and kept != [])
    check("full: kept and dropped are all it logged", len(kept) + dropped == logged,
          f"{len(kept)} kept, {dropped} dropped, {logged} logged")
    check("full: kept in order", numbers == sorted(numbers))
    said = re.findall(r"\[LOG\] thread \d+'s ring was full: (\d+) of its pieces dropped for last-run\.log", text)
    check("full: the log says how many last-run.log pieces were dropped",
          said and sum(map(int, said)) == dropped, repr(said))

    # wake
    out, text, _ = run(exe, work, "wake", "{log}")
    check("wake: timer and both bursts drained intact",
          text.count("[QUIET] one line") == 1 and text.count("[AWAKE]") == 1
          and lines_of(text).count(" " * 1000) == 256)

    # destinations
    kernel = work / "xbox_kernel.log"
    out, text, _ = run(exe, work, "destinations", str(kernel))
    owners = re.findall(r"owner (\d+)", out)
    reports = [line for line in lines_of(text) if "ring was full" in line]
    check("destinations: exact losses per owner and file, no repeats",
          len(owners) == 2 and reports == [
              f"[LOG] thread {owners[0]}'s ring was full: 2 of its pieces dropped for last-run.log",
              f"[LOG] thread {owners[0]}'s ring was full: 3 of its pieces dropped for xbox_kernel.log",
              f"[LOG] thread {owners[1]}'s ring was full: 4 of its pieces dropped for xbox_kernel.log",
          ], repr(reports))
    check("destinations: total and reporting window count every drop once",
          "dropped 9" in out and "; 9 dropped;" in text, out)
    check("destinations: only the overflow pieces are missing",
          kernel.is_file() and kernel.stat().st_size == 0 and "lost stderr" not in text
          and lines_of(text).count(" " * 1000) == 512)

    # sync
    out, text, _ = run(exe, work, "sync", "{log}")
    check("sync: nothing written while the logger is held, all once it returns",
          "before 0" in out and "after 4000" in out, out.strip())

    # crash
    for case in ("crash", "crash_busy"):
        out, text, _ = run(exe, work, case, expect_exit=None)
        lines = lines_of(text)
        crash_at = lines.index("[CRASH] the handler's line") if "[CRASH] the handler's line" in lines else -1
        check(f"{case}: the handler records severity after shutdown",
              crash_at >= 0 and "@E [CRASH] the handler's line" in text, text[-500:])
        before = lines[:crash_at] if crash_at >= 0 else lines
        last = "[C] the last line before the fault"
        check(f"{case}: the last line before the fault is before the handler's", last in before)
        per = {}
        for l in lines:
            m = re.fullmatch(r"\[C\] (\d) (\d+)", l)
            if m:
                per.setdefault(int(m.group(1)), []).append(int(m.group(2)))
        if case == "crash":
            check("crash: every thread's 1,000 lines before the handler's",
                  sorted(per) == [0, 1, 2, 3] and all(v == list(range(1000)) for v in per.values())
                  and all(l in before for l in ("[C] 3 999", "[C] 0 999")),
                  ", ".join(f"thread {t}: {len(v)}" for t, v in per.items()))
        else:
            def first_wrong(v):
                return next((f"{i - 1} then {x}" for i, x in enumerate(v) if x != i), "none")
            check("crash_busy: each thread's lines from its first, in order, none missing",
                  sorted(per) == [0, 1, 2, 3] and all(v == list(range(len(v))) for v in per.values()),
                  ", ".join(f"thread {t}: {len(v)}, the first out of place {first_wrong(v)}"
                            for t, v in sorted(per.items()))
                  + f"; dropped: {re.findall(r'of its pieces dropped', text) or 'none said'}")

    # exit
    for case in ("exit", "exit_now"):
        out, text, _ = run(exe, work, case)
        lines = lines_of(text)
        n = len([l for l in lines if re.fullmatch(r"\[C\] [01] \d+", l)])
        check(f"{case}: every line written", n == 2000 and "[C] the last line before the exit" in lines,
              f"{n} of 2000")
        if case == "exit_now":
            check("exit_now: a line after recomp_log_end comes after them",
                  "[C] after recomp_log_end" in lines
                  and lines.index("[C] after recomp_log_end") > lines.index("[C] the last line before the exit"))

    # limits
    out, text, _ = run(exe, work, "limits")
    lines = lines_of(text)
    first = [l for l in lines if l.startswith("[FIRST]")]
    check("limits: RECOMP_LOG_FIRST, 3 of 10", first == ["[FIRST] 0", "[FIRST] 1", "[FIRST] 2"], repr(first))
    every = [l for l in lines if l.startswith("[EVERY]")]
    held = [int(x) for x in re.findall(r"\[LOG\] (\d+) more like the next held back, one each 100 ms", text)]
    calls = int(re.search(r"calls (\d+)", out).group(1))
    check("limits: RECOMP_LOG_EVERY, the held back said before the next",
          len(every) >= 2 and len(held) == len(every) - 1 and len(every) + sum(held) <= calls
          and every[0] == "[EVERY] 0",
          f"{len(every)} written, {held} held back, {calls} calls")
    if not sanitizer:
        check("limits: RECOMP_LOG_EVERY, one each 100 ms over 450 ms", 4 <= len(every) <= 6, repr(every))

    # report
    out, text, _ = run(exe, work, "report")
    lines = lines_of(text)
    reporters = [i for i, l in enumerate(lines) if l.startswith("[REPORTER]")]
    report_line = next((i for i, l in enumerate(lines) if l.startswith("[LOG] the last")), -1)
    check("report: exact counters, one header, one reset",
          "@I{sample total=18446744073709551615 taken=9} [TEST] one line\n" in text.replace("\r\n", "\n")
          and "@I{logger lines=" in text, text[:700])
    check("report: four functions taken, a fifth refused", "taken 4" in out, out.strip())
    check("report: each called once, before the [LOG] line",
          [lines[i] for i in reporters] == ["[REPORTER] a"] + ["[REPORTER] b"] * 3
          and report_line > max(reporters, default=report_line),
          repr([lines[i] for i in reporters]) + f", the [LOG] line at {report_line}")

    # reuse
    out, text, _ = run(exe, work, "reuse")
    rings = int(re.search(r"rings (\d+)", out).group(1))
    got = [l for l in lines_of(text) if l.startswith("[R] ")]
    check("reuse: 40 threads' lines", got == [f"[R] {i}" for i in range(40)], f"{len(got)} lines")
    check("reuse: their rings given back (main's, the logger's and one more)", rings <= 3, f"{rings} rings")

    # direct
    out, text, _ = run(exe, work, "direct", "{log}")
    check("direct: written before the call returns", "seen 1" in out, out.strip())
    check("direct: one header per record", "@W [TEST] split 42\n@E:TEST plain\n" in text.replace("\r\n", "\n"), text)
    check("direct: the log says so", lines_of(text)[0].startswith("[LOG] each line written at once"),
          lines_of(text)[0])

    # bytes
    a_file, b_file = work / "kernel-start.log", work / "kernel-plain.log"
    out_a, text_a, log_a = run(exe, work, "bytes", "start", str(a_file))
    out_b, text_b, log_b = run(exe, work, "bytes", "plain", str(b_file))
    raw_a, raw_b = log_a.read_bytes(), log_b.read_bytes()
    first_line = raw_a.index(b"\n") + 1   # the [LOG] line the rings' run starts with
    check("bytes: the log's bytes the same either way", raw_a[first_line:] == raw_b,
          f"{len(raw_a) - first_line} and {len(raw_b)} bytes")
    check("bytes: the file's bytes the same either way",
          a_file.read_bytes() == b_file.read_bytes() and a_file.read_bytes().count(b"[K]") == 100)
    if os.name == "nt":
        check("bytes: CR LF on Windows, as fprintf writes", b"\r\n" in raw_b and b"\r\n" in raw_a
              and b"\r\r" not in raw_a and a_file.read_bytes().count(b"\r\n") == 100)

if failures:
    sys.exit(f"recomp_log: {len(failures)} failed: {', '.join(failures)}")
print("recomp_log: all cases pass")
