"""Exercise the skip prompt display-set hold and its guest call stack (bug 87)."""
import pathlib
import subprocess
import sys
import tempfile

here = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(here.parent))
import override_test  # noqa: E402

with tempfile.TemporaryDirectory(prefix="display_hold-") as directory:
    exe = pathlib.Path(directory) / "display_hold.exe"
    override_test.build(exe, here / "test_main.c", "prompts.c")
    # A game call and a runtime call outside the fixture must each identify
    # themselves. A crash or a successful no-op would hide a bad dependency.
    for mode, name in [("measure", "sub_0003D750_gen"), ("draw", "photo_draw")]:
        probe = subprocess.run([exe, mode], capture_output=True, text=True, timeout=60)
        if probe.returncode != 1 or f"unexpected call: {name}" not in probe.stderr.splitlines():
            sys.exit(f"display_hold: expected a named failure for {name}, "
                     f"got exit {probe.returncode}\n{probe.stdout}{probe.stderr}")
    run = subprocess.run([exe], capture_output=True, text=True, timeout=60)
    text = run.stdout + run.stderr
    print(text, end="")
    if "[CHECK]" in text:
        sys.exit("display_hold: unexpected runtime diagnostic")
    if run.returncode != 0 or "display_hold: all cases pass" not in text:
        sys.exit(f"display_hold: exit {run.returncode}")
