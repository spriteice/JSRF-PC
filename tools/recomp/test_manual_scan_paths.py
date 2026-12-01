"""--exclude-manual reads several C files, and a folder as every .c and .h
file in it.

The overrides are a file for each subsystem in port/overrides/ (b3 row
9b). The recompiler's scan has to see all of them, as the build compiles
all of them: an override the scan misses is generated too and linked
twice, and one it invents is skipped and linked never.
"""
import os
import tempfile

from tools.recomp.manual_scan import (definition_names, entry_hooks, scan,
                                      sources)

CAMERA = """
void sub_00011000(void) { g_esp += 4; }
extern void sub_00022000_gen(void);
void sub_00022000(void) { sub_00022000_gen(); }
#if 0
"""
# An `#if 0` left open at the end of one file closes nothing in the next.

SOUND = """
void sub_00033000(void)
{
    sub_00044000();
}
void sub_00055000_enter(void) { }
#if 0
void sub_00066000(void) { }
#endif
"""

# The folder's header: a wrap it declares, a function its comment names,
# and a declaration, which is not a definition.
HEADER = """
extern void sub_000AA000_gen(void);
void sub_000CC000(void);
/* sub_000BB000 draws it */
"""

NOT_C = "void sub_00077000(void) { }\n"


def _tree():
    root = tempfile.mkdtemp()
    folder = os.path.join(root, "overrides")
    os.mkdir(folder)
    for name, text in (("sound.c", SOUND), ("camera.c", CAMERA),
                       ("overrides.h", HEADER), ("notes.txt", NOT_C)):
        with open(os.path.join(folder, name), "w", encoding="utf-8") as fh:
            fh.write(text)
    single = os.path.join(root, "manual.c")
    with open(single, "w", encoding="utf-8") as fh:
        fh.write("void sub_00088000(void) { }\n")
    return root, folder, single


def test_a_folder_is_its_c_and_h_files_by_name():
    _, folder, single = _tree()
    assert sources(folder) == [os.path.join(folder, "camera.c"),
                               os.path.join(folder, "overrides.h"),
                               os.path.join(folder, "sound.c")]
    assert sources([single, folder]) == [single] + sources(folder)
    assert sources(single) == [single]


def test_a_folder_scans_as_its_files_together():
    _, folder, _ = _tree()
    skip, wrap, referenced = scan(folder)
    assert skip == {0x00011000, 0x00022000, 0x00033000}
    assert wrap == {0x00022000, 0x000AA000}
    assert {0x00011000, 0x00022000, 0x00033000, 0x00044000, 0x000BB000} <= referenced
    assert 0x00066000 not in skip      # inside a closed `#if 0`
    assert 0x000CC000 not in skip      # the header declares it, which defines nothing
    assert 0x00077000 not in referenced  # a .txt is not read


def test_a_file_and_a_folder_together():
    _, folder, single = _tree()
    skip, _, _ = scan([single, folder])
    assert skip == {0x00088000, 0x00011000, 0x00022000, 0x00033000}
    assert definition_names([single, folder]) == {
        "sub_00088000", "sub_00011000", "sub_00022000", "sub_00033000"}
    assert entry_hooks([single, folder]) == {0x00055000}


def test_a_missing_path_is_said_and_the_rest_still_scanned(capsys):
    _, folder, _ = _tree()
    gone = os.path.join(folder, "gone.c")
    skip, _, _ = scan([gone, folder])
    assert skip == {0x00011000, 0x00022000, 0x00033000}
    assert gone in capsys.readouterr().err


def test_nothing_to_scan_excludes_nothing(capsys):
    root, _, _ = _tree()
    empty = os.path.join(root, "empty")
    os.mkdir(empty)
    assert scan(empty) == (set(), set(), set())
    assert scan([os.path.join(root, "gone.c")]) == (set(), set(), set())
    assert "excluding nothing" in capsys.readouterr().err


def test_one_file_reads_as_before():
    _, _, single = _tree()
    assert scan(single)[0] == scan([single])[0] == {0x00088000}
