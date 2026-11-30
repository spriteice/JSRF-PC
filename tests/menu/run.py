"""The in-game menu, without a window, GPU or SDL.

Cut by text: the input layer's gate from src/input/xinput_device.c,
unchanged, as that file doesn't link without the rest of the input layer;
and the window's side of the menu from src/menu/menu_sdl.cpp, unchanged,
as that file needs SDL, a window and OpenGL.

1. The menu's own drawing (src/menu/menu.cpp, with its look,
   menu_style.cpp), driven with a pad: compiled with Dear ImGui's core and
   its null backends (third_party/imgui) as the engine builds them -- no
   exceptions, no RTTI -- and test_main.cpp.
2. The window's side (xbox_MenuFrame, xbox_MenuDraw and xbox_MenuBusy, with
   set_open and the state they share, and xbox_MenuEvent with what finds a
   bind row's press in SDL's events, from src/menu/menu_sdl.cpp), with the
   same and test_window.cpp, which stands in for SDL and the backends.
3. The input layer's gate (menu_gate in src/input/xinput_device.c), taken
   from that file verbatim, with test_gate.c.
5. File's rows (src/menu/menu_sdl.cpp's File section, unchanged), with the
   same and test_file.cpp, which stands in for SDL and the window's
   restarts: the rows in order, Presets' five with a line after Modern, its
   line and Reset, the presets chosen by their paths, and Xbox (Restart) and
   Modern (Restart) by their OK.
4. The window's submenus (src/nv2a_gl/nv2a_window.c, sdl_menu_display), by
   text: Display's Enhancements, at its foot, then Gameplay's, in their
   order, Skips first, then Graffiti, then Graffiti souls. That the menu
   then draws them so needs the window, the test build's menu steps.

Requires a C and a C++ compiler on PATH: cc and c++, or CC and CXX.
"""
import os
import pathlib
import re
import shlex
import subprocess
import sys
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
imgui = root / "third_party/imgui"
here = root / "tests/menu"
cc = shlex.split(os.environ.get("CC", "cc"))
cxx = shlex.split(os.environ.get("CXX", "c++"))

device = (root / "src/input/xinput_device.c").read_text(encoding="utf-8")
start = device.index("extern int nv_window_menu_open(void)")
gate = device[start:device.index("DWORD xbox_InputGetState", start)]
gate_source = ('#include <string.h>\n#include "input/xinput_xbox.h"\n' + gate
               + (here / "test_gate.c").read_text(encoding="utf-8"))


def cut(text, start, end):
    at = text.index(start)
    return text[at:text.index(end, at)]


# 4. The window's submenus, as the window adds them (sdl_menu_display's
# groups): Display's Enhancements, marked last, at its foot; then Gameplay's,
# none marked last, as Gameplay has no other rows: Skips at the top
# (spriteice, 11:52 UTC on 2026-11-15), then Graffiti, above Graffiti souls
# (spriteice, 28 November 2026), then Graffiti souls. Display has no Skips.
gl_window = (root / "src/nv2a_gl/nv2a_window.c").read_text(encoding="utf-8")
groups = cut(cut(gl_window, "void sdl_menu_display(void)\n{", "\n}\n"),
             "static const XBOX_MENU_ITEM groups[] = {", "};")
found = re.findall(r"\{ \.menu = (\w+), \.kind = XBOX_ITEM_GROUP, \.label = (\w+)(, \.last = 1)?", groups)
if found != [("XBOX_MENU_DISPLAY", "XBOX_GROUP_ENHANCEMENTS", ", .last = 1"),
             ("XBOX_MENU_GAMEPLAY", "XBOX_GROUP_SKIPS", ""),
             ("XBOX_MENU_GAMEPLAY", "XBOX_GROUP_GRAFFITI", ""),
             ("XBOX_MENU_GAMEPLAY", "XBOX_GROUP_SOULS", "")]:
    sys.exit(f"menu: the window's submenus are {found}")
if groups.count("{ .menu") != len(found):
    sys.exit("menu: the window's submenus hold a row that isn't a submenu")

window = (root / "src/menu/menu_sdl.cpp").read_text(encoding="utf-8")
file_cut = cut(window, "/* ---- File:", "/* ---- opening and closing")
window_cut = (cut(window, "#define OV_GAME_LINES", "/* ---- File:")
              + cut(window, "/* With g_mu held. */", "/* ---- the calls from the window")
              + cut(window, "/* ---- a bind row's press", "static void scale_to_window(void)")
              + cut(window, "static void scale_to_window(void)", 'extern "C" int xbox_MenuIsOpen(void)'))

