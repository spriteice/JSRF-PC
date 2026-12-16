"""Link the GPU thread and the game's side of the pushbuffer handshake, and
drive them without the game.

Links the GPU thread, its wake (xbox_nv2a_kick and _hurry), the busy-bit
tables and the queue (RECOMP_NV2A_QUEUE), src/kernel/nv2a_device.c; the
device window's reads and writes, src/kernel/kernel_mmio.c, through
templates/runtime/recomp_types.h's window; and the walk,
src/kernel/nv2a_pb_scan.c. The executor is a stand-in in which one command
takes 30 ms (test_main.c, which is also the guest's memory). First check
who answers a flush in each mode. With the queue on, protect the register
page against any GPU access after the guest write. Then run the walk with
the queue off and on: off, KickOff's flush waits for the walk; on, the flush
is answered at the write, and DMA_GET is at each command as it runs (D3D
patches a NOP ahead of GET to be woken when the GPU reaches it, so GET must
never be behind what the walk has read). Then D3D's wait for the GPU against
the walk, and a wrap with most of a 512 KB ring behind it, all of which must
be walked. recomp_mmio_read and _write ask the NV2A's interrupt registers
first, so src/kernel/nv2a_intr.c is linked as it is too, and
src/platform/win32_compat.c, which the GPU thread and it run on: none of
these registers is one of the interrupts'. The link wraps two names
(--wrap): GetTickCount, the GPU thread's clock, which the test starts with
itself and moves on at the end to have the queue's report, with every flush
and walk of the run, and nv2a_pb_scan_report, which tells the test the
report is under way. POSIX only (the wait is pthreads');
requires GCC on PATH, and a linker that wraps (GNU ld or lld).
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
    print("nv2a_queue: skipped, POSIX only")
    sys.exit(77)   # skipped (tests/run_all.py)

root = pathlib.Path(__file__).resolve().parents[2]
cc = shlex.split(os.environ.get("CC", "gcc"))
want = {
    "flush-on": ["PFB_WBC acknowledged by guest"],
    "flush-off": ["PFB_WBC acknowledged by GPU"],
    "off": ["window: KickOff's flush in, DMA_GET in, the pushbuffer out",
            "flush with the GPU thread idle: at once",
            "flush while the GPU thread walks: after the walk"],
    "on": ["window: KickOff's flush in, DMA_GET in, the pushbuffer out",
           "flush with the GPU thread idle: at once",
           "flush while the GPU thread walks: at once",
           "commands run: 8192; DMA_GET at the command each time: yes",
           "[NV2A] queue: 3 flushes complete at the write; 2 walks, 32 KB on average, the most 32 KB at once"],
    "wake": ["wake-ups lost: 0"],
    "ring": ["commands run: 65279 of 65279; DMA_GET at the command each time: yes"],
}

# Under a sanitizer (tests/run_all.py --tsan and --asan set TEST_SANITIZER),
# which slows every access, and side by side with other jobs, as the
# sanitizer jobs run (docs/build-and-test-reference.md, CI, In the cloud),
# timing is not checked: each flush's line is checked for, but not its
# verdict (at once, after the walk, late: its wait against 5 ms and half the
# slow command's 30 ms), and the queue's counts aren't, as a slowed case can
# outlast the GPU thread's report every ten seconds, which sets them to 0.
# The runs without a sanitizer check both.
sanitizer = os.environ.get("TEST_SANITIZER")

with tempfile.TemporaryDirectory(prefix="nv2a_queue-") as directory:
    exe = str(pathlib.Path(directory) / "test")
    test_o = str(pathlib.Path(directory) / "test_main.o")
    # test_main.c with -Werror; the engine's headers it takes as the system's,
    # as their own warnings are the engine's (CI counts them)
    subprocess.run(cc + ["-O2", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-pthread",
                         "-isystem", "src", "-isystem", "src/platform", "-isystem", "src/kernel",
                         "-isystem", "templates/runtime", "-c", "tests/nv2a_queue/test_main.c",
                         "-o", test_o], cwd=root, check=True)
    # the units as the runtime builds them, with its headers and its warnings
    subprocess.run(cc + ["-O2", "-std=gnu11", "-Wall", "-Wextra", "-pthread", "-Isrc",
                         "-Isrc/platform", "-Isrc/kernel", "-Itemplates/runtime", test_o,
                         "src/kernel/nv2a_device.c", "src/kernel/kernel_mmio.c",
                         "src/kernel/nv2a_pb_scan.c", "src/kernel/nv2a_intr.c",
                         "src/platform/win32_compat.c", "src/platform/switches.c",
                         "src/platform/recomp_log.c", "-Wl,--wrap=GetTickCount",
                         "-Wl,--wrap=nv2a_pb_scan_report", "-lm", "-o", exe],
                   cwd=root, check=True)
    for name, lines in want.items():
        env = {k: v for k, v in os.environ.items()
               if k not in ("RECOMP_NV2A_QUEUE", "RECOMP_NV2A_KICK", "RECOMP_PB_SCAN")}
        env["RECOMP_PB_EXEC"] = "1"
        if name in ("off", "flush-off"):
            env["RECOMP_NV2A_QUEUE"] = "0"       # the queue is on unless set to 0
        for case in ("WAKE", "RING"):
            env.pop("QUEUE_TEST_" + case, None)
        env.pop("RECOMP_ACK_SLEEP_US", None)
        if name in ("wake", "ring"):
            env["QUEUE_TEST_" + name.upper()] = "1"
        args = ["--flush"] if name.startswith("flush-") else []
        run = subprocess.run([exe, *args], env=env, capture_output=True, text=True, timeout=60)
        text = run.stdout + run.stderr
        if run.returncode != 0:
            raise SystemExit(f"nv2a_queue {name}: exit {run.returncode}\n{text}")
        for line in lines:
            if sanitizer and line.startswith("[NV2A] queue:"):
                continue
            if sanitizer and line.startswith("flush "):
                line = line[:line.index(": ") + 2]     # the flush, not its verdict
            if line not in text:
                raise SystemExit(f"nv2a_queue {name}: no '{line}' in:\n{text}")
        print(f"queue {name}:", "; ".join(l for l in text.splitlines()
                                          if l.startswith(("PFB_WBC", "flush while", "commands run", "D3D's wait",
                                                           "a wrap"))))
print(f"nv2a_queue: all {len(want)} cases pass")
