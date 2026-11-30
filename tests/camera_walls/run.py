"""Compile the follow camera's view kept out of walls (port/camera_walls.c),
its setting and the settings file code, and drive them without the game.

Cut by text: the settings file code from src/nv2a_gl/nv2a_settings.c,
unchanged, for the setting's cases. nv2a_settings.c doesn't link on its
own, as the renderer's header it takes needs SDL's and GL's;
port/camera_walls.c is built whole, once, as the engine builds it (with the
settings file and the in-game menu), and linked into both programs: under
run_all.py --coverage a second build of it would replace the first's counts.

Takes port/camera_walls.c as it is, with test_main.c's made-up world of
planes and boxes in place of the game's line test, one case to a run.
camwall_clear: the eye's line, and lines across where the view starts,
against the ground, a room's corner, a wall along the view, a block's edge,
a corridor, a block beside the player, a pole, gaps narrower than the view
and a wall the player is right against. The game's own eye, where its wall
test put it, at 4:3, 16:9 and 21:9: open ground, and a pole between the
player and the eye, half way or right behind the player, leave it be; a
wall it sits on, turned 50 degrees, cuts the view only once widescreen
widens it, and at 70 degrees at 4:3 too; a wall along the view 0.9 away
only in widescreen; each cut view is cleared by moving across; and under a
half pipe's wall, or behind a wall that came between, it comes in to the
surface. No skater fade's floor (least), where the game draws the player
whole, 15 units of an eye 38.2 out: a wall right by the player and a
corridor whose wall the eye's line meets 5.85 out keep the free camera's
eye at 15; a gap narrower than the view whose corners clear only at 9.9
keeps it on its own line; an eye 10 out keeps all of it, and open ground is
nothing; the game's own eye, behind a wall 5 behind the player, comes in to
it with no floor, and stays at 15 with it, as the free camera's does; the
game's own eye that the game put 10 out keeps all of it; and with the hold
off (No skater fade off, least 0), the free camera's eye comes in to the
wall right by the player, to where the view starts, 2.52 out, as before the
hold. camwall_share and camwall_across: in, or across, at once; held for 20 frames; back by a tenth of the gap a frame; and all the
way out once the camera starts again (camwall_reset). camwall_for: each
camera's own, started again when its key changes, the one seen longest ago
given up for a new one.
Default cam fix (dcamfix=) and No skater fade (noskaterfade=):
the same port/camera_walls.c, with the settings file code from
src/nv2a_gl/nv2a_settings.c verbatim (sdl_cfg_path through sdl_cfg_set, with
nv_window_pref_num between them), as tests/intro does; test_setting.c
stands in for the menu, to see that the file adds no row: the two are
the first ticks of Input > Behaviour > Camera, port/camera_scenes.c's row
(tests/camera_scenes). Default cam fix: off with no dcamfix= and with
dcamfix=0, on with dcamfix=1, and its tick (camwall_flip) turning it off
at once and keeping dcamfix=0. No skater fade: off with no noskaterfade=
and with noskaterfade=0, on with noskaterfade=1, and its tick
(camwall_whole_flip) turning it on at once, off again and on, keeping
noskaterfade=1 with dcamfix= as it was. The hold the two give
(camwall_least): the free camera's eye and the game's with both on, the
free camera's alone with Default cam fix off, neither with No skater fade
off, each as its tick turns it. Each case
gets its own settings file, passed as JSRF_SETTINGS_FILE, and its own run,
since the settings are read once.
Requires GCC on PATH, including MinGW on Windows.
CC, when set, is the compiler instead of gcc.
"""
import os
import pathlib
import shlex
import subprocess
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
cc = shlex.split(os.environ.get("CC", "gcc"))
settings_c = (root / "src/nv2a_gl/nv2a_settings.c").read_text(encoding="utf-8")
settings = settings_c[settings_c.index("void sdl_cfg_path(char *buf, size_t n)"):
                       settings_c.index("/* nv2a_widescreen() asks this when RECOMP_WIDESCREEN is not set. */")]
setting_source = """
#include <stdio.h>
#include "platform/recomp_log.h"
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "platform/switches.h"
#if defined(_WIN32)
#  include <direct.h>
#  define mkdir(path, mode) _mkdir(path)
#endif
""" + settings + (root / "tests/camera_walls/test_setting.c").read_text(encoding="utf-8")

