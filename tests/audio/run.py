"""Compile the Audio menu's settings and the settings file code, and drive them without the game.

Cut by text: the settings file code from src/nv2a_gl/nv2a_settings.c,
unchanged. nv2a_settings.c doesn't link on its own: the renderer's header
it takes needs SDL's and GL's.

Takes port/audio.c as it is, built with the in-game menu, and the settings
file code from src/nv2a_gl/nv2a_settings.c verbatim (sdl_cfg_path through
sdl_cfg_set, with nv_window_pref_num between them), as tests/intro does;
test_main.c stands in for the menu, the effects, the sound output and the
restart. Each case gets its own settings file, passed as
JSRF_SETTINGS_FILE, and its own run, since the settings are read once.
Mute, the first row: off with no mute=, which the log doesn't mention, on
with mute=1, which it does; the row changes it at once, without asking or
a restart, and keeps it in the settings file. Audio effects: on with no
audioeffects= or with 1, off with 0, and RECOMP_APU_GPFX in the environment
winning over it. The row keeps its change in the settings file and asks for
a restart; File > Presets > Xbox (Restart) and Modern (Restart) set it on,
through the row's keep, which keeps it for the next start with no restart
of its own, and the other presets leave it. Requires GCC on PATH, including MinGW on Windows.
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
""" + settings + (root / "tests/audio/test_main.c").read_text(encoding="utf-8")

# case: (settings file or None for none, RECOMP_APU_GPFX or None, log lines
# it must print, what the settings file must hold after)
cases = {
    "default": (None, None, ["[AUDIO] effects on (settings)"], None),
    "mute_on": ("mute=1\n", None, ["[AUDIO] effects on (settings)", "[AUDIO] muted (settings)"], None),
    "mute_flip_on": ("game_dir=/games/jsrf\n", None,
                     ["[AUDIO] effects on (settings)", "[AUDIO] muted (the menu)"],
                     "game_dir=/games/jsrf\nmute=1\n"),
    "mute_flip_off": ("game_dir=/games/jsrf\nmute=1\n", None,
                      ["[AUDIO] muted (settings)", "[AUDIO] unmuted (the menu)"],
                      "game_dir=/games/jsrf\nmute=0\n"),
    "on": ("audioeffects=1\n", None, ["[AUDIO] effects on (settings)"], None),
    "off": ("audioeffects=0\n", None, ["[AUDIO] effects off (settings)"], None),
    "env_off": ("audioeffects=1\n", "0",
                ["[AUDIO] effects off (RECOMP_APU_GPFX=0 in the environment, over audioeffects=1)"],
                None),
    "env_on": ("audioeffects=0\n", "1",
               ["[AUDIO] effects on (RECOMP_APU_GPFX=1 in the environment, over audioeffects=0)"],
               None),
    "flip_off": ("game_dir=/games/jsrf\n", None,
                 ["[AUDIO] effects on (settings)", "[AUDIO] effects off from the next start (the menu)"],
                 "game_dir=/games/jsrf\naudioeffects=0\n"),
    "flip_on": ("game_dir=/games/jsrf\naudioeffects=0\n", None,
                ["[AUDIO] effects off (settings)", "[AUDIO] effects on from the next start (the menu)"],
                "game_dir=/games/jsrf\naudioeffects=1\n"),
    "keep_on": ("game_dir=/games/jsrf\naudioeffects=0\n", None,
                ["[AUDIO] effects off (settings)", "[AUDIO] effects on from the next start (the menu)"],
                "game_dir=/games/jsrf\naudioeffects=1\n"),
}

with tempfile.TemporaryDirectory(prefix="audio-") as directory:
    work = pathlib.Path(directory)
    exe = str(work / "test.exe")
    command = cc + ["-std=c11", "-Wall", "-Wextra", "-Wno-unused-function",
               "-DNV2A_GL_USE_SDL=1", "-DXBOXRECOMP_MENU=1", "-Iport", "-Isrc/menu", "-Isrc/apu",
               "-Isrc", "-pthread", "-x", "c", "-", "src/platform/recomp_log.c", "src/platform/switches.c", "port/audio.c",
               "-o", exe]
    subprocess.run(command, cwd=root, input=source, text=True, check=True)
    for name, (text, switch, logs, kept) in cases.items():
        path = work / (name + ".cfg")
        if text is not None:
            path.write_bytes(text.encode())
        env = {k: v for k, v in os.environ.items() if k != "RECOMP_APU_GPFX"}
        env["JSRF_SETTINGS_FILE"] = str(path)
        if switch is not None:
            env["RECOMP_APU_GPFX"] = switch
        run = subprocess.run([exe, name], env=env, capture_output=True, text=True, timeout=10)
        if run.returncode != 0:
            raise SystemExit(f"{name}: exit {run.returncode}\n{run.stdout}{run.stderr}")
        for line in logs:
            if line not in run.stderr:
                raise SystemExit(f"{name}: no '{line}' in the log:\n{run.stderr}")
        if "mute" not in name and "muted" in run.stderr:
            raise SystemExit(f"{name}: not muted, and the log says so:\n{run.stderr}")
        if kept is not None and path.read_text() != kept:
            raise SystemExit(f"{name}: the settings file holds:\n" + path.read_text())
        if kept is None and text is not None and path.read_text() != text:
            raise SystemExit(f"{name}: the settings file changed:\n" + path.read_text())
        print(run.stdout.strip())
print("audio: all", len(cases), "cases pass")
