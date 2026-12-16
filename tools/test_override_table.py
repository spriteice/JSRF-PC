"""Check table membership, ordering, metadata, C expansion and available lifted returns."""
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
    out = {}
    for path in sorted(OVERRIDES.glob("*.c")):
        for va, line in orr.definitions(orr.read_source(path)):
            assert va not in out, f"{path}:{line}: duplicate sub_{va:08X}"
            out[va] = path.name
    return out


def test_a_row_for_each_override_and_no_other(table, defined):
    by_va = {va: f for va, f, _, _, _ in table}
    assert len(by_va) == len(table), "an address with two rows"
    assert set(by_va) == set(defined), (
        f"no row: {sorted(f'{va:08X}' for va in set(defined) - set(by_va))}; "
        f"no override: {sorted(f'{va:08X}' for va in set(by_va) - set(defined))}")
    moved = {f"{va:08X}": (f, defined[va]) for va, f in by_va.items() if f != defined[va]}
    assert not moved, f"the row's file, and the one that defines it: {moved}"
    skip, wrap, _ = scan(str(OVERRIDES))
    assert skip == set(by_va)
    # Only the eight pad replacements omit a generated body. Losing a
    # declaration for any other entry would leave its _gen call unresolved.
    assert skip - wrap == {0x001BD5FF, 0x001BD621, 0x001C3BA1, 0x001C3C16,
                           0x001C3C22, 0x001C3E14, 0x001C3E85, 0x001C3EBD}
    assert wrap <= skip


def test_rows_by_file_then_address(table):
    assert [(f, va) for va, f, _, _, _ in table] == sorted((f, va) for va, f, _, _, _ in table)


def test_every_row_says_what_and_why(table):
    for va, _, name, reason, pops in table:
        assert name.strip() and reason.strip(), f"{va:08X}"
        assert pops == 0 or (pops >= 4 and pops % 4 == 0), f"{va:08X}: {pops}"


def test_only_the_spin_thread_has_no_return(table):
    assert [va for va, _, _, _, pops in table if not pops] == [0x0013B180]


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
