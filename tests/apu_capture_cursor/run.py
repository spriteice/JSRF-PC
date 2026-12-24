"""A capture's voices show where they play, not where the resampler has read to.

The resampler reads a voice's source 128 frames at a time, and the voice's
buffer offset, which DirectSound gives the game as its play cursor, moved by
as much at once, up to 128 frames past the frame being played. CRI times its
decoding by that cursor, and starts a stopped stream again from it, so each
stop and start of the music skipped the frames in hand and left its decoding
further ahead: a play compared step by step with another build's drifted from
it for a reason the Xbox didn't have. In a reference capture the offset is now
the frame the voice plays next (src/apu/apu_vp.c, voice_show_played).

test_main.c plays voices of its own through src/apu/apu_vp.c, a frame at a
time, at 44.1 kHz's pitch, an octave up and an octave down. In a capture a
looping voice's offset must be the frames played times the step, wrapped into
its loop, after every frame; stopped and started again from its offset many
times it must have skipped none; one the game moves goes on from there; and
one that doesn't loop ends in the frame its last source frame plays. Out of a
capture the offset still moves by 128 frames, as every release's does. Each
capture case fails without the fix.

Requires GCC on PATH, including MinGW on Windows.
CC, when set, is the compiler instead of gcc.
"""
import os
import pathlib
import shlex
import subprocess
import sys
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
here = root / "tests/apu_capture_cursor"
cc = shlex.split(os.environ.get("CC", "gcc")) + ["-std=gnu11", "-O2"]
env = {k: v for k, v in os.environ.items() if not k.startswith("RECOMP_APU_")}

with tempfile.TemporaryDirectory(prefix="apu_capture_cursor-") as directory:
    exe = pathlib.Path(directory) / "test.exe"
    command = cc + ["-Isrc/apu", "-Isrc", here / "test_main.c", "src/apu/apu_core.c",
                    "src/apu/apu_vp.c", "src/apu/apu_dsp.c", "src/apu/apu_channels.c",
                    "src/apu/apu_gpfx.c", "-o", exe]
    if sys.platform == "win32":
        command += ["-lwinmm"]
    else:
        command += ["src/platform/win32_compat.c", "-lm", "-lpthread"]
    subprocess.run(command, cwd=root, check=True)
    ok = True
    for case in ("loop", "restart", "moved", "end", "play"):
        run = subprocess.run([exe, case], env=env, capture_output=True, text=True)
        print(f"{'FAIL' if run.returncode else 'ok  '}  {case}")
        if run.returncode:
            print(run.stdout + run.stderr)
            ok = False
    if not ok:
        sys.exit(1)
