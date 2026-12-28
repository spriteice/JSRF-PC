"""tools.retarget: port/'s US addresses made another build's.

The rules on made-up text, then the PAL table against port/ as it is: every
address port/'s code names has a row and no row is left over, each lands in
the same section of the PAL program as it has in the US one, the overrides
keep to their own functions, and the copy is one the recompiler reads
(tools/recomp/manual_scan.py) as it reads port/.
"""
import pathlib
import re

import pytest

from tools.recomp.manual_scan import scan
from tools.retarget.__main__ import (IMAGE_HIGH, IMAGE_LOW, PORT, load, missing, retarget, run)

REPO = pathlib.Path(__file__).resolve().parents[2]
TABLE = {0x000A5070: 0x000A5910, 0x000A5910: 0x000A61B0, 0x0022FCE0: 0x00236580, 0x00020002: 0x00020002}


@pytest.fixture(scope="module")
def pal():
    return load("pal")


def test_every_form_port_writes_an_address_in():
    assert retarget("extern void sub_000A5070_gen(void);", TABLE) == "extern void sub_000A5910_gen(void);"
    assert retarget("#define GM 0x0022FCE0u", TABLE) == "#define GM 0x00236580u"
    assert retarget("#define X 0x22FCE0", TABLE) == "#define X 0x236580"
    assert retarget("CAM_COUNT_WRAP(000A5070) [CAMCNT_000A5070]", TABLE) == \
        "CAM_COUNT_WRAP(000A5910) [CAMCNT_000A5910]"


def test_each_is_changed_once_though_its_new_one_is_an_old_one_too():
    assert retarget("sub_000A5070(); sub_000A5910();", TABLE) == "sub_000A5910(); sub_000A61B0();"


def test_other_numbers_are_left():
    for text in ("0x2B0u", "0x1981u", "0x80000000u", "0x0022FCE4u", "0x3F800000", "a000A5070b", "0x20002"):
        assert retarget(text, TABLE) == text


def test_an_address_without_a_row_is_named_and_one_in_a_comment_is_not():
    text = "/* sub_0001E8C0\n * 0x0022FCE4 */\nf(0x0022FCE0u);\ng(0x0022FCE4u); // 0x0022FCE8\n"
    assert missing(text, TABLE) == [(4, 0x0022FCE4)]


def test_a_function_only_a_comment_names_is_no_function_there():
    assert retarget("/* sub_000A5070, sub_0001E8C0 */ f(); // sub_0001E8C0", TABLE) == \
        "/* sub_000A5910, us_0001E8C0 */ f(); // us_0001E8C0"


def test_a_missing_row_stops_it_and_nothing_is_written(tmp_path):
    port = tmp_path / "port"
    port.mkdir()
    (port / "a.c").write_text("int x = 0x00286000;\n")
    out = tmp_path / "out"
    with pytest.raises(LookupError, match=r"port/a\.c:1: 0x00286000"):
        run("pal", str(out), str(port))
    assert not out.exists()


def section(va, starts):
    return max(i for i, s in enumerate(starts) if s <= va)


def layout(name):
    """A build's sections' starts, from port/xbe_check.c's table of it."""
    text = (REPO / "port" / "xbe_check.c").read_text(encoding="utf-8")
    body = text[text.index(f"Section {name}["):]
    return [int(v, 16) for v in re.findall(r'\{ "[^"]+",\s+0x([0-9A-F]{8})u', body[:body.index("};")])]


def test_each_address_stays_in_its_section(pal):
    us, other = layout("k_usa"), layout("k_pal")
    assert len(us) == len(other) == 11
    wrong = [f"{a:08X} {b:08X}" for a, b in pal.items() if a != b and section(a, us) != section(b, other)]
    assert not wrong


def test_the_table_is_port_s_addresses(pal):
    named = set()
    for path in sorted(pathlib.Path(PORT).rglob("*.[ch]")):
        if "recomp" in path.relative_to(PORT).parts or path.name == "xbe_check.c":
            continue
        text = path.read_text(encoding="utf-8")
        assert not missing(text, pal), path.name
        named |= {va for _, va in missing(text, {})}
    assert not {f"{va:08X}" for va in set(pal) - named}, "rows port/ has no use for"
    assert all(IMAGE_LOW <= va < IMAGE_HIGH for va in pal)


def test_no_two_functions_become_one(pal, tmp_path):
    run("pal", str(tmp_path / "port"))
    skip, wrap, referenced = scan(str(REPO / "port" / "overrides"))
    got = scan(str(tmp_path / "port" / "overrides"))
    assert got == tuple({pal[va] for va in s if va in pal} for s in (skip, wrap, referenced))
    assert skip | wrap <= set(pal)
    assert [len(s) for s in got[:2]] == [len(skip), len(wrap)]


def test_a_second_run_leaves_the_files_alone(tmp_path):
    run("pal", str(tmp_path))
    before = {p: p.stat().st_mtime_ns for p in tmp_path.rglob("*.[ch]")}
    run("pal", str(tmp_path))
    assert before == {p: p.stat().st_mtime_ns for p in tmp_path.rglob("*.[ch]")}
