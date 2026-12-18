"""Compile the voice processor and the fold to stereo, and play one voice
through them both ways.

Takes src/apu/apu_vp.c, apu_dsp.c, apu_channels.c and apu_gpfx.c, and plays
one stereo voice into them (test_main.c), its right channel into the front
right mixbin or into the reverb send. With the fold to stereo (the default),
the device gets the mixbins: a channel sent to a bin the fold leaves out is
lost. With RECOMP_APU_MIX=xemu it gets the voice's own left and right, as
xemu plays them with Use DSP off, wherever they are sent, and the same on
every frame. Then "lock": a frame must wait while another thread has the
voice locked, and mix it as that thread left it. Then "hrtf": a mono 3D
voice whose HRTF setting places it on the left, the right ear's taps a
quarter the size of the left's, with its submixes in DirectSound's order.
With RECOMP_APU_GPFX=1 it's placed from that setting, so the right side is
down by three quarters of a quarter's 12 dB, 9 dB, and the left is as loud
as with no setting; without, both sides have it alike. Requires GCC on
PATH, including MinGW on Windows.
CC, when set, is the compiler instead of gcc.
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
full = "left 16383, right -8191"
cases = {
    ("fold", 1): full,
    ("fold", 10): "left 16383, right 0",
    ("xemu", 1): full,
    ("xemu", 10): full,
}
failed = 0
with tempfile.TemporaryDirectory(prefix="apu_mix-") as directory:
    exe = str(pathlib.Path(directory) / "test.exe")
    command = cc + ["-std=gnu11", "-Isrc/apu", "-Isrc",
               "src/platform/recomp_log.c", "src/apu/apu_vp.c", "src/apu/apu_dsp.c",
               "src/apu/apu_channels.c", "src/apu/apu_gpfx.c",
               "tests/apu_mix/test_main.c", "src/platform/switches.c", "-pthread",
               "-o", exe]
    if sys.platform != "win32":
        command += ["src/platform/win32_compat.c", "-lm", "-lpthread"]
    subprocess.run(command, cwd=root, check=True)
    env = {k: v for k, v in os.environ.items()
           if not k.startswith("RECOMP_APU_") and k != "RECOMP_MUTE"}
    subprocess.run([exe, "ends"], env=env, check=True, timeout=60)
    subprocess.run([exe, "stop"], env=env, check=True, timeout=60)
    subprocess.run([exe, "reuse"], env=env, check=True, timeout=60)
    capture = pathlib.Path(directory) / "mix.raw"
    subprocess.run([exe, "capture"], env=dict(env, RECOMP_APU_WAV=str(capture)), check=True, timeout=60)
    pcm = capture.read_bytes()
    if len(pcm) != 100 * 32 * 4 or pcm[-4:] != bytes.fromhex("ff 3f 01 e0"):
        raise SystemExit("apu_mix: capture length or final stereo sample differs")
    for (mix, right_bin), want in cases.items():
        run_env = dict(env, RECOMP_APU_MIX=mix) if mix == "xemu" else env
        run = subprocess.run([exe, str(right_bin)], env=run_env, capture_output=True,
                             text=True, timeout=60)
        ok = run.returncode == 0 and f"bin {right_bin}: {want}" in run.stdout
        print(f"{mix}, right channel into bin {right_bin}: "
              f"{'ok' if ok else 'FAILED'} ({run.stdout.strip() or run.returncode})")
        failed += not ok
    run = subprocess.run([exe, "lock"], env=env, capture_output=True, text=True,
                         timeout=60)
    ok = (run.returncode == 0 and "the frame waited for the unlock" in run.stdout
          and "bin 1 -0.2500, bin 10 0.0000" in run.stdout)
    print(f"lock: {'ok' if ok else 'FAILED'} ({run.stdout.strip() or run.returncode})")
    failed += not ok
    for switch, want in (({"RECOMP_APU_GPFX": "1"}, "hrtf: left 9788, right 3460"),
                         ({}, "hrtf: left 9788, right 9788")):
        run = subprocess.run([exe, "hrtf"], env=dict(env, **switch), capture_output=True,
                             text=True, timeout=60)
        ok = run.returncode == 0 and want in run.stdout
        print(f"hrtf, {'switch on' if switch else 'switch off'}: {'ok' if ok else 'FAILED'}"
              f" ({run.stdout.strip() or run.returncode})")
        failed += not ok
if failed:
    raise SystemExit(f"apu_mix: {failed} case(s) failed")
print("apu_mix: all cases pass")