with tempfile.TemporaryDirectory(prefix="menu-") as tmp:
    tmp = pathlib.Path(tmp)
    threads = [] if sys.platform == "win32" else ["-pthread"]
    flags = ["-std=c++11", "-O1", "-Wall", "-Wextra",
             "-fno-exceptions", "-fno-rtti", "-fno-threadsafe-statics",
             "-DIMGUI_DISABLE_DEMO_WINDOWS", "-DIMGUI_DISABLE_DEBUG_TOOLS",
             "-DIMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS",
             "-I" + str(root / "src/menu"), "-I" + str(root / "src"), "-I" + str(imgui)]
    # Built once, for both tests.
    shared = [root / "src/menu/menu.cpp", root / "src/menu/menu_style.cpp",
              imgui / "imgui.cpp", imgui / "imgui_draw.cpp",
              imgui / "imgui_tables.cpp", imgui / "imgui_widgets.cpp",
              imgui / "backends/imgui_impl_null.cpp"]
    objects = []
    for source in shared:
        objects.append(str(tmp / (source.stem + ".o")))
        subprocess.run(cxx + flags + ["-c", str(source), "-o", objects[-1]], check=True)
    # The log, which menu.cpp writes to: C, as the engine builds it, by the
    # compiler the rest is built and linked with.
    objects.append(str(tmp / "recomp_log.o"))
    subprocess.run(cxx + ["-x", "c", "-std=gnu11", "-O1", "-c", str(root / "src/platform/recomp_log.c"), "-o", objects[-1]],
                   check=True)

    menu = tmp / "menu_test"
    subprocess.run(cxx + flags + ["-o", str(menu), str(here / "test_main.cpp")] + objects + threads,
                   check=True)
    run = subprocess.run([str(menu)], timeout=60, capture_output=True, text=True)
    sys.stderr.write(run.stderr)
    if run.returncode:
        sys.exit(run.returncode)
    # The rows that say the wrong thing about File > Presets, said in the log
    # (menu.cpp's take_queued) once a check, as a row without a hint is: the
    # first that says nothing (Last row, the first of the rows standing in
    # for the other menus', which say nothing), and the first a preset can't
    # set (the button and the row of too many ticks after it aren't said, but
    # are left alone too, or the test would have failed setting them). And a
    # preset's lines, one a row it changes: a row of ticks' by the ticks'
    # names, or none. And a bind row with no bind, told as it arrives, as is
    # the row of too many ticks for state()'s int without ticked() (menu.h),
    # but not the row of 40 that gives it.
    for line in ["Last row: nothing said about presets",
                 "Asks, keeps nothing: asks first, and keeps nothing for a preset",
                 "Left by all: every preset leaves it, so no preset sets it",
                 "[MENU] preset: Scale (Restart) to 1x, from the next start",
                 "[MENU] preset: Cleanup to none\n",
                 "Broken: a bind row without what it takes, its bind or its text",
                 "Too many ticks: 32 ticks, more than state()'s bits, and no ticked()"]:
        if run.stderr.count(line) != 1:
            sys.exit(f"menu: {line!r} is in the log {run.stderr.count(line)} times, not once")
    # Twice each: the filtering at this device's most, 4x, Quality's, and
    # Balanced's back from Performance's Off; and both ticks, Quality's and
    # Modern's.
    for line in ["[MENU] preset: Filtering to 4x\n", "[MENU] preset: Cleanup to Deblock, Dedither\n"]:
        if run.stderr.count(line) != 2:
            sys.exit(f"menu: {line!r} is in the log {run.stderr.count(line)} times, not twice")
    # Submenus are no setting, so say nothing about presets, and aren't told;
    # nor are rows the presets leave alone, as the layouts' bind rows.
    for line in ["Skips: nothing said about presets", "Enhancements: nothing said about presets",
                 "Controller layout: nothing said about presets", "A: nothing said about presets",
                 "Left stick up: nothing said about presets"]:
        if line in run.stderr:
            sys.exit(f"menu: {line!r} is in the log")

    (tmp / "menu_sdl_cut.inc").write_text(window_cut, encoding="utf-8")
    window_exe = tmp / "window_test"
    subprocess.run(cxx + flags + ["-I" + str(tmp), "-o", str(window_exe), str(here / "test_window.cpp")]
                   + objects + threads, check=True)
    subprocess.run([str(window_exe)], check=True, timeout=60)

    (tmp / "menu_file_cut.inc").write_text(file_cut, encoding="utf-8")
    file_exe = tmp / "file_test"
    subprocess.run(cxx + flags + ["-I" + str(tmp), "-o", str(file_exe), str(here / "test_file.cpp")]
                   + objects + threads, check=True)
    run = subprocess.run([str(file_exe)], timeout=60, capture_output=True, text=True)
    sys.stderr.write(run.stderr)
    if run.returncode:
        sys.exit(run.returncode)
    # Each preset said as it is chosen: Performance, Balanced and Quality
    # twice (chosen again, ticked), Xbox and Modern once (each its OK); and nothing the
    # menu's own checks find in File's rows (menu.cpp's RECOMP_CHECK lines:
    # a hint too long, or none).
    for name, times in (("Xbox", 1), ("Modern", 1), ("Performance", 2), ("Balanced", 2), ("Quality", 2)):
        line = f"[MENU] preset {name} chosen\n"
        if run.stderr.count(line) != times:
            sys.exit(f"menu: {line!r} is in File's log {run.stderr.count(line)} times, not {times}")
    if "[CHECK]" in run.stderr:
        sys.exit("menu: the menu's checks found something in File's rows")

    gate_exe = pathlib.Path(tmp) / "gate_test"
    subprocess.run(cc + ["-std=c11", "-Wall", "-Wextra", "-I" + str(root / "src"),
                         "-x", "c", "-", "-o", str(gate_exe)],
                   input=gate_source, text=True, check=True)
    subprocess.run([str(gate_exe)], check=True, timeout=10)
