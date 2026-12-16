"""Exercise the camera hooks and widescreen boost haze with synthetic vertices."""
import pathlib
import subprocess
import sys
import tempfile

here = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(here.parent))
import override_test  # noqa: E402

with tempfile.TemporaryDirectory(prefix="boost_haze-") as directory:
    exe = pathlib.Path(directory) / "boost_haze.exe"
    override_test.build(exe, here / "test_main.c", "camera.c", "widescreen.c")
    try:
        run = subprocess.run([exe], capture_output=True, text=True, timeout=60)
    except subprocess.TimeoutExpired:
        sys.exit("boost_haze: no end in 60 s")
    text = run.stdout + run.stderr
    print(text, end="")
    if "[CHECK]" in text:
        sys.exit("boost_haze: unexpected runtime diagnostic")
    if run.returncode != 0 or "boost_haze: all cases pass" not in text:
        sys.exit(f"boost_haze: exit {run.returncode}")
