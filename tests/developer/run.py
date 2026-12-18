"""Compile the Developer menu's start-up and restart steps, and drive them without the game.

Takes port/developer.c as it is, and the settings file,
src/nv2a_gl/nv2a_settings.c, linked as it is (with nv2a_wide.c and
nv2a_scale.c, for the widescreen shapes it reads), as tests/freecam does.
Each case gets its own folder with a settings file, passed as
JSRF_SETTINGS_FILE, and developer.cfg beside it, and its own run, with its
output going to a log file as the launchers' does. Requires GCC on PATH,
including MinGW on Windows.
CC, when set, is the compiler instead of gcc.
"""
import os
import pathlib
import shlex
import subprocess
import sys
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
cc = shlex.split(os.environ.get("CC", "gcc"))
source = """
#include <stdio.h>
#include "platform/recomp_log.h"
#include <stdlib.h>
#include <string.h>
#include "platform/switches.h"
#include "nv2a_gl/nv2a_settings.h"
""" + (root / "tests/developer/test_main.c").read_text(encoding="utf-8")

# case: (settings file, developer.cfg, environment, lines the log must have,
# lines it must not)
switches = ("RECOMP_GL_PROFILE", "RECOMP_LOCK_WATCH", "RECOMP_GL_STENCILVIS",
            "RECOMP_GL_VCACHE", "RECOMP_APU_MIX", "JSRF_SUN_FIX", "JSRF_SKATE_OVERLAP")
cases = {
    "none": (None, None, {},
             [f"{when}: {name}=-" for when in ("started", "restarting") for name in switches],
             ["[DEV]"]),
    "switches": (None, "RECOMP_GL_PROFILE=1\nRECOMP_LOCK_WATCH=0\n", {},
                 ["[DEV] RECOMP_GL_PROFILE=1 from developer.cfg",
                  "started: RECOMP_GL_PROFILE=1", "started: RECOMP_LOCK_WATCH=-",
                  "restarting: RECOMP_GL_PROFILE=-", "restarting: RECOMP_LOCK_WATCH=-"], []),
    "environment": (None, "RECOMP_GL_PROFILE=1\n", {"RECOMP_GL_PROFILE": "2"},
                    ["started: RECOMP_GL_PROFILE=2", "restarting: RECOMP_GL_PROFILE=2"],
                    ["from developer.cfg"]),
    # Engine switches: one ticked to 1, one ticked to 0 (RECOMP_GL_VCACHE=0).
    "engine": (None, "RECOMP_GL_STENCILVIS=1\nRECOMP_GL_VCACHE=0\n", {},
               ["[DEV] RECOMP_GL_STENCILVIS=1 from developer.cfg",
                "[DEV] RECOMP_GL_VCACHE=0 from developer.cfg",
                "started: RECOMP_GL_STENCILVIS=1", "started: RECOMP_GL_VCACHE=0",
                "restarting: RECOMP_GL_STENCILVIS=-", "restarting: RECOMP_GL_VCACHE=-"], []),
    # Unticked: off for one set to 1, and the engine's own 1 for one set to 0.
    "engine_unticked": (None, "RECOMP_GL_STENCILVIS=0\nRECOMP_GL_VCACHE=1\n", {},
                        ["started: RECOMP_GL_STENCILVIS=-", "started: RECOMP_GL_VCACHE=-"],
                        ["[DEV]"]),
    # The one switch whose value is a word: ticked (1 in developer.cfg), xemu.
    "mix": (None, "RECOMP_APU_MIX=1\n", {},
            ["[DEV] RECOMP_APU_MIX=xemu from developer.cfg",
             "started: RECOMP_APU_MIX=xemu", "restarting: RECOMP_APU_MIX=-"], []),
    "mix_unticked": (None, "RECOMP_APU_MIX=0\n", {},
                     ["started: RECOMP_APU_MIX=-"], ["[DEV]"]),
    # The rows b1.4 took out, each of which turned a released fix back (the
    # release checklist's step 2): a developer.cfg from b1.3 with each ticked
    # puts none of them in the environment.
    "retired": (None, "RECOMP_GL_CURTAIN=1\nRECOMP_GL_IMMEDIATE=0\nRECOMP_GL_NOPRECZ=1\n"
                "RECOMP_GL_NOREVZ=1\nRECOMP_GL_TEX_ONESAMPLER=1\nRECOMP_GL_TEXGEN=0\n"
                "RECOMP_GL_TITLE_MIPS=0\n", {}, ["started:"], ["[DEV]"]),
    "log_off": ("game_dir=/games/jsrf\nlogging=0\n", None, {},
                ["Log to file off", "restarting:"], ["started:"]),
    "log_on": ("logging=1\n", None, {}, ["started:", "restarting:"], ["Log to file off"]),
}
# The CPU profile (port/cpuprof.c), Linux's and Windows' only: started from
# developer.cfg, with its last report as the restart stops it.
linux = sys.platform.startswith("linux")
profiled = linux or sys.platform == "win32"
cases["cpu_profile"] = (None, "RECOMP_CPU_PROFILE=1\n", {},
                        ["[DEV] RECOMP_CPU_PROFILE=1 from developer.cfg", "[CPUPROF] on:",
                         "[CPUPROF] the last "] if profiled else ["started:"],
                        [] if profiled else ["CPU_PROFILE", "[CPUPROF]"])

