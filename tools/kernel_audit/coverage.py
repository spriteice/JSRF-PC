#!/usr/bin/env python3
"""
Kernel coverage for one title: what it imports vs what the bridge routes.

    py -3 -m tools.kernel_audit.coverage <analysis.json>

Answers the question you actually have when standing up a new title -- "how much
kernel work is left?" -- and, more usefully, splits the remainder by how much
work each piece is:

  A. xbox_* exists, needs a bridge_ wrapper   NOT mechanical, see below
  B. data export                              needs a value, not a function
  C. no implementation at all                 real work

The headline "N imports missing" number on its own is misleading in both
directions. An XBE imports whatever its statically-linked XDK references, so
much of the list is never called; and an unrouted ordinal is not necessarily
fatal, because the export table lets the generic stub clean
the right number of bytes off the simulated stack and return 0. A missing size entry is the dangerous case: the stub then pops
nothing and leaks the arguments.

Category A is not as cheap as it looks. An xbox_* existing does NOT mean a
wrapper around it is safe. Those functions were written for a native caller,
where pointers are host pointers and allocations come from the host heap; the
bridge is a different world where pointers are guest VAs and memory lives in the
mapped guest space. XBOX_TO_NATIVE converts an address, not an allocator.

Two that bit, on Halo 2276, each crashing it earlier than the stub it replaced:

  IoCreateDevice  HeapAllocs from GetProcessHeap() and writes that native
                  pointer through an out-parameter -- into a 4-byte guest slot.
  ExFreePool      called HeapFree(GetProcessHeap(), P) on guest pool memory that
                  was never on the host heap (that xbox_ExFreePool has gone).

Before routing one, check which side owns the allocation and whether any
out-pointer has to carry a guest VA. Functions that only read or write bytes at
a caller-supplied address are fine; functions that allocate, free, or return a
pointer are not.

Data exports are called out separately because they are a different mechanism:
the thunk holds a pointer to a variable, not a function, so routing one to a
bridge wrapper produces a call through a data address.
"""

import argparse
import glob
import json
import os
import re
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, ROOT)
from tools.xbe_parser.kernel_exports import EXPORTS

DATA_EXPORTS = {e.name for e in EXPORTS.values() if e.is_data}


def bridge_routes():
    return {o for o, export in EXPORTS.items() if export.bridged}


def bridge_arg_sizes():
    """All functions have cleanup metadata, including caller-cleaned calls."""
    return {o for o, export in EXPORTS.items() if not export.is_data}


def thunk_routes():
    return {o for o, export in EXPORTS.items() if export.storage is not None}


def kernel_impls():
    """{name: file} for every xbox_<Name>() defined outside the bridge."""
    out = {}
    for path in glob.glob(os.path.join(ROOT, "src", "kernel", "*.c")):
        if "kernel_bridge" in path:
            continue
        src = open(path, encoding="utf-8", errors="replace").read()
        for name in re.findall(r"\bxbox_([A-Za-z_][A-Za-z0-9_]*)\s*\(", src):
            out.setdefault(name, os.path.basename(path))
    return out


def classify(imports):
    routed, impls = bridge_routes(), kernel_impls()
    thunks = thunk_routes()
    covered, wrap, data, todo = [], [], [], []
    for imp in sorted(imports, key=lambda i: i["ordinal"]):
        o, n = imp["ordinal"], imp["name"]
        if o in routed or o in thunks:
            covered.append(imp)
        elif o in EXPORTS and EXPORTS[o].is_data:
            data.append(imp)
        elif n in impls:
            wrap.append((imp, impls[n]))
        else:
            todo.append(imp)
    return covered, wrap, data, todo, bridge_arg_sizes()


def main(argv=None):
    ap = argparse.ArgumentParser(prog="tools.kernel_audit.coverage",
                                 description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("analysis", help="analysis.json from tools.xbe_parser")
    ap.add_argument("--list", action="store_true",
                    help="also list the ordinals already routed")
    args = ap.parse_args(argv)

    data_in = json.load(open(args.analysis))
    imports = data_in["kernel_imports"]
    title = data_in.get("title", os.path.basename(args.analysis))
    covered, wrap, data, todo, sizes = classify(imports)
    n = len(imports)

    print("%s -- %d kernel imports" % (title, n))
    print("=" * 66)
    print("  handled (bridge or thunk)   %4d  (%.1f%%)" % (len(covered), 100.0 * len(covered) / n))
    print("  xbox_* exists, needs a wrap %4d  (check its memory model first)" % len(wrap))
    print("  data exports                %4d  need a value, not a function" % len(data))
    print("  no implementation           %4d  real work" % len(todo))
    print()

    unsafe = [i for i in imports
              if i["ordinal"] not in sizes and i["name"] not in DATA_EXPORTS]
    print("  unknown ordinals with no argument size (possible stack leaks):")
    for i in unsafe:
        print("      %3d  %s" % (i["ordinal"], i["name"]))
    if not unsafe:
        print("      (none)")
    print()

    if wrap:
        print("-- A. needs a bridge_ wrapper around an existing xbox_* --")
        for i, where in wrap:
            print("   %3d  %-36s %s" % (i["ordinal"], i["name"], where))
        print()
    if data:
        print("-- B. data exports --")
        for i in data:
            print("   %3d  %s" % (i["ordinal"], i["name"]))
        print()
    if todo:
        print("-- C. no implementation --")
        for i in todo:
            print("   %3d  %s" % (i["ordinal"], i["name"]))
        print()
    if args.list:
        print("-- routed --")
        for i in covered:
            print("   %3d  %s" % (i["ordinal"], i["name"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
