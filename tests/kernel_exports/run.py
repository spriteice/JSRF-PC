"""Compare the kernel's compiled routing and policy switches with the XBE
parser for the whole export directory, including holes and both boundaries.
"""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(root))
from tools.xbe_parser.kernel_exports import EXPORTS

flags = {"K_BLOCK": 1, "K_LOG_WAIT": 2, "K_LOG_SIGNAL": 4,
         "K_LEAF": 8, "K_STALL_ONLY": 16, "K_SPIN": 32}


def expected(ordinal):
    entry = EXPORTS.get(ordinal)
    if entry is None:
        return "-", 0, 1, False, 0, -1
    pop = entry.arg_bytes
    if entry.convention == "FASTCALL":
        pop = max(0, pop - 8)
    if entry.convention == "CDECL":
        pop = 0
    return (entry.name if entry.bridged else "-", pop, int(entry.is_data),
            entry.storage is not None, sum(flags[f] for f in entry.flags), entry.timeout_arg)


cc = shlex.split(os.environ.get("CC", "gcc"))
with tempfile.TemporaryDirectory(prefix="kernel_exports-") as directory:
    exe = str(Path(directory) / "exports.exe")
    subprocess.run(cc + ["-std=gnu11", "-O2", "-Wall", "-Wextra", "-Isrc", "-Isrc/platform",
                         "tests/kernel_exports/test_main.c", "-o", exe], cwd=root, check=True)
    run = subprocess.run([exe], capture_output=True, text=True, timeout=30)
    if run.returncode:
        sys.exit(f"kernel_exports: exit {run.returncode}\n{run.stderr}")
    lines = run.stdout.splitlines()
    if len(lines) != 380:
        sys.exit(f"kernel_exports: expected 380 results, got {len(lines)}")
    addresses = set()
    for ordinal, line in enumerate(lines):
        number, name, pop, unknown, data, policy, timeout = line.split()
        actual = name, int(pop), int(unknown), bool(int(data)), int(policy), int(timeout)
        if int(number) != ordinal or actual != expected(ordinal):
            sys.exit(f"kernel_exports: ordinal {ordinal}, {line}, expected {expected(ordinal)}")
        if int(data):
            if int(data) in addresses:
                sys.exit(f"kernel_exports: duplicate data address {data} at ordinal {ordinal}")
            addresses.add(int(data))
    print("kernel_exports: all 378 slots and both boundaries agree")
