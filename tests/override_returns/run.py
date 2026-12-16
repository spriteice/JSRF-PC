"""Exercise guest returns in the complete input, menu, graffiti and runtime overrides."""
import pathlib
import subprocess
import sys
import tempfile

here = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(here.parent))
import override_test  # noqa: E402

with tempfile.TemporaryDirectory(prefix="override_returns-") as directory:
    exe = pathlib.Path(directory) / "override_returns.exe"
    override_test.build(exe, here / "test_main.c", "input.c", "graffiti.c", "menus.c",
                        "../prompt_buttons.c")
    run = subprocess.run([exe], capture_output=True, text=True, timeout=60)
    output = run.stdout + run.stderr
    print(output, end="")
    if run.returncode or "[CHECK]" in output or "override_returns: all cases pass" not in output:
        sys.exit(f"override_returns: unexpected result (exit {run.returncode})")

    probe = subprocess.run([exe, "mismatch"], capture_output=True, text=True, timeout=60)
    log = probe.stdout + probe.stderr
    expected = ["sub_001497DC left esp at 00080004, expected 00080010",
                "sub_0014A12E left esp at 00080018, expected 00080014"]
    if probe.returncode or log.count("[CHECK]") != 2 or any(log.count(msg) != 1 for msg in expected):
        sys.exit(f"override_returns: expected one diagnostic per hook (exit {probe.returncode})\n{log}")
