"""Check the raw video and audio settings through the guest kernel bridge."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
cc = shlex.split(os.environ.get("CC", "gcc"))
with tempfile.TemporaryDirectory(prefix="kernel_settings-") as directory:
    exe = str(Path(directory) / "settings.exe")
    subprocess.run(cc + ["-std=gnu11", "-O2", "-Wall", "-Wextra", "-Isrc", "-Isrc/platform",
                         "-DSTAND_IN_XBOX_MEMORY_LAYOUT", "tests/common/kernel_stand_ins.c",
                         "tests/kernel_settings/test_main.c", "src/kernel/kernel_xbox.c",
                         "-o", exe], cwd=root, check=True)
    subprocess.run([exe], check=True, timeout=30)
