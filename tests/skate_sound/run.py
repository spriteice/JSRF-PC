"""Drive simultaneous pushes through the production guest overrides."""
import os
import pathlib
import subprocess
import sys
import tempfile

here = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(here.parent))
import override_test  # noqa: E402

with tempfile.TemporaryDirectory(prefix="skate_sound-") as directory:
    exe = pathlib.Path(directory) / "test.exe"
    override_test.build(exe, here / "test_main.c", "skate_sound.c")
    base = {k: v for k, v in os.environ.items()
            if k not in ("RECOMP_APU_STATS", "JSRF_SKATE_OVERLAP")}
    for enabled in (False, True):
        for stats in (False, True):
            env = base.copy()
            if enabled:
                env["JSRF_SKATE_OVERLAP"] = "1"
            if stats:
                env["RECOMP_APU_STATS"] = "1"
            run = subprocess.run([exe], env=env, capture_output=True, text=True, timeout=30)
            log = run.stderr
            expected = "overlap=1 copy=3" if enabled else "status=00000001 hr=00000000 overlap=0 copy=0"
            if (run.returncode or "[CHECK]" in log or
                    (stats and ("push req=42" not in log or expected not in log)) or (not stats and log)):
                sys.exit(f"overlap={enabled} stats={stats} exit={run.returncode}\n{log}")
print("skate_sound: all cases pass")
