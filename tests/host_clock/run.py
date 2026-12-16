"""Drive the platform clock and the logger's deadlines with fixed OS readings.

No sleep or tolerance for scheduler delays. Both systems use the production
header and the complete logger, with the counter supplied by test_main.c.
Runs alone: timing
"""
import os
import pathlib
import shlex
import subprocess
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
cc = shlex.split(os.environ.get("CC", "gcc"))

with tempfile.TemporaryDirectory(prefix="host_clock-") as directory:
    exe = str(pathlib.Path(directory) / "test.exe")
    subprocess.run(cc + ["-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-pthread",
                         "-Isrc", "tests/host_clock/test_main.c", "-o", exe],
                   cwd=root, check=True)
    subprocess.run([exe], check=True, timeout=30)
