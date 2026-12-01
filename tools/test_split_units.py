"""tools/split_units.py on a made-up file.

Each test writes a made-up C file and a spec into a folder, splits it
there, and checks what it wrote: the units, their header and the file
left, then that GCC builds them into a program that prints what the file
did, and that tools/move_check.py finds every line moved.
"""
import shutil
import subprocess

import pytest

from tools import move_check, split_units

ENGINE = """\
/* eng.c - a made-up engine file */

#include <stdio.h>
#include <string.h>

#define LIMIT 4

typedef struct { int n; } Counter;

static Counter s_seen;
static int s_only_b;          /* the second unit's own */

/* The value doubled. */
static int twice(int x)
{
    return x * 2;
}

/* The first unit's work. */
int work_a(int x)
{
    s_seen.n++;
    return twice(x) + LIMIT;
}

/* The second unit's work. */
int work_b(int x)
{
    s_only_b += x;
    return twice(x) + s_only_b + s_seen.n;
}

#ifndef NO_THIRD
/* A third piece, built unless NO_THIRD. */
int work_c(int x)
{
    return x - 1;
}
#endif

int main(void)
{
    int a = work_a(1), b = work_b(2);
    printf("%d %d %d %d\\n", a, b, s_seen.n, work_c(5));
    return 0;
}
"""

SPEC = """\
SRC = 'src/eng.c'
HEADER = 'src/eng_units.h'
HEADER_HEAD = '/* What eng.c and its units share. */'
PRELUDE = (3, 4)
UNITS = [
    ('eng_a.c', '/* The first unit. Moved from eng.c as it was. */', [('work_a', 'work_a')]),
    ('eng_b.c', '/* The second unit. Moved from eng.c as it was. */',
     [('work_b', 'work_b'), ('work_c', 'work_c')]),
]
AUTO_DATA = True
"""


def split(tmp_path, spec=SPEC, *args):
    (tmp_path / "src").mkdir(exist_ok=True)
    (tmp_path / "src" / "eng.c").write_text(ENGINE)
    (tmp_path / "spec.py").write_text(spec)
    return split_units.main(["split_units.py", str(tmp_path / "spec.py"),
                             "--root", str(tmp_path), *args])


@pytest.fixture
def here(tmp_path, monkeypatch):
    monkeypatch.chdir(tmp_path)          # split_units works in --root
    return tmp_path


def test_the_units_header_and_what_is_left(here, capsys):
    assert split(here) == 0
    out = capsys.readouterr().out
    src = here / "src"
    eng, a, b = ((src / n).read_text() for n in ("eng.c", "eng_a.c", "eng_b.c"))
    units = (src / "eng_units.h").read_text()
    # The file left: its includes become the header's, and its work went.
    assert eng.startswith('/* eng.c - a made-up engine file */\n\n#include "eng_units.h"\n')
    assert "work_a(int x)\n{" not in eng and "work_b(int x)\n{" not in eng
    assert "int main(void)" in eng
    # A static more than one file uses loses static, and is declared once
    # in the header, with its type there too.
    assert "\nint twice(int x)\n" in eng and "static int twice" not in eng
    assert "\nCounter s_seen;\n" in eng
    assert "typedef struct { int n; } Counter;" in units
    assert "extern Counter s_seen;" in units and "int twice(int x);" in units
    assert units.startswith("/* What eng.c and its units share. */\n\n#ifndef ENG_UNITS_H\n")
    assert units.rstrip().endswith("#endif /* ENG_UNITS_H */")
    # Each unit: its head comment, the header, then its lines as they were,
    # each with the comment above it.
    assert a.startswith('/* The first unit. Moved from eng.c as it was. */\n\n#include "eng_units.h"\n')
    assert "/* The first unit's work. */\nint work_a(int x)\n" in a
    # What only one unit uses goes with it, and stays static.
    assert "#define LIMIT 4" in a and "LIMIT" not in eng
    assert "static int s_only_b;          /* the second unit's own */" in b
    assert "s_only_b" not in eng and "s_only_b" not in units
    # A function inside an #if keeps it.
    assert "#ifndef NO_THIRD\n/* A third piece, built unless NO_THIRD. */\nint work_c" in b
    assert b.rstrip().endswith("#endif")
    assert "eng.c: shares" in out