# The GPU queue, the engine's way since b1.2 and a switch under Performance
# that turns it off: ticked, 0 in developer.cfg, into the environment. A developer.cfg
# from b1.1, where it was an experiment, keeps what was chosen there: ticked
# (1) is the engine's way now, so nothing is set.
cases["queue_off"] = (None, "RECOMP_NV2A_QUEUE=0\n", {},
                      ["[DEV] RECOMP_NV2A_QUEUE=0 from developer.cfg", "started:"], [])
cases["queue_from_b1_1"] = (None, "RECOMP_NV2A_QUEUE=1\n", {}, ["started:"], ["[DEV]"])

# Use P cores (port/pcores.c), Linux's only and on by default: with nothing
# in developer.cfg, or the 1 that b1.2's test builds kept when it was off by
# default, it starts; unticked, 0 in developer.cfg, it doesn't (tests/pcores
# tests the rest).
cases["p_cores"] = (None, None, {}, ["[PCORES] RECOMP_P_CORES"] if linux else ["started:"],
                    ["[DEV]"] if linux else ["P_CORES", "[PCORES]"])
cases["p_cores_kept_1"] = (None, "RECOMP_P_CORES=1\n", {},
                           ["[PCORES] RECOMP_P_CORES"] if linux else ["started:"],
                           ["[DEV]"] if linux else ["P_CORES", "[PCORES]"])
cases["p_cores_off"] = (None, "RECOMP_P_CORES=0\n", {},
                        ["[DEV] RECOMP_P_CORES=0 from developer.cfg", "started:"] if linux else ["started:"],
                        ["[PCORES]"] if linux else ["P_CORES", "[PCORES]"])

# Display pacing (nv2a_display_clock.c), Linux's only and on by default: a
# switch under Performance that turns it off, ticked, 0 in developer.cfg
# (tests/display_clock tests the rest).
cases["pace_display_off"] = (None, "RECOMP_PACE_DISPLAY=0\n", {},
                             ["[DEV] RECOMP_PACE_DISPLAY=0 from developer.cfg", "started:"] if linux
                             else ["started:"],
                             [] if linux else ["PACE_DISPLAY"])

# D3D's wait for the GPU asleep (nv2a_pb_fence.c) and DXT textures handed
# over as they are (nv2a_tex_cache.c), both on by default: switches under
# Performance that turn them off, ticked, 0 in developer.cfg
# (tests/fence_wait and tests/tex_decode test the rest).
cases["fence_wait_off"] = (None, "RECOMP_FENCE_WAIT=0\n", {},
                           ["[DEV] RECOMP_FENCE_WAIT=0 from developer.cfg", "started:"], [])
cases["dxt_off"] = (None, "RECOMP_GL_DXT=0\n", {},
                    ["[DEV] RECOMP_GL_DXT=0 from developer.cfg", "started:"], [])

