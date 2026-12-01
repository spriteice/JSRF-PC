"""port/overrides/override_table.h against the overrides themselves.

A row for each override the folder's files define and for nothing else,
each in the file that defines it; and each row's bytes popped the same as
the override's own, where a path of it pops them by hand
(tools/override_ret.py). Where port/recomp/gen holds the game's bodies (a
tree that has generated), each wrapped override's bytes are checked against
the `ret`s of the game's own body too. And the header is C: GCC builds a
program that prints the rows, which must read as they do here.
"""
import pathlib
import re
import shutil
import subprocess

import pytest

from tools import override_ret as orr
from tools.recomp.manual_scan import scan

REPO = pathlib.Path(__file__).resolve().parents[1]
OVERRIDES = REPO / "port" / "overrides"
TABLE = OVERRIDES / "override_table.h"
GEN = REPO / "port" / "recomp" / "gen"

ROW = re.compile(r'^    X\((0x[0-9A-F]{8})u, "([^"]+)", "([^"]+)", "([^"]+)", (\d+)\)(?: \\)?$')


def rows():
    """[(address, file, name, reason, pops)] in the header's order."""
    out = []
    for line in TABLE.read_text(encoding="utf-8").splitlines():
        if line.startswith("    X("):
            m = ROW.match(line)
            assert m, f"a row that doesn't read as X(address, file, name, reason, pops): {line}"
            out.append((int(m.group(1), 16), m.group(2), m.group(3), m.group(4), int(m.group(5))))
    return out


@pytest.fixture(scope="module")
def table():
    return rows()


@pytest.fixture(scope="module")
def defined():
    """{address: (file, how its paths do their ret)} for the overrides the
    folder's files define."""
    out = {}
    for path, rs in orr.check(sorted(OVERRIDES.glob("*.c"))).items():
        for name, line, hows, _ in rs:
            if line:
                out[int(name[4:], 16)] = (pathlib.Path(path).name, hows)
    return out


def test_a_row_for_each_override_and_no_other(table, defined):
    by_va = {va: f for va, f, _, _, _ in table}
    assert len(by_va) == len(table), "an address with two rows"
    assert set(by_va) == set(defined), (
        f"no row: {sorted(f'{va:08X}' for va in set(defined) - set(by_va))}; "
        f"no override: {sorted(f'{va:08X}' for va in set(by_va) - set(defined))}")
    moved = {f"{va:08X}": (f, defined[va][0]) for va, f in by_va.items() if f != defined[va][0]}
    assert not moved, f"the row's file, and the one that defines it: {moved}"
    skip, wrap, _ = scan(str(OVERRIDES))
    assert skip | wrap <= set(by_va)


def test_rows_by_file_then_address(table):
    assert [(f, va) for va, f, _, _, _ in table] == sorted((f, va) for va, f, _, _, _ in table)


def test_every_row_says_what_and_why(table):
    for va, _, name, reason, pops in table:
        assert name.strip() and reason.strip(), f"{va:08X}"
        assert pops == 0 or (pops >= 4 and pops % 4 == 0), f"{va:08X}: {pops}"


def test_the_pops_are_the_overrides_own_by_hand(table, defined):
    """A path that pops by hand pops what the game's `ret` does."""
    pops = {va: p for va, _, _, _, p in table}
    checked = 0
    for va, (_, hows) in defined.items():
        for how in hows:
            m = re.fullmatch(r"by hand, \+(\d+)", how)
            if m:
                assert int(m.group(1)) == pops[va], f"{va:08X}: pops {m.group(1)} by hand, the table {pops[va]}"
                checked += 1
    assert checked >= 20   # the pad's eight entry points, random graffiti's four, and the rest


@pytest.mark.skipif(not GEN.is_dir(), reason="no port/recomp/gen: the game's bodies are generated on your machine")
def test_the_pops_are_the_game_bodies_rets(table):
    """Each wrapped override's game body, sub_X_gen, returns with the
    table's bytes: `ret` pops 4, `ret n` 4 + n. A body that ends in a tail
    jump has no `ret` of its own and is passed over."""
    bodies = {}
    for path in sorted(GEN.glob("*.c")):
        text = path.read_text(encoding="utf-8", errors="replace")
        for m in re.finditer(r"^void sub_([0-9A-F]{8})_gen\(void\)\s*\{", text, re.M):
            bodies[int(m.group(1), 16)] = text[m.end():text.find("\n}\n", m.end())]
    if not bodies:
        pytest.skip("port/recomp/gen holds no game bodies")
    checked = 0
    for va, _, _, _, pops in table:
        body = bodies.get(va)
        if body is None:
            continue
        rets = {4 + (int(n, 0) if n else 0) for n in re.findall(r"/\* ret(?: (0x[0-9a-fA-F]+|\d+))? \*/", body)}
        if not rets:
            continue
        assert pops in rets, f"{va:08X}: the table pops {pops}, the game's body {sorted(rets)}"
        checked += 1
    assert checked >= 100


@pytest.mark.skipif(shutil.which("gcc") is None, reason="no gcc")
def test_the_header_is_c_and_reads_as_its_rows(table, tmp_path):
    prog = tmp_path / "rows"
    source = ('#include <stdio.h>\n#include "override_table.h"\n'
              '#define ROW(va, file, name, reason, pops) printf("%08X|%s|%s|%s|%d\\n", va, file, name, reason, pops);\n'
              "int main(void) { OVERRIDE_TABLE(ROW) return 0; }\n")
    subprocess.run(["gcc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(OVERRIDES), "-x", "c", "-",
                    "-o", str(prog)], input=source, text=True, check=True)
    out = subprocess.run([str(prog)], capture_output=True, text=True, check=True).stdout.splitlines()
    assert out == [f"{va:08X}|{f}|{name}|{reason}|{pops}" for va, f, name, reason, pops in table]
