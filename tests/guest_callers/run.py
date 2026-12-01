"""Compile src/kernel/guest_callers.c and read the guest's callers from a
stack and a code the test writes (test_main.c), then check the lines its log
gives. Requires GCC on PATH, including MinGW on Windows.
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
cc = shlex.split(os.environ.get("CC", "gcc"))
sources = ["tests/guest_callers/test_main.c", "src/kernel/guest_callers.c", "src/platform/recomp_log.c",
           "src/platform/switches.c"]
flags = ["-pthread"]   # switches.c's pthread_once
if os.name != "nt":
    sources.append("src/platform/win32_compat.c")

with tempfile.TemporaryDirectory(prefix="guest_callers-") as directory:
    exe = str(pathlib.Path(directory) / "guest_callers.exe")
    subprocess.run(cc + ["-O2", "-std=gnu11", "-Wall", "-Wextra", *flags,
                         "-Isrc", "-Isrc/platform", "-Isrc/kernel",
                         *sources, "-lm", "-o", exe], cwd=root, check=True)
    try:
        run = subprocess.run([exe], capture_output=True, text=True, timeout=120)
    except subprocess.TimeoutExpired:
        sys.exit("guest_callers: no end in 120 s")
text = run.stdout + run.stderr
print(text, end="")
if run.returncode != 0 or "guest_callers: all cases pass" not in text:
    sys.exit(f"guest_callers: exit {run.returncode}")

found = re.search(r"after call rel32 (\w{8}), call \[abs32\] (\w{8}), call \[eax\+8\] (\w{8}), "
                  r"call \[eax\*4\+abs32\] (\w{8})", text)
if not found:
    sys.exit("guest_callers: no addresses line")
rel32, abs32, eax8, sib = found.groups()
log = text.split("guest_callers: the log, all\n", 1)[-1].split("guest_callers: the log, end\n", 1)[0]
want = (f"    [esp+8   ] 0x{abs32}\n"
        f"    [esp+12  ] 0x{eax8}\n"
        f"    [esp+16  ] 0x{rel32}\n"
        f"    [esp+160 ] 0x{sib}\n"
        "guest_callers: the log, most 2\n"
        f"    [esp+8   ] 0x{abs32}\n"
        f"    [esp+12  ] 0x{eax8}\n")
if log != want:
    sys.exit(f"guest_callers: the log's lines are\n{log}\nnot\n{want}")
print("guest_callers: the log's lines are right")
