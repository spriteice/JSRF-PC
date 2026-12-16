"""Compile the game thread's wait for a fence and drive it without the game.

Builds the push buffer's fences, src/kernel/nv2a_pb_fence.c, into
test_main.c (which reads the unit's own counts), with
src/platform/win32_compat.c's events (and src/platform/host_info.c's clock,
which the long waits' note reads), against a GPU thread that writes fences
the way the executor does (test_main.c, which is also the rest of the
engine the unit calls). Run once as it ships and once with
RECOMP_FENCE_WAIT=0. The wrapper program links gpu.c and runtime.c and
drives sub_00191440 through the real distance hook and guest_call_cdecl.
test_wrapper.c supplies the game calls, fence wait and long-wait clock.
Requires GCC or CC and nm. win32_compat.c is the Linux side.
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
    print("fence_wait: skipped, POSIX only")
    sys.exit(77)   # skipped (tests/run_all.py)

root = pathlib.Path(__file__).resolve().parents[2]
cc = shlex.split(os.environ.get("CC", "gcc"))
here = root / "tests/fence_wait"
sys.path.insert(0, str(here.parent))
import override_test  # noqa: E402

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
    override_test.build(wrapper_exe, here / "test_wrapper.c", "gpu.c")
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
        if name == "wrapper" and "[CHECK]" in text:
            sys.exit("fence_wait wrapper: unexpected runtime diagnostic")
        if run.returncode != 0 or want not in text:
            sys.exit(f"fence_wait {name}: exit {run.returncode}")
print("fence_wait: all three runs pass")
