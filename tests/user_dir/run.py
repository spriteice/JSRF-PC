"""Compile the actual path and file layers, and see where a title's saves go.

Takes src/kernel/kernel_path.c and kernel_file.c as they are; only logging and
the symbolic-link table are stubbed (test_main.c). The game and save folders
are fresh temporary ones, and the user folder is left for the path layer to
make, as is the save folder's mission-saves, the folder a run started at a
mission gives after the init (xbox_path_set_user_dir).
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
cc = shlex.split(os.environ.get("CC", "gcc"))
with tempfile.TemporaryDirectory(prefix="user-dir-") as directory:
    work = pathlib.Path(directory)
    (work / "game").mkdir()
    (work / "save").mkdir()
    exe = str(work / "test.exe")
    command = cc + ["-std=gnu11", "-Isrc", "-Isrc/platform",
               "tests/user_dir/test_main.c",
               "src/platform/recomp_log.c", "src/kernel/kernel_path.c", "src/kernel/kernel_file.c", "src/platform/switches.c",
               # What kernel_file.c's bridges name of the units this test does not link.
               "tests/common/kernel_stand_ins.c", "-DSTAND_IN_XBOX_MEMORY_LAYOUT",
               "-DSTAND_IN_KERNEL_BRIDGE", "-DSTAND_IN_KERNEL_HANDLE", "-DSTAND_IN_KERNEL_APC",
               "-pthread", "-o", exe]
    if sys.platform == "win32":
        command += ["-lshell32"]
    else:
        command += ["src/platform/win32_compat.c", "-lm", "-lpthread"]
    subprocess.run(command, cwd=root, check=True)
    subprocess.run([exe, str(work / "game"), str(work / "save"), str(work / "data" / "saves")],
                   check=True, timeout=30)