# case: log lines it must print. camwall_clear's by: 0 nothing, 1 the eye's
# line, 2 coming in, 3 no room, 4 moving across, 5 as near as it goes
cases = {
    "wall": [],
    "across": [],
    "clear_open": ["clear_open: share 1.0000, 0.00 across, by 0, 5 lines"],
    "clear_back": ["clear_back: share 0.6000, 0.00 across, by 1"],
    "clear_floor": ["clear_floor: share 1.0000", "by 4"],
    "clear_room_corner": ["clear_room_corner: share 1.0000", "by 4"],
    "clear_alongside": ["clear_alongside: share 1.0000", "by 4"],
    "clear_block_edge": ["clear_block_edge: share 1.0000", "by 4"],
    "clear_corridor": ["clear_corridor: share 0.58", "by 4"],
    "clear_beside_player": ["clear_beside_player: share 1.0000, 0.00 across, by 0, 5 lines"],
    "clear_pole": ["clear_pole: share 1.0000, 0.00 across, by 0, 5 lines"],
    "clear_gap_behind": ["clear_gap_behind: share 0.", "by 2"],
    "clear_narrow": ["clear_narrow: share 1.0000, 0.00 across, by 3"],
    "clear_hugging": ["clear_hugging: share 0.2", "by 5"],
    # the game's own eye (eye_line 0) at 4:3, 16:9 and 21:9
    "game_open": ["game_open 0: share 1.0000, 0.00 across, by 0, 5 lines",
                  "game_open 2: share 1.0000, 0.00 across, by 0, 5 lines"],
    "game_pole": ["game_pole 0: share 1.0000, 0.00 across, by 0, 6 lines",
                  "game_pole 2: share 1.0000, 0.00 across, by 0, 6 lines"],
    "game_pole_near": ["game_pole_near 0: share 1.0000, 0.00 across, by 0, 6 lines",
                       "game_pole_near 2: share 1.0000, 0.00 across, by 0, 6 lines"],
    "game_half_pipe": ["game_half_pipe 0: share 0.4979, 0.00 across, by 1",
                       "game_half_pipe 2: share 0.4979, 0.00 across, by 1"],
    "game_wall_between": ["game_wall_between 0: share 0.5000, 0.00 across, by 1",
                          "game_wall_between 2: share 0.5000, 0.00 across, by 1"],
    "game_wall_50": ["game_wall_50 0: share 1.0000, 0.00 across, by 0",
                     "game_wall_50 1: share 1.0000", "game_wall_50 2: share 1.0000"],
    "game_wall_70": ["game_wall_70 0: share 1.0000", "game_wall_70 2: share 1.0000"],
    "game_alongside": ["game_alongside 0: share 1.0000, 0.00 across, by 0",
                       "game_alongside 1: share 1.0000", "game_alongside 2: share 1.0000"],
    # the free camera's floor (least), 15 units of 38.2: where the game
    # draws the player whole
    "least_hugging": ["least_hugging: share 0.3927, 0.00 across, by 5"],
    "least_hugging_off": ["least_hugging_off: share 0.0661, 0.00 across, by 5"],
    "least_corridor": ["least_corridor: share 0.3927, 0.00 across, by 5"],
    "least_gap": ["least_gap: share 1.0000, 0.00 across, by 3"],
    "least_short": ["least_short: share 1.0000, 0.00 across, by 5",
                    "least_short open: share 1.0000, 0.00 across, by 0, 5 lines"],
    "least_game": ["least_game: share 0.1309, 0.00 across, by 1",
                   "least_game held: share 0.3927, 0.00 across, by 5",
                   "least_game free: share 0.3927, 0.00 across, by 5"],
    "least_game_short": ["least_game_short: share 1.0000, 0.00 across, by 5"],
    "cameras": [],
}

