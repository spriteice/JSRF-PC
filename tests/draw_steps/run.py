"""The draw's steps, as do_draw_body takes them, one by one.

src/nv2a_gl/nv2a_draw.c whole (test_main.c includes it), with nv2a_gl.c and
the renderer's other units beside it and no surface, so it never starts and
no GL call is made. Its GL and the rest of the engine are left out and their
names left unresolved: anything that reached one would crash, and the test
would fail. The device is a stand-in in test_main.c, which logs what it is
handed. Each step must do with the state the title's methods leave what the
draw did before it was cut into steps: the indices, the vertex count after
quads, the layout of what the program reads, the order the vertices are
gathered in, the window clip, widescreen's decisions, and the draw call.

And, from the text, the probes' gate: each function the draw calls only when
draw_probes_arm opened it, and each function of the renderer's those reach,
reads only switches that open it (a name that starts RECOMP_GL_, but
RECOMP_GL_PROFILE), each with no default but one that means off. So with
none of them given, what the gate leaves out would have done nothing.

Linux, with the EGL and GL headers (libegl-dev, libgl-dev); requires GCC on
PATH.
CC, when set, is the compiler instead of gcc.
Runs on: Linux
"""
import os
import pathlib
import re
import shlex
import subprocess
import sys
import tempfile

if not sys.platform.startswith("linux"):
    print("draw_steps: skipped, Linux only")
    sys.exit(77)   # skipped (tests/run_all.py)

root = pathlib.Path(__file__).resolve().parents[2]
cc = shlex.split(os.environ.get("CC", "gcc"))


def bare(text):
    """The C text with its comments, strings and characters made spaces."""
    out, i, n = [], 0, len(text)
    while i < n:
        if text.startswith("/*", i):
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            out.append(re.sub(r"[^\n]", " ", text[i:j]))
            i = j
        elif text.startswith("//", i):
            j = text.find("\n", i)
            j = n if j < 0 else j
            out.append(" " * (j - i))
            i = j
        elif text[i] in "\"'":
            j = i + 1
            while j < n and text[j] != text[i]:
                j += 2 if text[j] == "\\" else 1
            out.append(" " * (j + 1 - i))
            i = j + 1
        else:
            out.append(text[i])
            i += 1
    return "".join(out)


def functions(text):
    """Each function the C text defines, by name, with its body."""
    found, depth, head, name, start = {}, 0, 0, None, 0
    for i, c in enumerate(text):
        if c == "{":
            if depth == 0:
                m = re.search(r"\b(\w+)\s*\([^;{}]*\)\s*$", text[head:i])
                name, start = (m.group(1) if m else None), i
            depth += 1
        elif c == "}":
            depth -= 1
            if depth == 0:
                if name not in (None, "if", "for", "while", "switch"):
                    found.setdefault(name, []).append(text[start:i + 1])
                head = i + 1
        elif c == ";" and depth == 0:
            head = i + 1
    return found


def probes_gate():
    """The probes' gate, checked from the text (the docstring's last part)."""
    defined = {}
    for path in sorted((root / "src/nv2a_gl").glob("*.c")):
        for name, bodies in functions(bare(path.read_text(encoding="utf-8"))).items():
            defined.setdefault(name, []).extend(bodies)
    draw = bare((root / "src/nv2a_gl/nv2a_draw.c").read_text(encoding="utf-8"))
    gated = set(re.findall(r"\bg_draw_probes_on(?:\)\s*|\s*&&\s*)(\w+)\s*\(", draw))
    if len(gated) < 10 or not gated <= set(defined):
        raise SystemExit(f"draw_steps: the gated calls not found as expected: {sorted(gated)}")
    reached, todo = set(), sorted(gated)
    while todo:
        name = todo.pop()
        if name not in reached:
            reached.add(name)
            todo += [c for body in defined[name] for c in re.findall(r"\b(\w+)\s*\(", body)
                     if c in defined and c not in reached]
    defaults = dict(re.findall(r"^SWITCH\((\w+),\s*\w+,\s*(NULL|\"[^\"]*\")",
                               (root / "src/platform/switch_list.h").read_text(encoding="utf-8"), re.M))
    off = {"RECOMP_GL_ONLY_A0": '"-1"'}   # -1: neither half left out
    bad = []
    for name in sorted(reached):
        for s in sorted({s for body in defined[name] for s in re.findall(r"\bSW_(\w+)", body)} - {"COUNT"}):
            if not s.startswith("RECOMP_GL_") or s == "RECOMP_GL_PROFILE":
                bad.append(f"{name} reads {s}, which leaves the gate shut")
            elif defaults.get(s) != off.get(s, "NULL"):
                bad.append(f"{name} reads {s}, whose default is {defaults.get(s)}")
    if bad:
        raise SystemExit("draw_steps: the probes' gate:\n  " + "\n  ".join(bad))
    print(f"draw_steps: the probes' gate: {len(gated)} calls, {len(reached)} functions, "
          "every switch they read opens it")


probes_gate()
here = root / "tests/draw_steps"
# The renderer's units, but nv2a_draw.c, which test_main.c includes: nv2a_gl.c
# and each file beside it that takes their shared header, nv2a_gl_units.h;
# and the units of their own the steps here reach: widescreen's maths, and
# the see-through fix with the uniform table it keeps a program's in.
units = sorted(p for p in (root / "src/nv2a_gl").glob("*.c")
               if p.name != "nv2a_draw.c"
               and '#include "nv2a_gl_units.h"' in p.read_text(encoding="utf-8"))
units += [root / "src/nv2a_gl" / name for name in ("nv2a_wide.c", "nv2a_seethru.c", "nv2a_uniforms.c")]

with tempfile.TemporaryDirectory(prefix="draw-steps-") as directory:
    exe = str(pathlib.Path(directory) / "steps")
    subprocess.run(cc + ["-O2", "-std=gnu11", "-w", "-no-pie", "-I", str(root / "src"),
                         "-I", str(root / "src/input"), "-I", str(root / "src/nv2a_gl"),
                         "-I", str(root / "src/d3d"), str(here / "test_main.c"), *map(str, units),
                         str(root / "src/platform/switches.c"), str(root / "src/platform/recomp_log.c"),
                         "-o", exe, "-pthread", "-Wl,--unresolved-symbols=ignore-all", "-lm"], check=True)
    run = subprocess.run([exe], capture_output=True, text=True, timeout=120)
    print(run.stdout.strip())
    if run.returncode != 0:
        raise SystemExit(f"draw_steps: exit {run.returncode}\n{run.stderr}")
