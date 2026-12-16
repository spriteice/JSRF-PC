"""The wrapper owns returns, including early exits and the last graffiti pass."""
import pytest

from tools import override_ret as guard
from tools.recomp.manual_scan import definition_names, entry_hooks, scan


def test_production_overrides(capsys):
    assert guard.main(["--list"]) == 0
    listing = capsys.readouterr().out
    for name in ("sub_00025740", "sub_00042EE0", "sub_00069040", "sub_0005BE50",
                 "sub_000A3A70", "sub_0017CAB0"):
        assert listing.count(name) == 1
    assert "_enter" not in listing


@pytest.mark.parametrize("statement", [
    "g_esp += 4;", "g_esp = saved + 4u;", "g_esp = node_ret(g_esp);",
    "g_esp -= -4;", "++g_esp;", "(g_esp)++;", "--(g_esp);", "g_esp >>= 2;",
    "pop(&g_esp);", "g_esp /* ret */\n += 4 + 12;", "override_return(g_esp, 4);",
    "void sub_00025740(void) { return; }", "#define BAD(va) void sub_##va(void) { }",
    "#define POP() \\\n    g_esp += 4",
])
def test_reject_bypasses_including_helpers(tmp_path, statement, capsys):
    path = tmp_path / "helper.h"
    path.write_text('#if 0\n++g_esp;\n#endif\n' + statement + "\n", encoding="utf-8")
    assert guard.main([str(path)]) == 1
    line = 5 if statement.startswith("#define POP") else 4
    assert f"helper.h:{line}:" in capsys.readouterr().out


def test_scan_matches_generator_and_ignores_non_code(tmp_path):
    path = tmp_path / "example.c"
    path.write_text(r'''
/*
OVERRIDE(00016000) { g_esp += 4; }
extern void sub_00017000_gen(void);
*/
extern void sub_00011000_gen(void);
OVERRIDE(00011000)
{
    if (g_esp == saved && g_esp) return;
    MEM32(g_esp) = 0;
    sub_00011000_gen();
}
  OVERRIDE( 00012000 ) { log("g_esp += 8; \""); }
void sub_00013000_enter(void) { /* g_esp++; */ }
void sub_00014000(void);
#if 0
OVERRIDE(00015000) { g_esp = 0; }
#endif
// g_esp -= 8;
''', encoding="utf-8")
    assert guard.main([str(path)]) == 0
    skip, wrap, referenced = scan(path)
    assert skip == {0x11000, 0x12000}
    assert wrap == {0x11000}
    assert skip | {0x14000} <= referenced
    assert definition_names(path) == {"sub_00011000", "sub_00012000"}
    assert entry_hooks(path) == {0x13000}


def test_missing_source(tmp_path):
    assert guard.main([str(tmp_path / "missing.c")]) == 2