# Default cam fix and No skater fade: case: (settings file or None for
# none, log lines it must print)
setting_cases = {
    "default": (None, ["[CAMWALL] default cam fix off (settings)",
                       "[CAMWALL] no skater fade off (settings)"]),
    "on": ("dcamfix=1\n", ["[CAMWALL] default cam fix on (settings)",
                           "[CAMWALL] no skater fade off (settings)"]),
    "off": ("dcamfix=0\n", ["[CAMWALL] default cam fix off (settings)"]),
    "flip": ("game_dir=/games/jsrf\ndcamfix=1\nnoskaterfade=1\n",
             ["[CAMWALL] default cam fix on (settings)", "[CAMWALL] no skater fade on (settings)",
              "[CAMWALL] default cam fix off (the menu)"]),
    "whole_on": ("dcamfix=1\nnoskaterfade=1\n", ["[CAMWALL] no skater fade on (settings)"]),
    "whole_off": ("noskaterfade=0\n", ["[CAMWALL] no skater fade off (settings)"]),
    "whole_flip": ("game_dir=/games/jsrf\ndcamfix=0\n",
                   ["[CAMWALL] no skater fade off (settings)",
                    "[CAMWALL] no skater fade on (the menu)",
                    "[CAMWALL] no skater fade off (the menu)"]),
    "whole_game": ("dcamfix=1\n",
                   ["[CAMWALL] default cam fix on (settings)",
                    "[CAMWALL] no skater fade off (settings)",
                    "[CAMWALL] no skater fade on (the menu)",
                    "[CAMWALL] no skater fade off (the menu)"]),
}

with tempfile.TemporaryDirectory(prefix="camera_walls-") as directory:
    work = pathlib.Path(directory)
    walls = str(work / "camera_walls.o")
    subprocess.run(cc + ["-std=c11", "-Wall", "-Wextra", "-DNV2A_GL_USE_SDL=1", "-DXBOXRECOMP_MENU=1",
                         "-Iport", "-Isrc", "-Isrc/menu", "-c", "port/camera_walls.c", "-o", walls],
                   cwd=root, check=True)
    exe = str(work / "test.exe")
    subprocess.run(cc + ["-std=c11", "-Wall", "-Wextra", "-Iport", "-Isrc/menu",
                         "tests/camera_walls/test_main.c", walls, "src/platform/recomp_log.c", "-o", exe, "-lm"],
                   cwd=root, check=True)
    for name, logs in cases.items():
        run = subprocess.run([exe, name], capture_output=True, text=True, timeout=10)
        if run.returncode != 0:
            raise SystemExit(f"{name}: exit {run.returncode}\n{run.stdout}{run.stderr}")
        for line in logs:
            if line not in run.stderr:
                raise SystemExit(f"{name}: no '{line}' in the log:\n{run.stderr}")
        print(run.stdout.strip())
    exe = str(work / "setting.exe")
    # The settings file code cut from nv2a_settings.c has functions no case calls.
    subprocess.run(cc + ["-std=c11", "-Wall", "-Wextra", "-Wno-unused-function",
                         "-DNV2A_GL_USE_SDL=1", "-DXBOXRECOMP_MENU=1",
                         "-pthread", "-Iport", "-Isrc", "-Isrc/menu", "-x", "c", "-",
                         "src/platform/switches.c", "src/platform/recomp_log.c",
                         "-x", "none", walls, "-o", exe, "-lm"],
                   cwd=root, input=setting_source, text=True, check=True)
    for name, (text, logs) in setting_cases.items():
        path = work / (name + ".cfg")
        if text is not None:
            path.write_bytes(text.encode())
        env = dict(os.environ, JSRF_SETTINGS_FILE=str(path))
        run = subprocess.run([exe, name], env=env, capture_output=True, text=True, timeout=10)
        if run.returncode != 0:
            raise SystemExit(f"setting {name}: exit {run.returncode}\n{run.stdout}{run.stderr}")
        for line in logs:
            if line not in run.stderr:
                raise SystemExit(f"setting {name}: no '{line}' in the log:\n{run.stderr}")
        if name == "flip":
            kept = path.read_text()
            if ("dcamfix=0\n" not in kept or "game_dir=/games/jsrf\n" not in kept
                    or "noskaterfade=1\n" not in kept):
                raise SystemExit("setting flip: the row did not keep dcamfix=0 alone:\n" + kept)
        if name == "whole_flip":
            kept = path.read_text()
            if ("noskaterfade=1\n" not in kept or "dcamfix=0\n" not in kept
                    or "game_dir=/games/jsrf\n" not in kept):
                raise SystemExit("setting whole_flip: the row did not keep noskaterfade=1 alone:\n" + kept)
        print(run.stdout.strip())
print("camera_walls: all", len(cases) + len(setting_cases), "cases pass")
