# In-game menu format

Every row, box, and line of text in the in-game menu (Dear ImGui, F1 or Back
on a controller) follows these rules, and so does anything added to it later.
The rows are declared in `src/menu/menu.h` and drawn by `src/menu/menu.cpp`;
each menu's rows live with the setting they change (File in
`src/menu/menu_window.cpp`, Display and Graphics in
`src/nv2a_gl/nv2a_window.c`, Shader cache and Purge shaders in
`src/nv2a_gl/nv2a_gl.c`, Display's Draw distance and Building distance, with
Far buildings and Far shadows, in `port/draw_distance.c` and Music info in
pause in `port/music_info.c`, Audio in `port/audio.c`, Input's Controller
layout and Keyboard layout in `src/input/input_remap.c`, its Button prompts
in `src/input/input_prompts.c`, its Free
camera in `port/freecam.c`, and its Camera in `port/camera_scenes.c` (whose
first two ticks, Default cam fix and No skater fade, `port/camera_walls.c`
keeps), Keyboard moves in `port/keyboard_move.c` and Stick
shape in `src/input/stick_shape.c`, Gameplay's Skip intro in
`port/intro.c`, Skip cutscenes in `port/cutscene_skip.c` and Visual indicator
in `port/soul_indicator.c`, Graffiti in `port/random_graffiti_menu.c`,
Developer in `port/developer.c`, with Missions'
rows in `port/missions_menu.c` (its Photo mode's tick in `port/photo_mode.c`
and its Record's in `port/playback.c`),
Playback's in `port/playback.c` and its Far
buildings test in `port/draw_distance.c`). A row marked last goes below any added later
(`last` in `menu.h`). A row can instead go right below another row of its
menu, which it names, whichever of the two was added first (`under` in
`menu.h`): rows added as the game starts can sit among the window's, as Draw
distance and the Building distance submenu sit under the HUD submenu, in the
order they were added. If no row has that
name, it goes at the end of its menu, above the last row, and the log says so
once.

A row can also go in a submenu of its menu, which it names (`group` in
`menu.h`): the submenu is a row of its own (`XBOX_ITEM_GROUP`), with its
label and hint, and holds the rows that name it in the order they were added,
whichever was added first. A submenu nobody has put a row in isn't shown. If
no submenu has that name, the row goes at the end of its menu, above the last
row, and the log says so once. A submenu can sit under a row as other rows
do: Building distance, with Far buildings and Far shadows, sits under HUD,
below Draw distance. Display ends with one, Enhancements, marked last and
added by the window (`nv2a_gl.c`), for what goes beyond the console (Music
info in pause, then See through fix, added by the window). A new
enhancement goes in it, not in Display itself. Graphics
ends with one, Upscaling, marked last and added by the window too, for the
rows that draw the game from sharper copies: Menus and HUD, Buttons (the
button prompts' pictures), Textures, Graffiti, Sharpness, Edge strength,
then Cleanup, a row of two ticks.
Input is five submenus, and nothing else: Controller layout, then Keyboard
layout, added with their rows by `src/input/input_remap.c` (Layouts, below);
Button prompts, added with its row, Style, by `src/input/input_prompts.c`
right after them; Free camera, added with its rows by
`port/freecam.c` (Enable free camera, Auto centre, Invert X, Invert Y,
Sensitivity X, Sensitivity Y, Deadzone, Mouse look, Mouse sensitivity,
then Reset to default); then Behaviour, for how the
game's camera, the keys and the sticks act: Camera, a row of five ticks
(Default cam fix, No skater fade, Graffiti cam, Half pipe cam, then Loop
cam), Keyboard moves, then Stick shape. Each of those three modules adds Behaviour
with its rows, and those after the first add nothing, as a submenu named as
one before it in its menu adds nothing (`group` in
`menu.h`). A new input setting goes in one of them, or in a submenu of its
own. Gameplay, after Input, is submenus too, and nothing else, for how the
game plays: Skips, for the parts of the game a player can leave out (Skip
intro, then Skip cutscenes), then Graffiti, above Graffiti souls (spriteice,
28 November 2026), for random graffiti: Random graffiti (Restart), then its
options, Keep sprayed tags first (spriteice, 27 November 2026), Designs and
Shuffle, all shown whether it is on or not, "less confusing that way"
(`port/random_graffiti_menu.c`). The switch is `random_graffiti` in the
settings file; the options apply at the next area's load (Graffiti soul at
the next soul) and are kept as `graffiti_keep`, `graffiti_designs`,
`graffiti_shuffle_load` and `graffiti_shuffle_soul`. The window adds the
three submenus (`nv2a_gl.c`), in their order, so they keep it whichever
module adds its rows first. A new skip
goes in Skips, and a new gameplay setting in one of Gameplay's submenus, or
in a submenu of its own.

