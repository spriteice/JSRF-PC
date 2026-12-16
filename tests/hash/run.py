"""Check the shared hash functions against fixed byte, word and pointer vectors."""
import os
import pathlib
import shlex
import subprocess
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
cc = shlex.split(os.environ.get("CC", "gcc"))

with tempfile.TemporaryDirectory(prefix="hash-") as directory:
    exe = str(pathlib.Path(directory) / "test.exe")
    subprocess.run(cc + ["-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-Isrc",
                         "tests/hash/test_main.c", "-o", exe], cwd=root, check=True)
    subprocess.run([exe], check=True, timeout=30)