# The game's camera log, a switch in Logging that port/overrides/camera.c
# reads: from developer.cfg into the environment like the others.
cases["camera_log"] = (None, "JSRF_CAM_LOG=1\n", {},
                       ["[DEV] JSRF_CAM_LOG=1 from developer.cfg", "started:"], [])

# The mission flow's log, each step a mission reaches, which
# port/overrides/flow.c reads too.
cases["flow_log"] = (None, "JSRF_FLOW_LOG=1\n", {},
                     ["[DEV] JSRF_FLOW_LOG=1 from developer.cfg", "started:"], [])

# Talks and the event manager's calls, read by port/overrides/events.c too.
cases["talk_log"] = (None, "JSRF_TALK_LOG=1\n", {},
                     ["[DEV] JSRF_TALK_LOG=1 from developer.cfg", "started:"], [])

# Where skaters are posed, a switch whose value is a period, not 1: ticked,
# developer.cfg keeps 1, and the environment gets the period, 0.2 s.
cases["evt_log"] = (None, "JSRF_EVT_LOG=1\n", {},
                    ["[DEV] JSRF_EVT_LOG=0.2 from developer.cfg", "started:"], [])

# The sound library's stream errors (port/adx_err.c), read by its hooks in
# port/overrides/sound.c like the camera log.
cases["adx_err_log"] = (None, "JSRF_ADX_ERR_LOG=1\n", {},
                        ["[DEV] JSRF_ADX_ERR_LOG=1 from developer.cfg", "started:"], [])

# The renderer's timeline probe was Logging's, until it was retired with its
# switch. A developer.cfg from then keeps RECOMP_GL_TIMELINE=1, which no
# longer goes into the environment.
cases["timeline_retired"] = (None, "RECOMP_GL_TIMELINE=1\n", {}, ["started:"], ["[DEV]"])

# The last experiment must be omitted from the next process too.
cases["sun_log"] = (None, "JSRF_SUN_LOG=1\n", {},
                    ["[DEV] JSRF_SUN_LOG=1 from developer.cfg", "started:"], [])
cases["skate_overlap"] = (None, "JSRF_SKATE_OVERLAP=1\n", {},
                          ["started: JSRF_SKATE_OVERLAP=1", "restarting: JSRF_SKATE_OVERLAP=-"], [])
cases["sun_fix"] = (None, "JSRF_SUN_FIX=1\n", {},
                    ["[DEV] JSRF_SUN_FIX=1 from developer.cfg", "started: JSRF_SUN_FIX=1",
                     "restarting: JSRF_SUN_FIX=-"], [])

# The audio effects were Experimental's, until they became Audio > Audio
# effects, kept as audioeffects= in the settings file (port/audio.c,
# tests/audio). A developer.cfg from then keeps RECOMP_APU_GPFX=1, which
# no longer goes into the environment.
cases["audio_effects_moved"] = (None, "RECOMP_APU_GPFX=1\n", {}, ["started:"], ["[DEV]"])

# Random graffiti was Experimental's, until it became Gameplay > Graffiti >
# Random graffiti, kept as random_graffiti= in the settings file
# (port/random_graffiti_menu.c, which takes a developer.cfg's
# JSRF_RANDOM_GRAFFITI=1 from then once). It no longer goes into the
# environment from here.
cases["random_graffiti_moved"] = (None, "JSRF_RANDOM_GRAFFITI=1\n", {}, ["started:"], ["[DEV]"])