## Wording

- **Sentence case.** The first letter of a phrase is a capital and the rest
  are lower case, as in a sentence: "Aspect ratio", "Shader cache", "Log to
  file", "Purge shaders", "Free camera". This covers menu titles, rows,
  choices, box titles, and buttons.
- Acronyms, names, and axis letters keep their own capitals: SMAA, MSAA, GPU,
  USB, SDL, OpenGL, Dear ImGui, JSRF-PC, "Invert X".
- **Developer's switches are the exception.** Each row under Developer >
  Logging and Developer > Engine switches is the environment variable as
  ticking it sets it: "RECOMP_GL_PROFILE (Restart)" sets it to 1, and
  "RECOMP_GL_VCACHE=0 (Restart)" to 0, for a switch that turns something
  off, and "RECOMP_APU_MIX=xemu (Restart)" to the word the engine reads.
  Developer > Performance's and Developer > Experimental's rows have plain
  names, as "Use P cores (Restart)" and "Random graffiti (Restart)".
- No keyboard shortcuts in a label: "Free camera", not "Free camera (F8)".
  docs/playing.md and the packages' README.txt list the keys.
- A box's message is a whole sentence, ending in a full stop. It must be as
  short as possible, while still conveying the correct message.

## Hints

- Every row but a separator has a hint (`hint` in `menu.h`): what the row
  does, shown in the strip along the bottom while the pad or the pointer is
  on the row, or on its choices or its - and +. If a row has none, or one
  too long, the log says so, for the first such row.
- A hint says what the row does, not how to use the menu, in a sentence
  ending in a full stop: "Sets how far the right stick moves before the
  camera turns." A second, short one may say what it costs ("GPU heavy.",
  "CPU heavy.", "Light on the GPU.") or when it applies ("Applies on
  restart."). It must be as short as possible, and is at most 70 characters
  (`MENU_HINT_LONGEST`), so it fits in two lines at 640 × 480.
- A hint names no key, as a label doesn't.
- A row of choices or ticks may give each its own hint (`choice_hints` in
  `menu.h`), shown in the row's place while the pad or the pointer is on
  that choice, and following the rules above; a choice with none shows the
  row's. Input > Behaviour > Camera gives one for each tick (spriteice's
  card, 22 November 2026). The strip is as tall as the longest of them
  needs too.
- The tests of the modules that add rows (tests/audio, camera_scenes,
  draw_distance, freecam, intro, keyboard_move, stick_shape, music_info,
  soul_indicator, developer) check that each has one.

## (Restart)

- A row whose change needs the game to restart ends its label with
  ` (Restart)`, after its name: "Shader cache (Restart)".
