"""Run the production thread_start_memory test consecutively on one hosted runner."""
import os
import pathlib
import platform
import subprocess
import sys

TEST = pathlib.Path(__file__).resolve().parents[2] / "tests/thread_start_memory/run.py"
RUNS = 20


def check(sha):
    label = f"thread_start_memory {platform.system()} {sha}"
    # gcc on Linux, llvm-mingw's gcc.exe on Windows, as in the engine suite.
    env = dict(os.environ, CC="gcc", TEST_NO_SKIPS="1")
    for n in range(1, RUNS + 1):
        print(f"{label} run {n}/{RUNS}", flush=True)
        # Call the test directly so even a declared skip or known failure is fatal.
        result = subprocess.run([sys.executable, str(TEST)], env=env, timeout=600,
                                stdout=subprocess.PIPE, text=True)
        print(result.stdout, end="", flush=True)
        lines = result.stdout.splitlines()
        if (result.returncode or len(lines) != 3
                or not lines[0].startswith("early: guest addresses ")
                or not lines[1].startswith("reverse: guest addresses ")
                or lines[2] != "thread_start_memory: all cases pass"):
            sys.exit(f"{label} stopped at {n}/{RUNS} (exit {result.returncode}, no confirmed pass)")
    print(f"{label} {RUNS}/{RUNS} consecutive passes")


if __name__ == "__main__":
    subprocess.run(["gcc", "--version"], check=True)
    check(sys.argv[1])
