"""A capture's guest waiting for a stopped voice to retire (T36's deadlock).

In a reference capture the APU makes frames only at the end of each pass, on
the game thread. CRI's mwSndStop, on a vertical-blank thread, stops a
DirectSound buffer and polls until DirectSound's interrupt handler retires its
voice, which needs the voice processor's next frame to report it idle: the
two waited for each other. Now a guest VOICE_OFF asks for an early frame at
the stopping thread's next IRQL drop below DISPATCH_LEVEL
(src/kernel/kernel_bridge.c, bridge_KfLowerIrql), made out of the pass in
progress (src/apu/apu_core.c, apu_capture_early_frame), and the interrupt it
raises is taken on that thread.

test_main.c builds src/apu/apu_core.c with the voice processor it links, as
tests/apu_debug_line does, against voice memory of its own: a voice linked in
a list and stopped makes one early frame that traps the front end with
SE2FE_IDLE_VOICE for that voice and asks for the interrupt; another thread
can't take the request; two voices take two frames; the held frames come out
first, in order, after the part frame the previous pass left, and every pass
writes exactly its samples, a frame behind (a ramp from the software mixer
marks each one), and leaves exactly the frames made whose time has passed;
the stream is the same twice; with no VOICE_OFF, no idle voice, the counter
off, the front end trapped or the idle-voice trap off, no frame is made. Two
runs of their own: an idle report due with no whole frame left in the pass
fails the capture at once, and so does a pass that isn't the one after the
last. test_bridge.c compiles bridge_KfLowerIrql, cut from kernel_bridge.c
unchanged, against stand-ins: it asks for frames only on a drop from
DISPATCH_LEVEL or above to below it, takes the interrupt once per frame while
one is pending, and isn't re-entered from the handler, which lowers IRQL
itself. Each fails without the fix.

Requires GCC on PATH, including MinGW on Windows.
CC, when set, is the compiler instead of gcc.
"""
import os
import pathlib
import re
import shlex
import subprocess
import sys
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
here = root / "tests/apu_capture_stop"
cc = shlex.split(os.environ.get("CC", "gcc")) + ["-std=gnu11", "-O2"]
env = {k: v for k, v in os.environ.items() if not k.startswith("RECOMP_APU_")}
bridge = (root / "src/kernel/kernel_bridge.c").read_text(encoding="utf-8")
kernel = (root / "src/kernel/kernel.h").read_text(encoding="utf-8")


def define(source, name):
    return re.search(r"^#define " + name + r"\b.*$", source, re.M).group() + "\n"


def check(label, command, error=None):
    run = subprocess.run(command, env=env, capture_output=True, text=True)
    ok = run.returncode == (1 if error else 0)
    if error:
        ok = ok and run.stderr.endswith(error + "\n")
    print(f"{'ok  ' if ok else 'FAIL'}  {label}")
    if not ok:
        print(f"exit {run.returncode}\n{run.stdout}{run.stderr}")
    return ok


with tempfile.TemporaryDirectory(prefix="apu_capture_stop-") as directory:
    tmp = pathlib.Path(directory)
    start = bridge.index("static void bridge_KfLowerIrql(void)\n{")
    lower = bridge[start:bridge.index("\n}", start) + 2]
    (tmp / "lower.h").write_text(
        define(bridge, "APU_VECTOR")
        + "".join(define(kernel, level) for level in ("PASSIVE_LEVEL", "APC_LEVEL", "DISPATCH_LEVEL"))
        + lower + "\n", encoding="utf-8")
    irq = tmp / "bridge.exe"
    subprocess.run(cc + ["-I", tmp, here / "test_bridge.c", "-o", irq], cwd=root, check=True)
    ok = check("IRQL drops and same-thread interrupts", [irq])

    apu = tmp / "apu.exe"
    command = cc + ["-Isrc/apu", "-Isrc", here / "test_main.c", "src/apu/apu_core.c",
                    "src/apu/apu_vp.c", "src/apu/apu_dsp.c", "src/apu/apu_channels.c",
                    "src/apu/apu_gpfx.c", "-o", apu]
    if sys.platform == "win32":
        command += ["-lwinmm"]
    else:
        command += ["src/platform/win32_compat.c", "-lm", "-lpthread"]
    subprocess.run(command, cwd=root, check=True)
    first, second = tmp / "first.pcm", tmp / "second.pcm"
    if check("idle traps, held frames and pass boundaries", [apu, first]):
        if not check("second run", [apu, second]) or first.read_bytes() != second.read_bytes():
            sys.exit("apu_capture_stop: the two PCM streams differ")
    else:
        ok = False
    ok &= check("whole-frame budget including the previous pass's tail", [apu, first, "budget"],
                "budget full\n[CAPTURE] tick 2: idle voice report due but no whole APU frame fits")
    ok &= check("nonconsecutive pass", [apu, first, "skip"],
                "[CAPTURE] tick 2: nonconsecutive audio pass")
    if not ok:
        sys.exit(1)