- Choosing it asks first, with the "Are you sure?" box (the row's `confirm`),
  and a question saying what OK does and what is lost: "<Do what>, losing
  unsaved progress?", as in "Apply selection and restart, losing unsaved
  progress?" or Purge shaders' "Delete the shader cache, losing unsaved
  progress?"
- OK saves the change and restarts the game (`sdl_restart` in `nv2a_window.c`).
  Cancel and B change nothing; the pad starts on Cancel.
- **Developer's switches are the exception.** The rows under Developer >
  Logging, Engine switches, Performance, and Experimental are marked
  (Restart) and apply from the next start, but they do not offer to
  restart, so several can be changed first. File > Restart then applies
  them. Log to file changes at once and has no (Restart).
- A row that applies at once has no (Restart) and no box, unless it loses
  progress (File > Exit asks first).

## Boxes

- Every box sits in the middle of the window and cannot be dragged
  (`box_begin` and `box_centre` in menu.cpp). New boxes use them.
- B or Esc is Cancel. A box closes back to the menu it was opened from.
- A bind row's box is the exception (Bind rows, below): B is a button it
  takes, and the pad's Back or F1 is none, so Esc alone shuts it unchanged,
  and only while it waits for a pad. It closes back on its row, in its
  submenu.
- F9's box, Resolution, is the window's own, over the game with no menu
  round it (`menu_build_box` in menu.cpp, put up by `xbox_MenuBox` in
  menu_sdl.cpp). It opens only while the menu is shut, and the game goes on
  behind it. Its title, its text, then a button for each choice, in one
  row, the one in use drawn held down, and Cancel last. A choice applies at
  once and shuts it; Cancel, B and Esc shut it with nothing chosen, and so
  do F9, F1 and the pad's Back. It closes back to the game.

## Bind rows

- A bind row (`XBOX_ITEM_BIND` in `menu.h`) is a control, with the input
  that presses it beside it, in the text's own colour. Choosing it opens a
  box with no buttons, titled with its submenu ("Controller layout"):
  "Press a button for A, or Back for none." for a pad's row, or "Press a
  key or mouse button for A, or F1 for none." for the keyboard's (`takes`).
- The next press it takes is the row's, handed to its `bind`, and reaches
  neither the menu nor the game: a pad's button, or a trigger pressed past
  half way, on any pad; or a key, by its place, or a mouse button. The
  menu finds it in the window's events (`menu_window_event` in
  `menu_window.cpp`, handed SDL's by `xbox_MenuEvent` in `menu_sdl.cpp`).
  A press the row can't have leaves the box waiting, with "That one can't
  be used." under its message.
- The pad's Back and F1 are none (`XBOX_BIND_NO_INPUT`, handed to the row
  as a press), so a control can be left with nothing. As they open and shut
  the menu, neither can be bound, and no layout can shut a player out of
  the menu. There is no cancel but Esc, while the box waits for a pad: it
  shuts the box with nothing handed over.
- Dear ImGui reads the pad itself, so from the box until the pad is let go,
  its pad navigation is held off, and B is no Back: the press that binds,
  or is none, does nothing more in the menu.
- A row whose control has a second input (`bind_second`), as each of
  Keyboard layout's has a second key, takes two presses: "Press a key or
  mouse button for A, or F1 for none.", then "Press a second key or mouse
  button for A, or F1 for none." ("a button", and Back, for a pad's). The
  first is handed to its `bind`, the second to `bind_second`. At either,
  the pad's Back or F1 is none, so a control can be left with nothing:
  Back twice.
- The box closes back on its row, so the next control is a step away.
- A menu path (`menu_path_run` in `menu.h`) stops at a bind row, and
  doesn't run it: its box waits for a press, which a path can't give.

## Layouts