@pytest.mark.skipif(shutil.which("gcc") is None, reason="no gcc")
def test_the_units_build_and_do_what_the_file_did(here, tmp_path):
    whole = tmp_path / "whole"
    (tmp_path / "eng_whole.c").write_text(ENGINE)
    subprocess.run(["gcc", "-Wall", "-Werror", str(tmp_path / "eng_whole.c"), "-o", str(whole)],
                   check=True)
    assert split(here) == 0
    split_prog = tmp_path / "split"
    src = here / "src"
    subprocess.run(["gcc", "-Wall", "-Werror", "-I", str(src), str(src / "eng.c"),
                    str(src / "eng_a.c"), str(src / "eng_b.c"), "-o", str(split_prog)], check=True)
    before = subprocess.run([str(whole)], capture_output=True, text=True, check=True).stdout
    after = subprocess.run([str(split_prog)], capture_output=True, text=True, check=True).stdout
    assert after == before == "6 7 1 4\n"


def git(repo, *args):
    return subprocess.run(["git", *args], cwd=repo, check=True,
                          stdout=subprocess.PIPE, text=True).stdout.strip()


def test_move_check_finds_every_line_moved(here, capsys):
    git(here, "init", "-q")
    (here / "src").mkdir()
    (here / "src" / "eng.c").write_text(ENGINE)
    git(here, "add", "src")
    base = git(here, "write-tree")
    assert split(here) == 0
    git(here, "add", "src")
    new = git(here, "write-tree")
    capsys.readouterr()
    code = move_check.main(["move_check.py", base, new, "--from", "src/eng.c",
                            "--to", "src/eng_units.h", "src/eng_a.c", "src/eng_b.c"])
    out = capsys.readouterr().out
    # Every line taken out arrived, and what the move check asks to have
    # explained is only what a split adds: the header's guard and the line
    # over its declarations, and the #if a unit's function is wrapped in.
    assert "not in a unit as they were: 2 (static taken off 2)" in out, out
    marked = [" ".join(line.split()[3:]) for line in out.split("\n")
              if line.startswith("  +") and " ! " in line]
    assert marked == ["other #ifndef ENG_UNITS_H", "other #define ENG_UNITS_H",
                      "comment /* Shared between the units since the split. */",
                      "other #endif /* ENG_UNITS_H */", "other #ifndef NO_THIRD",
                      "other #endif"], out
    assert code == 1


def test_dry_writes_nothing(here, capsys):
    assert split(here, SPEC, "--dry") == 0
    assert sorted(p.name for p in (here / "src").iterdir()) == ["eng.c"]
    assert (here / "src" / "eng.c").read_text() == ENGINE


@pytest.mark.parametrize("change, says", [
    (("('work_c', 'work_c')]", "('work_c', 'work_c'), ('work_a', 'work_a')]"),
     "assigned twice"),
    (("('work_a', 'work_a')", "('work_a', 'work_z')"), "no item named work_z"),
    (("('work_c', 'work_c')", "(33, 'work_c')"), "isn't balanced"),
    (("('work_c', 'work_c')", "(60, 'work_c')"), "no line 60"),
])
def test_what_it_cannot_split(here, change, says):
    with pytest.raises(SystemExit) as e:
        split(here, SPEC.replace(*change))
    assert says in str(e.value)


# ---------------------------------------------------------------------------
# What splitting port/recomp_manual.c (b3 row 9b) turned up

