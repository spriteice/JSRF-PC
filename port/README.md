# The JSRF-specific half

Everything in this repository except this folder and `launcher/` is
title-agnostic machinery — the kernel layer, the NV2A and MCPX models, the
recompilation pipeline. This folder is the part that is about *Jet Set Radio
Future* and nothing else, and these two files are its core.

- **`main.c`** — the port's entry point. Loads the XBE for its data sections,
  maps the Xbox address space, starts the kernel and the hardware models, and
  calls the recompiled entry point. It knows the game's entry-point address
  and where to find its files. Starting itself again, for File > Restart, is
  `restart.c`, linked directly by tests/restart. `restart_init(argv)` keeps
  the original arguments. Startup marks one-shot switches as consumed and
  the menu stages overrides for one synchronous launch. The restart passes
  a private environment to `execve` on Linux (including SteamOS) or a sorted
  Unicode block to `CreateProcessW` on Windows. A failed launch discards the
  menu choices while keeping consumed switches out of later attempts.

- **`overrides/`** — hand-written overrides for individual recompiled
  functions, by guest address, a file for each subsystem (`camera.c`,
  `flow.c`, `sound.c` and the others, each saying at its top what it
  holds), with what they share in `overrides.h`, a row for each override
  (what it is, why, and the bytes it pops) in `override_table.h`, and the
  runtime's own hooks (the indirect calls' lookup and their logs) in
  `recomp_manual.c`. Most are instrumentation that answers a
  specific question about a specific fault, kept because the question tends
  to come back. The comments say which fault each one was written for. A new
  one goes here only when the game function's own logic is the cause
  (docs/project-rules.md, Where code goes 6): a function the lifter got
  wrong is fixed in the recompiler, in `tools/recomp`. It also holds the
  hooks of the port's own features, which add to what the game does with
  nothing in it wrong, such as Skip intro, Music info in pause, the
  graffiti soul indicator and random graffiti. Each hook calls its
  feature's own file in this folder (`intro.c`, `music_info.c`,
  `soul_indicator.c`, `random_graffiti.c`), which holds the feature's
  setting and logic in plain C that a test links. Random graffiti's kept
  tags and their file in the game save's folder are
  `random_graffiti_kept.c`, and Gameplay > Graffiti's rows and settings
  `random_graffiti_menu.c`.

  Define a replacement with `OVERRIDE(00025740)` and a C body. Keep
  the matching row in `override_table.h`. For a wrapper, declare
  `extern void sub_00025740_gen(void);` on its own line so the recompiler
  emits the original body too. Entry hooks (`sub_XXXXXXXX_enter`) run
  inside generated functions and leave the return to them.

  The wrapper in `override_stack.h` runs the same epilogue after an early
  return or a fallthrough. The table counts the four-byte return address
  plus any arguments the callee removes. A generated or delegated call
  that already returned on this frame keeps its result. A zero count
  denotes a non-returning function. `STACK_PROBE_OVERRIDE` accounts for
  the frame allocated by the CRT using the incoming `eax`. Use
  `guest_scratch` and `guest_stack_restore` for temporary storage and
  `guest_call` for a nested call that must restore the caller's registers.

