"""Compile the actual free camera and settings code, and drive it without the game.

Cut by text: the settings file code from src/nv2a_gl/nv2a_settings.c,
unchanged. nv2a_settings.c doesn't link on its own, as the renderer's
header it takes needs SDL's and GL's; port/freecam.c is built whole.

Takes port/freecam.c as it is, built with the in-game menu, and the
settings file code from src/nv2a_gl/nv2a_settings.c verbatim (sdl_cfg_path
through sdl_cfg_set, with nv_window_pref_num between them); test_main.c
stands in for the window's key hook and its mouse look, the controller layout's hook
for the pad's Toggle free camera (src/input/input_remap.c), the menu's
xbox_MenuAdd and input playback's playback_freecam, playback_mouse and
playback_freecam_back (tests/playback drives freecam.c with the real ones). Each
case gets its own settings file, passed as JSRF_SETTINGS_FILE, and its own
run, since the settings are read once.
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
source = """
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
""" + settings + (root / "tests/freecam/test_main.c").read_text(encoding="utf-8")

# case: (settings file or None for none, log lines it must print)
cases = {
    "off": (None, ["[FREECAM] off (settings)"]),
    "turn": ("freecam=1\n", ["[FREECAM] on (settings)", "following camera 00401000 (mode 3)"]),
    "invert": ("freecam=1\ninvert_x=1\ninvert_y=1\n", ["invert x 1 y 1"]),
    "sensitivity": ("freecam=1\nsensitivity_x=10\nsensitivity_y=2.5\r\n",
                    ["sensitivity x 10 y 2.5"]),
    "deadzone": ("freecam=1\ndeadzone=0.5\n", ["deadzone 0.5"]),
    "deadzone_all": ("freecam=1\ndeadzone=1\n", ["deadzone 1"]),
    "fallback": ("freecam=1\nsensitivity_x=2\nsensitivity_x=11\nsensitivity_y=abc\n"
                 "deadzone=-0.1\ninvert_x=yes\ninvert_y=nan\n",
                 ["sensitivity_x=11 is outside 1 to 10; using 5",
                  "sensitivity_y is not a number; using 5",
                  "deadzone=-0.1 is outside 0 to 1; using 0.1",
                  "invert_x is not a number; using 0",
                  "invert_y=nan is outside",
                  "invert x 0 y 0, sensitivity x 5 y 5, deadzone 0.1"]),
    "pitch": ("freecam=1\n", []),
    "steer": ("freecam=1\n", ["steering the camera", "idle: the follow camera is not running"]),
    "reset": ("freecam=1\n", ["from heading -90, pitch 0, as the game put it back behind the player"]),
    "toggle": ("game_dir=/games/jsrf\nfreecam=0\nsensitivity_x=7\n",
               ["[FREECAM] on (F8, the pad or the menu)", "[FREECAM] off (F8, the pad or the menu)",
                "auto centre Off"]),
    "r3": ("freecam=0\n", ["[FREECAM] on (F8, the pad or the menu)",
                           "[FREECAM] off (F8, the pad or the menu)"]),
    "menu": ("freecam=1\n", ["sensitivity x 5 y 5"]),
    "menu_reset": ("freecam=1\ninvert_x=1\nsensitivity_x=8\ndeadzone=0.5\nautocentre=2\nmouse=0\n"
                   "mouse_sensitivity=9\n",
                   ["[FREECAM] on (reset to default (the menu)); invert x 0 y 0, sensitivity x 5 y 5,"
                    " deadzone 0.1, auto centre Off, mouse look on at 5"]),
    "played": ("freecam=0\n", ["[FREECAM] off (yours again, as playback ended); invert x 0 y 0, sensitivity x 5 y 5"]),
    "held": ("freecam=1\n", ["held: its camera did not run; keeping the view", "steering the camera"]),
    "shot_back": ("freecam=1\n", ["[FREECAM] the game's shot on camera 00401000: heading 30, pitch -15"
                                  " from the game's view kept, to ease back to",
                                  "(mode 5) from heading -90, pitch 0, easing back to where it was before the game's shot",
                                  "[FREECAM] easing back: the stick or the mouse took over"]),
    # the player's: the shot cut into (no glide into it between), then the glide out
    "shot_glide": ("freecam=1\n", ["from the game's view kept, to ease back to\n"
                                   "[FREECAM] idle: the follow camera is not running\n"
                                   "[FREECAM] following camera 00401000 (mode 3) from heading 30, pitch 0, where it"
                                   " was before the game's shot, gliding there from the shot's view, the controls"
                                   " following where it glides to",
                                   "[FREECAM] gliding into the game's graffiti shot on camera 00401000,"
                                   " over 12 frames, the controls following the shot's view",
                                   "[FREECAM] glided into the game's shot",
                                   "(mode 3) from heading 30, pitch 0, where it was before the game's shot,"
                                   " gliding there from the shot's view, the controls following where it"
                                   " glides to",
                                   "[FREECAM] gliding into the game's graffiti shot on camera 00401000,"
                                   " over 15 frames\n",
                                   "[FREECAM] glided out of the game's shot",
                                   "[FREECAM] the glide into the game's shot on camera 00401000 let go:"
                                   " its follow camera did not run",
                                   "[FREECAM] the glide out of the game's shot on camera 00401000 let go:"
                                   " its follow camera did not run",
                                   "[FREECAM] off (F8, the pad or the menu)"]),
    # auto centre: centre_<wait>_<ease>, the level's frames and share (port/freecam.c, k_centre)
    "centre_0_0": ("freecam=1\n", ["auto centre Off"]),
    "centre_120_90": ("freecam=1\nautocentre=1\n", ["auto centre Mild"]),
    "centre_90_60": ("freecam=1\nautocentre=2\n", ["auto centre Medium"]),
    "centre_60_30": ("freecam=1\nautocentre=3\n", ["auto centre High"]),
    "centre_30_12": ("freecam=1\nautocentre=4\n", ["auto centre Aggressive"]),
    "centre_0_0_bad": ("freecam=1\nautocentre=5\n", ["autocentre=5 is outside 0 to 4; using 0", "auto centre Off"]),
    # the mouse (port/freecam.c, freecam_frame and freecam_orbit; the window's part is nv2a_window.c's)
    "mouse": ("freecam=1\n", ["mouse look on at 5", "[FREECAM] off (F8, the pad or the menu)"]),
    "mouse_invert": ("freecam=1\ninvert_x=1\ninvert_y=1\n", ["invert x 1 y 1"]),
    "mouse_sensitivity": ("freecam=1\nmouse_sensitivity=10\n", ["mouse look on at 10"]),
    "mouse_fallback": ("freecam=1\nmouse=abc\nmouse_sensitivity=11\n",
                       ["mouse is not a number; using 1",
                        "mouse_sensitivity=11 is outside 1 to 10; using 5", "mouse look on at 5"]),
    "mouse_off": ("freecam=1\nmouse=0\n", ["mouse look off at 5"]),
    "mouse_dropped": ("freecam=1\n", ["held: its camera did not run; keeping the view"]),
    "mouse_centre": ("freecam=1\nautocentre=3\n", ["auto centre High"]),
    "mouse_pitch": ("freecam=1\n", []),
    "mouse_played": ("freecam=1\nmouse=0\n", ["[FREECAM] on (yours again, as playback ended); invert x 0 y 0,"
                                             " sensitivity x 5 y 5, deadzone 0.1, auto centre Off,"
                                             " mouse look off at 5"]),
}

with tempfile.TemporaryDirectory(prefix="freecam-") as directory:
    work = pathlib.Path(directory)
    exe = str(work / "test.exe")
    command = cc + ["-std=c11", "-DNV2A_GL_USE_SDL=1", "-DXBOXRECOMP_MENU=1", "-Iport", "-Isrc",
               "-Isrc/input", "-Isrc/menu", "-pthread", "-x", "c", "-", "src/platform/recomp_log.c", "src/platform/switches.c",
               "port/freecam.c", "-o", exe, "-lm"]
    subprocess.run(command, cwd=root, input=source, text=True, check=True)
    for name, (text, logs) in cases.items():
        path = work / (name + ".cfg")
        if text is not None:
            path.write_bytes(text.encode())
        env = dict(os.environ, JSRF_SETTINGS_FILE=str(path))
        run = subprocess.run([exe, name], env=env, capture_output=True, text=True, timeout=10)
        if run.returncode != 0:
            raise SystemExit(f"{name}: exit {run.returncode}\n{run.stdout}{run.stderr}")
        for line in logs:
            if line not in run.stderr:
                raise SystemExit(f"{name}: no '{line}' in the log:\n{run.stderr}")
        if name == "toggle" and "game_dir=/games/jsrf\n" not in path.read_text():
            raise SystemExit("toggle: F8 lost a line it does not own:\n" + path.read_text())
        print(run.stdout.strip())
print("freecam: all", len(cases), "cases pass")
