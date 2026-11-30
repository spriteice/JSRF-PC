"""The runtime's x87 trig helpers against a model of the x87, on any host.

recomp_x87_sin, _cos, _tan and _sincos (templates/runtime/recomp_types.h)
give the values a Pentium III's FSIN, FCOS, FPTAN and FSINCOS give: above
pi/4 the x87 reduces with a 66-bit pi, and returns f(x * pi / pi66), not
libm's f(x). The conformance cases check the lifted instructions against
the host's own x87, which only an Intel host reduces that way: on an AMD
host they drop the operands above pi/4 (tools/conformance/cases.py, _trig).
This checks the helpers' values against model.py's, worked out in exact
arithmetic, so it holds on any host: every value within model.py's budget,
a third of the conformance tolerance, and NaN for inf and NaN.

test_main.c is built against recomp_types.h as the generated code is, with
the engine's flags (optimised, NDEBUG), and given model.py's vectors.
Requires GCC on PATH, including MinGW on Windows; CC, when set, is the
compiler instead.
"""
import math
import os
import pathlib
import shlex
import struct
import subprocess
import sys
import tempfile

here = pathlib.Path(__file__).resolve().parent
root = here.parents[1]
sys.path.insert(0, str(here))
import model  # noqa: E402  (tests/x87_trig/model.py)

cc = shlex.split(os.environ.get("CC", "gcc"))
flags = ["-std=gnu11", "-O2", "-DNDEBUG", "-Wall", "-Wextra",
         "-Itemplates/runtime", "-Isrc/kernel"]


def to_bits(x):
    return "%016x" % struct.unpack("<Q", struct.pack("<d", x))[0]


def from_bits(h):
    return struct.unpack("<d", struct.pack("<Q", int(h, 16)))[0]


xs = model.vectors()
special = [math.inf, -math.inf, math.nan]
with tempfile.TemporaryDirectory(prefix="x87_trig-") as directory:
    exe = str(pathlib.Path(directory) / "x87_trig.exe")
    subprocess.run(cc + [*flags, "tests/x87_trig/test_main.c", "-lm", "-o", exe],
                   cwd=root, check=True)
    try:
        run = subprocess.run([exe], input="".join(to_bits(x) + "\n" for x in xs + special),
                             capture_output=True, text=True, timeout=120)
    except subprocess.TimeoutExpired:
        sys.exit("x87_trig: no end in 120 s")
if run.returncode != 0:
    sys.exit(f"x87_trig: exit {run.returncode}\n{run.stderr}")
rows = [line.split() for line in run.stdout.splitlines()]
if len(rows) != len(xs) + len(special):
    sys.exit(f"x87_trig: {len(rows)} lines for {len(xs) + len(special)} operands")

failures, worst, tans, above = [], 0.0, 0, 0
for x, row in zip(xs + special, rows):
    if from_bits(row[0]) != x and not math.isnan(x):
        sys.exit(f"x87_trig: operand {x!r} came back as {row[0]}")
    sin, cos, tan, s, c = (from_bits(h) for h in row[1:])
    if not math.isfinite(x):
        if not all(math.isnan(v) for v in (sin, cos, tan, s, c)):
            failures.append(f"{x!r}: not NaN ({sin!r}, {cos!r}, {tan!r}, {s!r}, {c!r})")
        continue
    above += abs(x) > model.PI_4
    want_sin, want_cos, want_tan = model.x87(x)
    checks = [("sin", sin, want_sin), ("cos", cos, want_cos),
              ("sincos's sine", s, want_sin), ("sincos's cosine", c, want_cos)]
    if want_tan is not None:
        checks.append(("tan", tan, want_tan))
        tans += 1
    for what, got, want in checks:
        error = abs(got - want) / max(abs(got), abs(want), 1.0)
        worst = max(worst, error)
        if not model.within(got, want):
            failures.append(f"{what}({x!r}) = {got!r}, the x87's {want!r} "
                            f"({error:.3g} off, the budget {model.BUDGET:.3g})")

print(f"x87_trig: {len(xs)} operands, {above} above pi/4, {tans} with tan held to the "
      f"budget; the largest error {worst:.3g}, the budget {model.BUDGET:.3g}")
if failures:
    for line in failures[:40]:
        print("FAIL " + line)
    sys.exit(f"x87_trig: {len(failures)} values outside the budget")
print("x87_trig: all cases pass")
