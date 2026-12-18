"""Pace the APU's frame thread against a device, without the APU.

Links the APU's frame thread and its pacing, src/apu/apu_pacing.c, and the
output's ring with its fake sink (a thread that pulls 512 frames every 10.7
ms, as the device does), src/apu/apu_ring.c, with the Win32 layer they run
on, src/platform/win32_compat.c. test_main.c is the rest of the APU, with
the work left out, and runs mcpx_apu_frame_thread as the engine does for
three seconds, with the ring (the default) and on the wall clock (the
argument "wall": no ring, as with XAudio2). The link wraps
SleepConditionVariableCS (--wrap), so the test notes the waits throttle
asks for. The voice processor must make its frames at 48 kHz, close
together: DirectSound waits for the next one each time it restarts a
sound. With the ring, the device must never run dry. And with the ring
muted (the argument "mute", xa2_set_mute, as Audio > Mute): the same
pacing, the device still taking every frame from the ring, and given
silence in their place, where without it, it is given what was sent (the
fake sink's RECOMP_APU_SINK_RAW).

A stall of the machine is set aside and counted apart, with the tenth of a
second after it (test_main.c says how one is told from the pacing): known
bug 22 was a container stalling for 44 to 90 ms, about one run in six, and
the test failing on that one gap. So each case runs twice: as it is, and
with the whole test stopped for STALL_S twice (SIGSTOP, as a container
stops it), which must be set aside and leave the same pacing. A case may
set aside MACHINE_STALLS more than it was stopped for, and no more: lost
time that this thread didn't ask for is the machine's only now and then.
A sixth case must fail: with the argument "hold", another thread takes the
APU's lock for 30 ms once a second, as a game thread's long register write
would, and that block inside the pacing must not pass as the machine's.
For each gap set aside, the test prints the time throttle waited beside
the time it asked for. POSIX only (the fake sink is pthreads'); requires
GCC on PATH, and a linker that wraps (GNU ld or lld). Built as C 11 with GNU
extensions (gnu11) and the engine's warnings, as CMake builds the engine;
test_main.c also with -Werror.
CC, when set, is the compiler instead of gcc.
Runs on: Linux
Runs alone: threads, timing
"""
import os
import pathlib
import re
import shlex
import signal
import subprocess
import sys
import tempfile
import time

if os.name == "nt":
    print("apu_pacing: skipped, POSIX only")
    sys.exit(77)   # skipped (tests/run_all.py)

root = pathlib.Path(__file__).resolve().parents[2]
cc = shlex.split(os.environ.get("CC", "gcc"))
# Under the thread sanitizer (tests/run_all.py --tsan sets TEST_SANITIZER),
# which slows every access, the timings aren't checked.
sanitizer = os.environ.get("TEST_SANITIZER")

STALL_S = 0.07          # how long the test is stopped: bug 22's were 44 to 90 ms
STALL_AT = (1.0, 2.0)   # seconds into its three, after the half second it warms up in
MEASURED_S = 1.25       # at least this much of the 2.5 s left to measure
MACHINE_STALLS = 1      # set aside in a run at most, besides STALL_AT's: bug 22's had one


def run_case(exe, args, env, stalled):
    """The test's exit code and what it printed; when stalled, stopped whole
    for STALL_S at each of STALL_AT."""
    process = subprocess.Popen([exe] + args, env=env, stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, text=True)
    start = time.monotonic()
    for at in STALL_AT if stalled else ():
        time.sleep(max(0.0, start + at - time.monotonic()))
        process.send_signal(signal.SIGSTOP)
        try:
            time.sleep(STALL_S)
        finally:
            process.send_signal(signal.SIGCONT)
    try:
        text = process.communicate(timeout=60)[0]
    except subprocess.TimeoutExpired:
        process.kill()
        raise
    return process.returncode, text