- Input's first two submenus are the layouts (`src/input/input_remap.c`):
  Controller layout, a bind row for each of the game's buttons (A, B, X, Y,
  Black, White, L trigger, R trigger, Start, Back, Left stick click, Right
  stick click, then the d-pad's four), then Toggle free camera, the port's
  own (the free camera's switch, `port/freecam.c`, which the game never
  sees: R3 by default, so Right stick click starts with none); and Keyboard
  layout, a row for each of the sticks' directions, then the game's buttons,
  which keys and mouse buttons press (the free camera's key is F8, the
  window's). Each ends with Reset to default, which puts every row of its
  page back.
- A row shows its control's inputs, by the names the menu gives them ("LB",
  "LT", "Paddle 1"; a key by SDL's name, "Space"; "Mouse right"), two with a
  comma where it has a second ("Space, J"), or None.
- On Controller layout, a press binds that button to the row's control
  alone, and the control that had it gets the row's old button, so the two
  swap. The pad's Back or F1 leaves the control with none.
- On Keyboard layout, a row takes two presses (Bind rows): the control's
  first key, then its second. Either can be none (F1 or the pad's Back; the
  first key again, for the second), so a control can have no key. Each
  goes in its place, and the control that had that key gets the place's
  old key, so the two swap; a key moved between a row's own two places
  swaps them.
- A row can't have the pad's Guide or Back, or the window's keys: F1, F9 to
  F11 and the keys the game binds, as F8. Nor a key SDL has no name for,
  which the settings couldn't keep.
- The layouts are a player's own: no preset sets them (File > Presets).

## Look

- The menu's look is `src/menu/menu_style.cpp`'s, and the setup's window
  (`launcher/setup/setup_ui.cpp`) has the same one: Dear ImGui's dark style
  with the original Xbox's two greens in place of its blue, rounded corners
  (on the green behind a row and the pad's cursor round it too), and rows a
  little further apart than the dark style's, for a pad.
- The console's green (#92C83E), the bright one, is for thin marks on the
  dark: the pad's cursor, a tick in a box, a slider's grab. Its dark green
  (#397C2D) goes behind white text: the row the pad is on, buttons, the open
  menu's title, a box's title bar, and the progress bar.
- White text is at 4.5:1 or more on everything it is drawn on, and the bright
  marks at 3:1 or more, with the game at its brightest or its darkest behind
  the menu. tests/menu_style checks both, and that no colour is left in the
  dark style's blue.
- The game is dimmed behind the menu, and further behind a box: black at
  40% each time (the style's `ModalWindowDimBg`), so the menu reads on the
  brightest stage and a setting's change can still be seen.
- The strip along the bottom, in the bar's colour, shows the row's hint on
  the left and on the right the buttons to press: A Select, B Back, and Back
  Close on a pad, or Enter Select, Esc Back, and F1 Close on the keyboard,
  whichever was pressed last in Input > Button prompts' Auto and Default
  looks; always the keyboard's in its Keyboard look, and always the pad's in
  Xbox, PlayStation and Nintendo, as the game's icons are then. In a bind
  row's box, only the one that leaves its control none: Back None, or F1
  None. Each is the button prompts' picture of it (Cross Select, Circle Back
  and Create Close on a PlayStation pad, the keys' pictures on the
  keyboard), in Default the one Auto would show, which the window makes and
  hands to the menu through one function (`nv_window_prompt_picture`), never
  the layouts': the menu's own buttons can't be moved. Where the window has
  no picture, it is on a cap: A in the dark green and B in a red as dark, as
  the pad colours them, and the rest grey (`menu_style_cap`). Whether the
  strip shows the keys or the pad whatever was pressed, the window says
  through another (`nv_window_prompt_keys`). The strip is as tall as the longest hint
  needs at the window's width, so it stays still as the pad moves.
- Every menu, submenu and list of choices stays between the bar and the
  strip, over neither: one opened low down goes up to fit, and one taller
  than the room between them scrolls, with a scroll bar.
- Colours come from the style alone: nothing in a menu sets one of its own.

## Behaviour

- The menu opens on the bar alone, with nothing dropped down.
- It fades in as it opens and out as it shuts, in a tenth of a second
  (`MENU_FADE_SECONDS` in `menu.h`). As it fades out, it takes no input:
  the controls are the game's again at once.
- B and Esc go back one level, down to the bar.
- A click outside the menus shuts them all, back to the bar. A click outside
  the bar with nothing open does nothing.
- Choosing a row leaves its menu open, so the change can be seen.

## File > Presets

- Presets is File's second row, under About, with a separator
  above and below it, as between About and Restart before it. It is a
  submenu (`XBOX_ITEM_GROUP`): a row for each preset, in this order
  (`XBOX_PRESET` in `menu.h`): Xbox (Restart) and Modern (Restart), which
  change gameplay as well as visuals; a separator; Performance, Balanced
  and Quality, which change only visuals; then a separator and Reset
  (Restart) (spriteice, 23 November 2026; Reset, below). Each preset's
  hint says which it changes, gameplay and visuals or only visuals.
- **Xbox** is the game as the Xbox runs it: 4:3 at Default, the
  Xbox's 640x480, with everything JSRF-PC adds to how it looks and plays
  turned off, and Audio effects on, as the Xbox's own sound has them
  (spriteice, 23 November 2026).
  **Modern** is the author's preferred way to play (spriteice, 23 November
  2026): the HUD at 0.8x; Draw distance, Far buildings and Far shadows at
  3x; MSAA at 4x and no SMAA; anisotropic filtering at 16x; Upscaling's
  Menus and HUD and Textures at 8x, Graffiti at 4x and Buttons off, Sharp,
  Strong, and both Cleanup ticks; Audio effects on; Keyboard moves on
  Camera, Stick shape Square, Button prompts' Style Auto, Camera's Default
  cam fix and Half pipe cam alone ticked, and the free camera on; and
  Gameplay's Skip intro, Skip cutscenes and Visual indicator on.
  **Performance** has the heavy settings at their least: Draw distance,
  Far buildings and Far shadows at 1x, no anti-aliasing and no anisotropic
  filtering, and Upscaling's Textures and Graffiti off. Since b2.2 these
  are the defaults, each taken from its row's own default, so a new
  install, and Reset, start with Performance ticked (spriteice, 23 November
  2026: "New engine defaults to performance").
  **Balanced** is between: Draw distance at 2x, Far buildings and Far
  shadows at 3x, MSAA at 4x in place of SMAA, anisotropic filtering at 8x,
  and Upscaling at 4x but for Buttons. But for its anti-aliasing, these
  were the defaults before b2.2; each is now a value of Balanced's own.
  **Quality** has each graphics and display setting that has a most at its
  most: the last choice, or the most the device has. That takes in Far
  buildings' and Far shadows' All, which draws parts of a map the game
  never shows from where the camera is, such as Dogenzaka Hill's top in its
  sky.
  Every preset but Xbox has Resolution and Aspect ratio at Match screen,
  Music info in pause and See through fix on, and Upscaling's Menus and HUD
  at 4x or more.
- A preset's row is ticked while every row it sets has its value, and
  none is when one differs.
- Choosing Performance, Balanced or Quality applies it at once, with no
  box: it sets each row through its own function, as choosing that row
  would, and saves it as the row does. They set no (Restart) row, so none
  restarts the game: Shader cache and Audio effects are left to the
  player, as Mute is (spriteice's card, 02:00 UTC on 2026-11-21).
- **Xbox and Modern each set a (Restart) row, Audio effects, on**, and
  Xbox another, Gameplay > Graffiti > Random graffiti, off (spriteice's
  card, 3:35pm on 27 November 2026: "Xbox off, the rest leave it"), so
  each row is a (Restart) row, "Xbox (Restart)" and "Modern (Restart)"
  ((Restart), above): each asks first ("Apply Xbox and restart, losing
  unsaved progress?", and the same with Modern), and OK sets every row as
  the others do, keeps each (Restart) row's value for the next start (the
  row's `keep`) and restarts the game once, as any (Restart) row's OK does,
  even with Audio effects already on (spriteice, 23 November 2026). Asking first,
  neither can be chosen by its path (input playback's), as Reset can't.
- **A preset sets every setting but Developer's, and the rows that say a
  preset leaves them alone** (`XBOX_PRESETS_LEFT` in `menu.h`): a player's
  own choices, not a quality setting, each with its own way back to its
  default, as the layouts' rows are (Layouts, above), and the free camera's
  tuning, with its Reset to default (spriteice's card, 22 November 2026),
  its Deadzone too (spriteice's card, 23 November 2026).
  Each remaining setting in Display, Graphics, Audio, Input and Gameplay
  declares its preset values where the row is added (`presets` and either
  `preset` or `tick_presets` in `menu.h`). When a preset uses the default
  for a new install, use the same constant so both change together. That takes in
  Fullscreen, full screen in each, Disable HUD, the HUD shown in each, and
  HUD scale, the HUD at its own size in each but Modern.
- Every row of ticks (`XBOX_ITEM_TOGGLES`) supplies `ticked(i)` for drawing,
  named paths and preset matching. Any nonzero result means on. Rows set by
  presets, such as Camera and Upscaling's Cleanup, also supply `tick_presets`,
  one entry per choice in label order. Set `XBOX_PRESET_BIT(p)` in entry
  `i` when preset `p` wants that choice on. A clear bit means off unless
  `leave` skips the whole row. This keeps the choice count independent of
  integer width. Applying a preset calls the row's pick function once for
  each tick that differs. Shuffle and Developer's pages have no targets.
- A (Restart) row the presets set also has `keep`, which saves a value for
  the next start without restarting. A row that says nothing, or that asks
  first with no `keep`,
  is told once in the log and left alone, as a row with no hint is told.
  File's and Developer's rows are never set, and a submenu
  (`XBOX_ITEM_GROUP`) is no setting, so says nothing.
- **A row the presets set may name presets that leave it** (`leave` in
  `menu.h`, a bit for each): those don't change it, and their tick goes by
  the other rows. Performance, Balanced and Quality, which change only
  visuals, leave each row of Audio, Input and Gameplay that a preset sets,
  and Upscaling's Sharpness, Edge strength and Cleanup
  (`XBOX_PRESETS_LEVELS`; spriteice, 23 November 2026): Xbox sets
  Keyboard moves to Camera, Stick shape to Square, Button prompts' Style to
  Default, Input > Behaviour > Camera's Default cam fix and No skater fade
  off and the game's three shots ticked, Input > Free camera's Enable free
  camera off, Sharpness and Edge strength to Normal with no Cleanup ticks,
  and Gameplay's Skip intro, Skip cutscenes, Visual indicator and Random
  graffiti off; Modern sets each as above but Random graffiti, which it
  leaves; the others leave each as the player has it, each with its own way
  back. Gameplay > Graffiti's options, Keep sprayed tags, Designs and
  Shuffle, are left by every preset (`XBOX_PRESETS_LEFT`): the player's
  own, which do nothing with Random graffiti off. A row every preset leaves is told once in
  the log and left alone.
- The tests of the modules that add rows check their values, and that a
  value a preset takes from a default is what a start with no settings
  gives.
- **Reset** puts every setting back to its default and restarts the game,
  after a box ("Reset every setting to its default and restart, losing
  unsaved progress?"), as Restart asks first (spriteice, 23 November 2026:
  "reset ALL settings to engine defaults after a restart"). The new start
  clears the settings before anything reads one
  (`nv_window_reset_at_start` in `nv2a_settings.c`, the first thing
  `port/main.c` starts), so nothing the run before held can write one
  back. The settings file keeps only the launchers' `game_dir=`, so the
  game isn't asked for again, and the files beside it that hold settings
  go: `remap.cfg`, the layouts, and `developer.cfg`, Developer's switches
  and Missions' skater. The saves, the shader cache, the logs, Missions'
  `start-states.txt` and Playback's recordings are no settings, and stay.
  The game starts full screen, as a new install does. Reset and the
  separator above it are there only where the game can start itself again,
  as Restart is. Its row is "Reset (Restart)", as a row that restarts the
  game is named ((Restart), above; spriteice, 23 November 2026).
  tests/settings_reset checks the clearing, and tests/menu File's rows.

## File > About

- One section per subject, in this order: build info, OS, graphics, SDL,
  OpenGL, Dear ImGui.
- Each section is its name on a line of its own, then each detail on a line
  starting with `-`, the version first where it has one.
- One blank line between sections, and none inside a section.
- A new section follows the same format and goes where it belongs in that
  order (at the end if it fits nowhere else).

For example, on Linux:

```
JSRF-PC
-b1.1

Linux
-Built with Ubuntu Clang 14.0.0

Graphics
-<the graphics card, as its driver names it>

SDL
-2.30.12
-Built against 2.30.12
-x11 video

OpenGL
-<the OpenGL version, as its driver gives it>

Dear ImGui
-1.93.0
```

## Developer

`src/platform/switch_list.h` supplies the page, value, order and label for
Developer switches. `port/developer.c` builds the pages at startup. Keep the
rows in `playing.md` in menu order. `tests/switches` checks the guide and
`tests/developer` checks the menus and settings.

- A new logging switch, an environment variable that adds lines to the log,
  or changes what the engine does only to find a bug and log it, as
  RECOMP_HEAP_GUARD does, also gets a row under Developer > Logging
  (`DEV(LOGGING, "1", 0, NULL)` for a flag).
- A new engine switch, an environment variable that changes what the engine
  does, to compare one way with the other, also gets a row under Developer >
  Engine switches (`DEV(ENGINE, ...)`).
- Logging's and Engine switches' rows are in alphabetical order by the
  variable's name, word by word: an underscore comes before any letter, as
  a space would. A new switch goes where it falls in that order.
  tests/developer checks.
- A new performance switch, an environment variable that turns off
  something the engine does by default for speed, also gets a row under
  Developer > Performance (`DEV(PERFORMANCE, ...)`), with a plain label
  for what the engine does, ticked while it does it: "GPU queue (Restart)"
  is ticked by default, and unticking it sets RECOMP_NV2A_QUEUE=0.
  tests/developer checks that every one is ticked by default.
- Use P cores is Performance's first row, and stays the first: a new one
  goes below it. tests/developer checks.
- Performance comes after Engine switches, so it is above Purge shaders
  (added later, by nv2a_gl.c).
- Missions is the submenu right below Performance (`XBOX_GROUP_MISSIONS`,
  added by `port/developer.c`). Its rows are `port/missions_menu.c`'s, made
  as the engine starts from the game's own files and the names in its
  program, so nothing of the game's, its missions, levels or characters, is
  written into the repository. In this order: Character, a line, Load
  game, a line, Photo mode, a tick (`port/photo_mode.c`'s, not kept),
  Record, a tick (`port/playback.c`'s, not kept), a line, then the levels.
  Each level is a choice of its missions, and the levels share one
  function, which each row tells which level it is
  (`pick_with` and `data` in `menu.h`). tests/developer and tests/missions
  check.
- Playback is the submenu right below Missions (`XBOX_GROUP_PLAYBACK`,
  added by `port/developer.c`). Its rows are `port/playback.c`'s, in this
  order: Record (Restart), Stop recording, then Play (Restart), a choice
  of the recordings found as the engine starts, newest first, shown only
  when there is one. Record and Play ask first and restart, as a (Restart)
  row does; Stop recording applies at once. A recording's steps can't run
  Record or Play, as `menu_path_run` refuses a row that asks first.
  tests/developer and tests/playback check.
- A new experiment, an environment variable that tries out a change that may
  become the default later, also gets a row, but under Developer >
  Experimental (`DEV(EXPERIMENTAL, ...)`), with a plain label.
  Sun flare fix (JSRF_SUN_FIX, `port/sun_flare.h`) is one. One that
  becomes a setting leaves for its own menu, as random graffiti left for
  Gameplay > Graffiti in b3. Experimental is the menu's last row, and is
  shown only while it has one.
- A switch that works on some platforms only has a row on those alone, as
  RECOMP_CPU_PROFILE (Linux and Windows) and Use P cores (Linux) do. A
  variable that takes a value, such as an address, is not a switch and has
  no row, unless one word of it is a switch: its row sets that word, as
  RECOMP_APU_MIX=xemu does.
