"""
What the hand-written overrides define: a C file, or every .c and .h file
of a folder, or several of either (port/overrides by default).

Single source of truth, deliberately. Both the recompiler (deciding what NOT to
generate) and gen_dangling_stubs.py (deciding what still needs a stub) have to
agree on what counts as a definition. When they each had their own regex they
disagreed, and every disagreement is a link error: a definition missed by one
becomes "already defined", a definition invented by the other becomes
"unresolved external".
"""

import os
import re
import sys

# A definition is "void sub_XXXXXXXX(void)" followed by a body -- on the same
# line (`void sub_X(void) { esp += 4; return; }`) or the next. A declaration
# ends in ';' and must not match.
DEF_RE = re.compile(r"^void (\w*?(?:sub_)?([0-9A-Fa-f]{8}))\(void\)\s*(?:\{|$)", re.M)
_SUB_DEF_RE = re.compile(r"^void (sub_([0-9A-Fa-f]{8}))\(void\)\s*(?:\{|$)", re.M)
# Each macro emits a public sub_XXXXXXXX via override_stack.h. Recognize
# these in the same place as ordinary C definitions for all scan callers.
OVERRIDE_DEF_RE = re.compile(
    r"^[ \t]*(?:OVERRIDE|STACK_PROBE_OVERRIDE|CAM_COUNT_WRAP|MENU_NAV_WRAP|MODEL_NODE_WRAP)"
    r"\s*\(\s*([0-9A-Fa-f]{8})\s*\)", re.M)
# port/overrides/ wraps rather than replaces some functions: it defines sub_X
# itself and calls the generated body as sub_X_gen.
_WRAP_RE = re.compile(r"^extern void (sub_([0-9A-Fa-f]{8}))_gen\(void\);", re.M)


_NON_CODE = re.compile(r"""//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'""", re.S)


def code_only(source):
    """Ignore comments and literals for definitions, retaining line numbers."""
    source = _NON_CODE.sub(lambda m: " " + "\n" * m[0].count("\n"), source)
    return source.replace("\\\n", "\n")


def strip_disabled(src, *, keep_lines=False):
    """Remove '#if 0 ... #endif' regions, optionally keeping line numbers.

    port/overrides/ keeps disabled overrides around as documentation. A
    definition inside one is not a definition; counting it makes the
    recompiler skip a function that then nothing defines.
    """
    out, depth = [], 0
    for line in src.splitlines(keepends=True):
        s = line.strip()
        if re.match(r"^#if\s+0\b", s):
            depth += 1
        elif depth and re.match(r"^#if(def|ndef)?\b", s):
            depth += 1  # nested conditional inside a disabled block
        elif depth and s.startswith("#endif"):
            depth -= 1
        elif depth == 0:
            out.append(line)
            continue
        if keep_lines:
            out.append("\n")
    return "".join(out)


def sources(paths):
    """The C files `paths` names, in order: a file as itself, a folder as the
    .c and .h files directly in it, by name (a header for what it declares
    and mentions, which its .c files compile). `paths` is one path or a
    list of them.
    """
    if isinstance(paths, (str, os.PathLike)):
        paths = [paths]
    files = []
    for path in paths:
        if os.path.isdir(path):
            files.extend(sorted(os.path.join(path, name) for name in os.listdir(path)
                                if name.endswith((".c", ".h"))))
        else:
            files.append(path)
    return files


def _live(paths):
    """The text of the files `paths` names that exist, each with its
    `#if 0` regions taken out on its own, one after another."""
    return "\n".join(strip_disabled(open(path, encoding="utf-8", errors="replace").read())
                     for path in sources(paths) if os.path.isfile(path))


def definition_names(paths):
    """Names of functions actually defined (compiled) in `paths`."""
    return _definitions(code_only(_live(paths)))


def _definitions(live):
    return ({m.group(1) for m in _SUB_DEF_RE.finditer(live)}
            | {"sub_" + va for va in OVERRIDE_DEF_RE.findall(live)})


_REF_RE = re.compile(r"\bsub_([0-9A-Fa-f]{8})\b")

# An entry hook: `void sub_XXXXXXXX_enter(void)` defined by hand is called at
# the top of the generated sub_XXXXXXXX, before its first instruction. Unlike
# a _gen wrapper it is reached from direct callers too, and the function's own
# code stays generated: the way to trace, or hold, a function that is called
# directly without writing its body out by hand.
_ENTER_RE = re.compile(r"^void sub_([0-9A-Fa-f]{8})_enter\(void\)\s*(?:\{|$)", re.M)


def entry_hooks(paths):
    """Addresses of functions the manual files define an entry hook for."""
    return {int(m.group(1), 16) for m in _ENTER_RE.finditer(code_only(_live(paths)))}


def scan(paths):
    """(skip, wrap, referenced) for functions the manual files handle.

    skip:       defined by hand -- gen must declare but not define them.
    wrap:       manual calls the generated body as sub_X_gen -- gen must still
                emit it, renamed.
    referenced: every sub_XXXXXXXX the hand-written code mentions at all. Those
                must keep the sub_ name in the generated output: port/overrides/
                declares and calls sub_00350C10, so if a naming pass renamed it
                to SwapCopy_D3D_..., gen defines that and nothing defines
                sub_00350C10. Correctness beats a prettier name.
    """
    files = sources(paths)
    found = [path for path in files if os.path.isfile(path)]
    for path in files:
        if path not in found:
            print(f"WARNING: {path} not found; excluding nothing from it.", file=sys.stderr)
    if not found:
        print("WARNING: no C file to scan; excluding nothing.", file=sys.stderr)
        return set(), set(), set()
    live = _live(found)
    # A comment can pin a referenced name, but it cannot define a wrapper.
    code = code_only(live)
    skip = {int(name[4:], 16) for name in _definitions(code)}
    wrap = {int(m.group(2), 16) for m in _WRAP_RE.finditer(code)}
    referenced = skip | {int(m.group(1), 16) for m in _REF_RE.finditer(live)}
    return skip, wrap, referenced