def faults(args, stalled, stalls, measured, rate, wait, p99, under):
    """Why the case fails the pacing's checks, if it does: one line each."""
    found = []
    if stalled and stalls < len(STALL_AT):
        found.append(f"stopped {len(STALL_AT)} times for {STALL_S * 1000:.0f} ms, "
                     f"and {stalls} set aside")
    allowed = MACHINE_STALLS + (len(STALL_AT) if stalled else 0)
    if stalls > allowed:
        found.append(f"{stalls} stalls set aside, more than {allowed}: lost time that "
                     f"many times is the pacing's, not the machine's")
    if measured < MEASURED_S:
        found.append(f"the machine stalled {stalls} times, and only {measured} s of the "
                     f"pacing could be measured")
    # 48 kHz in frames of 32 samples
    if abs(rate - 1500) > 30:
        found.append(f"{rate:.0f} frames a second, not 1500")
    # the waits are whole milliseconds: a frame or two at each
    if wait > 1.0 or p99 > 2.5:
        found.append(f"frames too far apart ({wait:.2f} ms to the next on average, "
                     f"99% of gaps under {p99:.2f} ms)")
    if args != ["wall"] and under:
        found.append(f"the device ran dry {under} times")
    return found


CASES = (("ring", [], False), ("wall clock", ["wall"], False),
         ("ring, muted", ["mute"], False),
         ("ring, the machine stalled", [], True),
         ("wall clock, the machine stalled", ["wall"], True),
         # must fail: another thread holds the APU's lock inside the pacing
         ("ring, the lock held", ["hold"], False))

with tempfile.TemporaryDirectory(prefix="apu_pacing-") as directory:
    exe = str(pathlib.Path(directory) / "test")
    test_o = str(pathlib.Path(directory) / "test_main.o")
    flags = ["-O2", "-std=gnu11", "-Wall", "-Wextra", "-pthread"]
    # test_main.c with -Werror; the engine's headers it takes as the system's,
    # as their own warnings are the engine's (CI counts them)
    subprocess.run(cc + flags + ["-Werror", "-isystem", "src", "-isystem", "src/apu", "-c",
                                 "tests/apu_pacing/test_main.c", "-o", test_o],
                   cwd=root, check=True)
    command = cc + flags + ["-Isrc", "-Isrc/apu", test_o, "src/apu/apu_pacing.c", "src/apu/apu_ring.c",
               "src/platform/win32_compat.c", "src/platform/recomp_log.c",
               "src/platform/switches.c", "-Wl,--wrap=SleepConditionVariableCS",
               "-lm", "-o", exe]
    subprocess.run(command, cwd=root, check=True)
    subprocess.run([exe, "periods"], check=True, timeout=10)
    raw = pathlib.Path(directory) / "sink.raw"
    for name, args, stalled in CASES:
        control = args == ["hold"]
        env = {k: v for k, v in os.environ.items()
               if k not in ("RECOMP_APU_RING_MS", "RECOMP_APU_SINK_RAW", "RECOMP_APU_STATS")}
        if args in ([], ["mute"]) and not stalled:
            env["RECOMP_APU_SINK_RAW"] = str(raw)    # what the device was given
        code, text = run_case(exe, args, env, stalled)
        if code != 0:
            raise SystemExit(f"apu_pacing {name}: exit {code}\n{text}")
        if "RECOMP_APU_SINK_RAW" in env:
            given = raw.read_bytes()
            sound = given.count(0) < len(given)
            if len(given) < 48000 * 4 or sound == (args == ["mute"]):
                raise SystemExit(f"apu_pacing {name}: the device was given {len(given)} bytes, "
                                 f"{'not ' if sound else ''}all silence")
        stalls, measured = re.search(r"stalls of the machine set aside: (\d+), .*; ([\d.]+) s measured",
                                     text).groups()
        rate = float(re.search(r"frames a second: (\d+)", text).group(1))
        wait = float(re.search(r"wait for the next frame: ([\d.]+) ms", text).group(1))
        p99 = float(re.search(r"gaps: 99% under ([\d.]+) ms", text).group(1))
        under = int(re.search(r"underruns after the first half second: (\d+)", text).group(1))
        print(f"apu_pacing {name}:", "; ".join(text.splitlines()))
        if sanitizer:
            continue
        found = faults(args, stalled, int(stalls), float(measured), rate, wait, p99, under)
        if control and not found:
            raise SystemExit(f"apu_pacing {name}: passed, so a lock held inside the pacing "
                             f"would be set aside as the machine's")
        if control:
            print(f"apu_pacing {name}: failed, as it must:", "; ".join(found))
        elif found:
            raise SystemExit(f"apu_pacing {name}: " + "; ".join(found))
print("apu_pacing: all six cases ran; timings not checked under the sanitizer" if sanitizer
      else "apu_pacing: all six cases pass")