with tempfile.TemporaryDirectory(prefix="developer-") as directory:
    work = pathlib.Path(directory)
    exe = str(work / "test.exe")
    menu_exe = str(work / "menu.exe")
    command = cc + ["-std=c11", "-Wall", "-Wextra", "-DNV2A_GL_USE_SDL=1",
               "-pthread", "-Isrc", "-x", "c", "-",
               "src/nv2a_gl/nv2a_settings.c", "src/nv2a_gl/nv2a_wide.c", "src/nv2a_gl/nv2a_scale.c",
               "src/platform/recomp_log.c", "port/developer.c", "-x", "none",
               "port/cpuprof.c", "port/pcores.c", "src/platform/switches.c", "-lm"]
    subprocess.run([*command, "-o", exe], cwd=root, input=source, text=True, check=True)
    subprocess.run([*command, "-DXBOXRECOMP_MENU=1", "-Isrc/menu", "-Wl,--wrap=switch_menu", "-o", menu_exe],
                   cwd=root, input=source, text=True, check=True)
    for name, (settings_text, dev_text, extra, want, unwanted) in cases.items():
        folder = work / name
        folder.mkdir()
        if settings_text is not None:
            (folder / "settings.cfg").write_text(settings_text)
        if dev_text is not None:
            (folder / "developer.cfg").write_text(dev_text)
        env = {k: v for k, v in os.environ.items()
               if k not in (*switches, "RECOMP_CPU_PROFILE", "RECOMP_NV2A_QUEUE", "RECOMP_P_CORES",
                            "RECOMP_PACE_DISPLAY", "RECOMP_FENCE_WAIT", "RECOMP_GL_DXT",
                            "JSRF_CAM_LOG", "JSRF_EVT_LOG", "JSRF_FLOW_LOG", "JSRF_TALK_LOG",
                            "JSRF_ADX_ERR_LOG", "RECOMP_APU_GPFX", "JSRF_RANDOM_GRAFFITI",
                            "JSRF_SUN_LOG")}
        env.update(extra, JSRF_SETTINGS_FILE=str(folder / "settings.cfg"))
        log = folder / "last-run.log"
        with open(log, "w") as out:
            run = subprocess.run([exe], env=env, stdout=out, stderr=out, timeout=10)
        text = log.read_text()
        if run.returncode != 0:
            raise SystemExit(f"{name}: exit {run.returncode}\n{text}")
        for line in want:
            if line not in text:
                raise SystemExit(f"{name}: no '{line}' in the log:\n{text}")
        for line in unwanted:
            if line in text:
                raise SystemExit(f"{name}: '{line}' in the log:\n{text}")
        if settings_text is not None and (folder / "settings.cfg").read_text() != settings_text:
            raise SystemExit(f"{name}: the settings file changed:\n" + (folder / "settings.cfg").read_text())

    # The menu's pages, in the order they are shown: Logging, Engine switches,
    # then Performance, whose first row is Use P cores and stays so, then
    # Experimental, the last, shown while it has an experiment. Performance's
    # rows are what the engine does by default, all ticked with nothing in
    # developer.cfg; the GPU queue's 0 there unticks its row alone.
    def menu(dev_text, large=False):
        folder = work / f"menu-{large}-{len(dev_text)}"
        folder.mkdir()
        if dev_text:
            (folder / "developer.cfg").write_text(dev_text)
        env = {k: v for k, v in os.environ.items() if not k.startswith(("RECOMP_", "JSRF_"))}
        env.update(JSRF_SETTINGS_FILE=str(folder / "menu.cfg"))
        if large:
            env["JSRF_TEST_LONG_PAGE"] = "1"
        run = subprocess.run([menu_exe], env=env, capture_output=True, text=True, timeout=10)
        pages, ticks, shown = {}, {}, []
        for line in run.stderr.splitlines():
            if line.startswith("[ROWS] "):
                shown = line[len("[ROWS] "):].split(" | ")
            elif line.startswith("[MENU] "):
                label, _, rows = line[len("[MENU] "):].partition(": ")
                pages[label] = rows.split(" | ")
            elif line.startswith("[TICKS] "):
                # A 1 or a 0 for each row, first to last: the row's bit.
                label, _, bits = line[len("[TICKS] "):].partition(": ")
                ticks[label] = int(bits[::-1] or "0", 2)
        if run.returncode != 0 or list(pages) != ["Logging", "Engine switches", "Performance",
                                                   "Experimental"]:
            raise SystemExit(f"menu: exit {run.returncode}, pages {list(pages)}\n{run.stderr}")
        # The menu's rows: Missions, a submenu port/missions_menu.c fills,
        # right below Performance (spriteice, 15 November 2026), then
        # Playback, which port/playback.c fills, then Experimental.
        if shown != ["Log to file", "Logging", "Engine switches", "Performance", "Missions",
                     "Playback", "Experimental"]:
            raise SystemExit(f"menu: the Developer menu's rows are {shown}")
        return pages, ticks
    pages, ticks = menu("")
    perf = ["Use P cores (Restart)"] if linux else []
    pace = ["Display pacing (Restart)"] if linux else []
    if pages["Performance"] != [*perf, "GPU queue (Restart)", *pace,
                                "Sleep while waiting for the GPU (Restart)",
                                "Compressed textures direct (Restart)"]:
        raise SystemExit(f"menu: Performance's rows are {pages['Performance']}")
    every = (1 << len(pages["Performance"])) - 1
    if (ticks["Performance"] != every or ticks["Engine switches"] or ticks["Logging"]
            or ticks["Experimental"]):
        raise SystemExit(f"menu: with nothing changed, the ticks are {ticks}")
    # Experimental's rows, each with a name of its own, unticked until asked for.
    if pages["Experimental"] != ["Sun flare fix (Restart)", "Skate push overlap (Restart)"]:
        raise SystemExit(f"menu: Experimental's rows are {pages['Experimental']}")
    queue = 1 << len(perf)
    pages, ticks = menu("RECOMP_NV2A_QUEUE=0\n")
    if ticks["Performance"] != every & ~queue:
        raise SystemExit(f"menu: with the GPU queue off, Performance's ticks are {ticks['Performance']}")
    if any(name in row for row in pages["Engine switches"]
           for name in ("RECOMP_NV2A_QUEUE", "RECOMP_P_CORES", "RECOMP_PACE_DISPLAY",
                        "RECOMP_FENCE_WAIT", "RECOMP_GL_DXT")):
        raise SystemExit(f"menu: Engine switches' rows are {pages['Engine switches']}")
    if any(row not in pages["Logging"]
           for row in ("JSRF_ADX_ERR_LOG (Restart)",
                       "JSRF_EVT_LOG=0.2 (Restart)", "JSRF_FLOW_LOG (Restart)",
                       "JSRF_TALK_LOG (Restart)", "JSRF_SUN_LOG (Restart)")):
        raise SystemExit(f"menu: Logging's rows are {pages['Logging']}")
    # Logging's and Engine switches' rows are in alphabetical order by name,
    # word by word: an underscore comes before any letter, as a space would.
    def by_name(row):
        return row.partition(" ")[0].partition("=")[0].replace("_", " ")
    for page in ("Logging", "Engine switches"):
        if pages[page] != sorted(pages[page], key=by_name):
            raise SystemExit(f"menu: the rows of {page} aren't in alphabetical order: {pages[page]}")
    # And each switch ticked in developer.cfg ticks its own row, wherever the
    # order puts it.
    ticked = {"Logging": ["JSRF_ADX_ERR_LOG (Restart)", "RECOMP_LOCK_WATCH (Restart)"],
              "Engine switches": ["RECOMP_GL_VCACHE=0 (Restart)"],
              "Experimental": ["Skate push overlap (Restart)"]}
    pages, ticks = menu("JSRF_ADX_ERR_LOG=1\nRECOMP_LOCK_WATCH=1\nRECOMP_GL_VCACHE=0\n"
                        "JSRF_SKATE_OVERLAP=1\n")
    for page, rows in ticked.items():
        want = sum(1 << pages[page].index(row) for row in rows)
        if ticks[page] != want:
            raise SystemExit(f"menu: {page}'s ticks are {ticks[page]}, not {want} for {rows}")

    # The test-only extended page puts plain flag names first. Check their
    # startup ticks together, as well as each pick and save in check_choices.
    pages, _ = menu("", large=True)
    names = [label.partition(" ")[0] for label in pages["Logging"]]
    selected = (0, 30, 31, 32, 39)
    if len(names) <= max(selected):
        raise SystemExit("menu: extended Logging page too short")
    pages, ticks = menu("".join(f"{names[i]}=1\n" for i in selected), large=True)
    if ticks["Logging"] != sum(1 << i for i in selected):
        raise SystemExit(f"menu: wrong long Logging page or ticks: {pages['Logging']}, {ticks}")
print("developer: all", len(cases), "cases and the menu's pages pass")
