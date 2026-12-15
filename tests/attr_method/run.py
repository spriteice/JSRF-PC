"""Check that attr_method turns away only methods imm_method would turn away.

Cut by text: from src/nv2a_gl/nv2a_imm.c, unchanged, and the defines it
reads from src/nv2a_gl/nv2a_regs.h. A register-file stand-in supplies the
attributes and primitive for both builds.

imm_method (src/nv2a_gl/nv2a_imm.c, from upstream 0.5.6) handles the per-vertex
attribute methods. It asks attr_method first, so that every other method, the
index words among them, leaves at once. This takes the code from
"#define MAX_IMM" up to imm_draw's comment verbatim, builds it twice, as it
is and without that first test (-DIMM_WITHOUT_ATTR_METHOD, which the file
takes for this), and has test_main.c send both every method address, in and
out of Begin/End: each must handle the same methods and leave
the same state. A per-vertex method that upstream adds outside attr_method's
ranges fails here.
Requires a C compiler on PATH (cc, or CC).
"""
import os
import pathlib
import re
import shlex
import subprocess
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
cc = shlex.split(os.environ.get("CC", "cc"))
regs_h = (root / "src/nv2a_gl/nv2a_regs.h").read_text(encoding="utf-8")
imm_c = (root / "src/nv2a_gl/nv2a_imm.c").read_text(encoding="utf-8")
names = ("NUM_ATTRS", "M_SET_VERTEX3F", "M_SET_VERTEX_ARRAY_OFFSET",
         "M_SET_VERTEX_DATA2F_M", "M_SET_TEXTURE_OFFSET")
defines = "".join(re.search(r"^#define %s\b.*\n" % n, regs_h, re.M).group(0) for n in names)
imm = imm_c[imm_c.index("#define MAX_IMM"):imm_c.index("/* The batch Begin/End sent one vertex at a time")]
guard = "#ifndef IMM_WITHOUT_ATTR_METHOD\n    if (!attr_method(method)) return 0;\n#endif\n"
if guard not in imm:
    raise SystemExit("attr_method: imm_method no longer starts with its attr_method test, "
                     "which a build leaves out with -DIMM_WITHOUT_ATTR_METHOD")
head = """#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
""" + defines + """
static struct Nv2aRegs { float const_attr[NUM_ATTRS][4], const_set[NUM_ATTRS][4]; uint32_t prim; } S;
static struct Nv2aRegs *nv2a_regs_mut(void) { return &S; }
"""
main = (root / "tests/attr_method/test_main.c").read_text(encoding="utf-8")

with tempfile.TemporaryDirectory(prefix="attr-method-") as tmp:
    out = {}
    for name, without in (("guarded", []), ("unguarded", ["-DIMM_WITHOUT_ATTR_METHOD"])):
        exe = str(pathlib.Path(tmp) / name)
        subprocess.run(cc + ["-std=c11", "-O1", "-Wall", "-Wno-unused-function"] + without
                       + ["-x", "c", "-", "-o", exe],
                       input=head + imm + main, text=True, check=True)
        out[name] = subprocess.run([exe], capture_output=True, text=True, check=True,
                                   timeout=60).stdout
    handled = out["guarded"].count(" 1 ")
    if out["guarded"] != out["unguarded"]:
        diff = [(a, b) for a, b in zip(out["guarded"].splitlines(), out["unguarded"].splitlines())
                if a != b]
        raise SystemExit("attr_method: imm_method differs with its first test, "
                         "as it is / without:\n" + "\n".join("%s | %s" % d for d in diff[:20]))
    if handled == 0:
        raise SystemExit("attr_method: imm_method handled no method at all")
print("attr_method: the same %d of %d method writes handled, with the same state"
      % (handled, len(out["guarded"].splitlines())))
