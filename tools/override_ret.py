#!/usr/bin/env python3
"""Find handwritten stack changes or returns bypassing OVERRIDE in port/overrides/."""
import argparse
import pathlib
import re
import sys

if __package__ in (None, ""):
    sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
from tools.recomp.manual_scan import OVERRIDE_DEF_RE, code_only, strip_disabled  # noqa: E402

OVERRIDES = pathlib.Path(__file__).resolve().parents[1] / "port" / "overrides"
# The only owner of stack writes. All other helpers, including those in
# headers and macro expansions, are subject to the same check as the hooks.
STACK = OVERRIDES / "override_stack.h"

# Parenthesized lvalues count too, but a store like MEM32(g_esp) = x
# changes guest memory, not the stack pointer.
SP = r"(?:\bg_esp\b|(?<!\w)\(\s*g_esp\s*\))"
WRITE = re.compile(rf"(?:\+\+|--|(?<!&)&(?!&))\s*{SP}|"
                   rf"{SP}\s*(?:\+\+|--|(?:<<|>>|[-+*/%&|^])?=(?!=))")
BYPASS = re.compile(r"\bvoid\s+sub_(?:[0-9A-Fa-f]{8}|##\w+)\s*\(\s*(?:void)?\s*\)\s*\{"
                    r"|\b(?:override_return|OVERRIDE_FRAME)\s*\(")


def read_source(path):
    """Keep line numbers for diagnostics, including in multiline macros."""
    source = path.read_text(encoding="utf-8")
    return strip_disabled(code_only(source), keep_lines=True)


def definitions(source):
    for match in OVERRIDE_DEF_RE.finditer(source):
        yield int(match[1], 16), source.count("\n", 0, match.start()) + 1


def findings(source):
    for pattern, message in [(WRITE, "direct g_esp change or address taken"),
                             (BYPASS, "use OVERRIDE for the guest return")]:
        for match in pattern.finditer(source):
            yield source.count("\n", 0, match.start()) + 1, message


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("files", nargs="*", type=pathlib.Path)
    parser.add_argument("--list", action="store_true", help="list the wrapped entry points")
    args = parser.parse_args(argv)
    paths = args.files or sorted(OVERRIDES.glob("*.[ch]"))
    if not paths:
        print(f"override_ret: no sources under {OVERRIDES}", file=sys.stderr)
        return 2
    count = errors = 0
    for path in paths:
        if path.resolve() == STACK:
            continue
        try:
            source = read_source(path)
        except OSError as error:
            print(f"override_ret: {error}", file=sys.stderr)
            return 2
        for va, line in definitions(source):
            count += 1
            if args.list:
                print(f"{path}:{line}: sub_{va:08X}")
        for line, message in findings(source):
            errors += 1
            print(f"{path}:{line}: {message}")
    print(f"override_ret: {count} overrides, {errors} violations")
    return int(bool(errors))


if __name__ == "__main__":
    sys.exit(main())