The other files here are the port's own features, each with a comment at
its top saying what it does and where it reaches the game. The game's XPP
code enumerates [USB controllers](../src/usb/README.md) and reads their
reports. After XInputGetState succeeds, `overrides/input.c` passes the
result to `pad.c` for controls and playback. `playback.c` is input
playback (Developer > Playback): the pad as the game read it, the free
camera's switch and tuning, and the Camera ticks for the game's shots
(`camera_scenes.c`), recorded by the game's own frame and played
back, from `pad.c`, from `freecam.c` and from hooks in `overrides/` on
the game's main loop, its loads, its cutscenes, its camera (the view's
heading, and the free camera's angles as it takes over) and its random
numbers (each draw counted, by thread, for the checks); the settings that
change how a run plays are recorded and set for a play through their
modules' own setters (`draw_distance.c`, `intro.c`, `cutscene_skip.c`,
`camera_walls.c`), and the mark that a recording plays
(`playback_mark.c`) is drawn after the soul badge, in the gauge's override
in `overrides/hud.c`. A flat picture command carries its position, radius
and tint to the renderer. The icon never allocates a guest quad batch,
which would shift subsequent draw-list links in the skater trace.
A paired scene-end anchor gates the second A press on the recorded
timeline after the scene's own update. Live play and unpaired scenes use
the three-second window. Drawing the prompt cannot cancel a pending press.
A run started
from Developer > Missions is recorded with where it started
(`missions_started`), and played from there again; a run's folder adds its
steps, run at each flip by the renderer's hook (`playback_flip`), but a
wait for a plain menu, which the game's own thread runs as each pass starts,
told of each plain menu's draw by its override in `overrides/prompts.c`
(`playback_menu_drew`), and with
`--play` a copy of its profile the play runs on; and while a run is recorded
or played, the sound manager's slots are ready a fixed number of the game's
passes after they start loading (`sound_keep.c`, from the sound manager's
update and the sample count its slot step asks, in `overrides/sound.c`), so
what the game waits on there comes on the same frame. Developer >
Missions, for one, is `missions.c`, which starts the game at a story mission
through the game flow's update in `overrides/flow.c`, and `missions_menu.c`,
its rows in the in-game menu, made from the game's own mission files as the
engine starts. Missions' Photo mode row is `photo_mode.c`: the world held
with the game's own hold, the HUD hidden and a camera that flies, through
the map's portals as a skater goes, from hooks in `overrides/` on the
game's main loop (which reads the portals from the game's own list), its
frame's draw, its camera's draw and the set of areas it draws. The message
boxes' A and B and the graffiti save point's Start, drawn flat in the
button prompts' styles, are `prompt_buttons.c`, from the models' draw's and
the node functions' overrides in `overrides/menus.c`: it marks where each
button is, and the renderer draws the style's picture there
(`src/nv2a_gl/nv2a_prompts.h`). The Start's model is the whole speech
bubble, so only its ball's node is taken, and the rest drawn as the game
draws it; its picture is fitted under the bubble's word, where the others
are a quarter larger than the game's.
It also has the mark for a size of a screen's own for its upright buttons,
which nothing writes now: the VS menu's Back is drawn at every menu's size,
and what draws it is still to be found (b3.1 row 9).
The game's lines that name a control (the A or B by its letter, and in the
graffiti editor's help lines the D-pad, the left stick and the triggers in
words) are `prompt_text.c`, from the font calls' overrides there: it knows
each line by its bytes and draws it in pieces, each name's place marked
for the style's pictures the same way. The line itself is marked open
before its pieces and shut after them, and its pictures after its last
piece, so the renderer draws each picture at its letters' depth, just
behind them: what the game draws later behind the text, such as the
loading screen behind the graffiti error's box, can't cover the picture,
and what covers the text, such as a fade, covers it too. The talks' and the missions'
messages, which the game loads from its files into memory of its own,
have no line of the table to be: their names are found by their own bytes
(known bug 81), with the rest of the talk window's page, not yet typed, so
a name it is typing is found whole. The editor's help line scrolls
along a bar of static, in a ticker of the game's own: its override there
gives the game's measure the line's width with its pictures, marks the
ticker's window for them, and in widescreen draws the line in copies along
the bar, coming on at its right end, which `widescreen_menus.c` names among
the editor's parts and has drawn across (known bug 77).

The bulk of the port — the hundreds of thousands of lines of C the pipeline
generates from the XBE — is **not** here and will not be: it is derived from a
copyrighted binary. It is produced on your machine, from your own disc, by the
pipeline in `tools/`.

`CMakeLists.txt` here builds the game from this repository once the generated
code is in `port/recomp/gen` (see the main README), and stamps it with the
version of the git tag the tree is at.
