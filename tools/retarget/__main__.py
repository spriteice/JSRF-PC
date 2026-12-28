"""Make port/ for another build of the game.

    python3 -m tools.retarget pal <out dir>

port/ is written with the US disc's addresses: its overrides are named by
them (sub_000A5070), and it reads the game's data by them. The other build's
program is the same source compiled again, so each has its own address there,
and tools/retarget/<build>.txt says which. This copies port/ to <out dir>
with every one of them changed, for tools.recomp (--exclude-manual <out
dir>/overrides) and for port/CMakeLists.txt (-DJSRF_BUILD=pal, which runs it).

An address in port/'s code that the table doesn't have stops it, by name: one
left as it was would hook, or read, whatever the other build has there. A
number that only looks like an address (a size, a stage's id) is in the
table as itself.
"""
import argparse
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
PORT = os.path.join(REPO, "port")

# The US program's image: its first section's start to its last one's end.
IMAGE_LOW, IMAGE_HIGH = 0x00011000, 0x00288620

# An address as port/ writes one: 0x and up to eight digits, or the eight
# digits alone or after a name's underscore (sub_000A5070_gen, CAMCNT_000A5070).
_ADDRESS = re.compile(r"(?<![0-9A-Za-z])(0[xX])([0-9A-Fa-f]{5,8})(?=[uU]?\b)"
                      r"|(?<![0-9A-Za-z])([0-9A-F]{8})(?![0-9A-Za-z])")
_COMMENT = re.compile(r"/\*.*?\*/|//[^\n]*", re.S)
_FUNCTION = re.compile(r"\bsub_([0-9A-F]{8})\b")

# What knows both builds by itself, and is copied as it is.
AS_IT_IS = {"xbe_check.c"}


def load(build):
    """{US address: the build's} from <build>.txt: two addresses a line, then
    what it is, for the reader."""
    table = {}
    with open(os.path.join(HERE, build + ".txt"), encoding="utf-8") as f:
        for n, line in enumerate(f, 1):
            words = line.split("#", 1)[0].split()
            if not words:
                continue
            us, other = (int(w, 16) for w in words[:2])
            if us in table:
                raise ValueError(f"{build}.txt:{n}: {us:08X} is there twice")
            table[us] = other
    return table


def missing(text, table):
    """The addresses in text's code, not its comments, the table hasn't:
    [(line, address)]."""
    code = _COMMENT.sub(lambda m: "\n" * m.group().count("\n") or " ", text)
    out = []
    for n, line in enumerate(code.split("\n"), 1):
        for m in _ADDRESS.finditer(line):
            va = int(m.group(2) or m.group(3), 16)
            if IMAGE_LOW <= va < IMAGE_HIGH and va not in table:
                out.append((n, va))
    return out


def retarget(text, table):
    """text with every address the table has changed, once each. A function
    only a comment names, with no row, is written us_XXXXXXXX: the
    recompiler takes every sub_XXXXXXXX in the overrides, a comment's too, for
    a function to keep (tools/recomp/manual_scan.py), and this build has
    something else there."""
    def other(m):
        digits = m.group(2) or m.group(3)
        va = table.get(int(digits, 16))
        if va is None:
            return m.group()
        return (m.group(1) or "") + f"{va:0{len(digits)}X}"

    def comment(m):
        return _FUNCTION.sub(lambda f: f.group() if int(f.group(1), 16) in table else "us_" + f.group(1), m.group())
    return _ADDRESS.sub(other, _COMMENT.sub(comment, text))


def run(build, out, port=PORT):
    table = load(build)
    unknown, files = [], []
    for folder, subs, names in os.walk(port):
        subs[:] = sorted(s for s in subs if s != "recomp")   # the generated code
        for name in sorted(names):
            if not name.endswith((".c", ".h")):
                continue
            path = os.path.join(folder, name)
            rel = os.path.relpath(path, port)
            with open(path, encoding="utf-8", newline="") as f:
                text = f.read()
            if name not in AS_IT_IS:
                unknown += [f"port/{rel.replace(os.sep, '/')}:{n}: 0x{va:08X}"
                            for n, va in missing(text, table)]
                text = retarget(text, table)
            files.append((rel, text))
    if unknown:
        raise LookupError(f"not in tools/retarget/{build}.txt:\n  " + "\n  ".join(unknown))
    for rel, text in files:
        path = os.path.join(out, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        old = None
        if os.path.isfile(path):
            with open(path, encoding="utf-8", newline="") as f:
                old = f.read()
        if old != text:      # one that hasn't changed keeps its time, so it isn't compiled again
            with open(path, "w", encoding="utf-8", newline="") as f:
                f.write(text)
    return len(files)


def main(argv=None):
    ap = argparse.ArgumentParser(prog="tools.retarget", description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("build", choices=["pal"])
    ap.add_argument("out", help="the folder port/'s copy goes in")
    args = ap.parse_args(argv)
    try:
        n = run(args.build, args.out)
    except (LookupError, ValueError) as e:
        print(f"error: {e}", file=sys.stderr)
        return 1
    print(f"port/ for the {args.build} build: {n} files in {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