MACROS = """\
/* eng.c - a made-up engine file */

#include <stdio.h>

#define MAKE(n) int made_##n(void) { return n; }
#define LIMIT 4
int work_c(int x);

/* Made by a macro, with no `;` after it. */
MAKE(3)

/* ---- the first unit's section: its banner stays with it */
#define SHARED 5

/* The second unit's work, which work_c helps. */
static int helper(int x);
int work_b(int x)
{
    return helper(x) + SHARED + LIMIT;
}

/* The first unit's work. */
int work_a(int x)
{
    return x + SHARED + work_c(x) + made_3();
}

/* The help. */
static int helper(int x)
{
    return x * 3;
}

int work_c(int x)
{
    return x * 2;
}

int main(void)
{
    printf("%d %d\\n", work_a(1), work_b(2));
    return 0;
}
"""

MACRO_SPEC = """\
SRC = 'src/eng.c'
HEADER = 'src/eng_units.h'
HEADER_HEAD = '/* What eng.c and its units share. */'
PRELUDE = (3, 3)
UNITS = [
    ('eng_a.c', '/* The first unit. Moved from eng.c as it was. */',
     [(9, 13), ('work_a', 'work_a'), ('helper', 'helper')]),
    ('eng_b.c', '/* The second unit. Moved from eng.c as it was. */', [(15, 'work_b'), ('work_c', 'work_c')]),
]
AUTO_DATA = True
KEEP_LEAD = ['SHARED', 'helper']
"""


def split_macros(tmp_path):
    (tmp_path / "src").mkdir(exist_ok=True)
    (tmp_path / "src" / "eng.c").write_text(MACROS)
    (tmp_path / "spec.py").write_text(MACRO_SPEC)
    assert split_units.main(["split_units.py", str(tmp_path / "spec.py"), "--root", str(tmp_path)]) == 0
    return [(tmp_path / "src" / n).read_text() for n in ("eng.c", "eng_a.c", "eng_b.c", "eng_units.h")]


def test_a_macro_that_defines_with_no_semicolon_is_an_item_alone(here):
    """MENU_NAV_WRAP(00069040) defines sub_00069040 with no `;` after it:
    read as the start of the next item, the next item went with it."""
    eng, a, b, units = split_macros(here)
    assert "/* Made by a macro, with no `;` after it. */\nMAKE(3)\n" in a
    assert "MAKE(3)" not in b + eng + units


def test_keep_lead_keeps_a_header_items_comment_where_it_was(here):
    """A #define more than one unit uses goes to the header; with KEEP_LEAD
    the section's banner above it stays in the unit, once."""
    eng, a, b, units = split_macros(here)
    banner = "/* ---- the first unit's section: its banner stays with it */"
    assert "#define SHARED 5" in units and "#define SHARED" not in a + b + eng
    assert (a + b + eng + units).count(banner) == 1 and banner in a


def test_keep_lead_keeps_a_prototypes_comment_where_it_was(here):
    """A prototype the header takes over, with KEEP_LEAD, leaves the comment
    above it where it was: there it says what the next function does (in
    port/recomp_manual.c, "Sheet 0 written", over rg_sheet's prototype)."""
    eng, a, b, units = split_macros(here)
    assert "int helper(int x);" in units and "static int helper(int x);" not in a + b + eng
    comment = "/* The second unit's work, which work_c helps. */"
    assert (a + b + eng + units).count(comment) == 1
    assert comment + "\nint work_b(int x)\n" in b


@pytest.mark.skipif(shutil.which("gcc") is None, reason="no gcc")
def test_the_macros_units_build_and_do_what_the_file_did(here, tmp_path):
    whole = tmp_path / "whole"
    (tmp_path / "eng_whole.c").write_text(MACROS)
    subprocess.run(["gcc", "-Wall", "-Werror", str(tmp_path / "eng_whole.c"), "-o", str(whole)], check=True)
    split_macros(here)
    src = here / "src"
    prog = tmp_path / "split"
    subprocess.run(["gcc", "-Wall", "-Werror", "-I", str(src), str(src / "eng.c"), str(src / "eng_a.c"),
                    str(src / "eng_b.c"), "-o", str(prog)], check=True)
    before = subprocess.run([str(whole)], capture_output=True, text=True, check=True).stdout
    after = subprocess.run([str(prog)], capture_output=True, text=True, check=True).stdout
    assert after == before == "11 15\n"
