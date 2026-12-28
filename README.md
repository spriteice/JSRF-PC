# JSRF-PC

**Status: JSRF-PC is currently being ported to a decompilation project, with a scratch written host layer, to make it truly native. I am still working on b3 slowly as I have time, and the new version will be released in a separate repo when it is ready.**

JSRF-PC is built on
[JSRF Unleashed](https://github.com/JuMatt/JetSetRadioFuture-Unleashed) by
[JuMatt](https://github.com/JuMatt). It aims to add various features and bug
fixes for Linux and Windows, the only platforms it supports, focusing on
compatibility and performance.

> ⚠️ **Written by AI:** All of JSRF-PC's additions to the upstream code are
> written by AI, taking care to test features, fix bugs, and follow the
> project's structure.

**Jet Set Radio Future, statically recompiled to run natively on Linux and
Windows.** The game's own code is translated into C and built as a native
program.

**You need your own, legally acquired copy of the game.** This repository
contains no game files.

## Features

- **In-game menu:** F1, or Back on a controller, for the display, graphics,
  audio, input, gameplay, and developer settings, with a hint for every row.
- **Presets:** Xbox, the game as the Xbox runs it; Modern, the author's
  preferred way to play; and Performance, Balanced, and Quality, which change
  only visuals. A new install starts at Performance, and Reset puts every
  setting back to that. File > Presets.
- **Resolution:** Adjustable resolution scaling, from the Xbox's original
  resolution, up to 4K.
- **True widescreen:** 16:10, 16:9, 21:9, or Match screen. The picture is
  drawn as wide as the shape, so neither axis is stretched, and the HUD and
  menus are laid out across the screen.
- **Anti-aliasing:** MSAA and SMAA _(JuMatt)_, alone or together.
- **Anisotropic filtering:** Sharper textures at an angle.
- **Upscaling:** Sharper menus, HUD, textures, and graffiti, drawn from copies
  of the game's art made with Super-xBR on the fly, with settings for their
  sharpness, edge strength, and cleanup.
- **Draw distance:** Crowds, spray cans, props, traffic, and the police and
  their vehicles drawn up to four times further, or an unlimited distance. Far
  buildings keeps the city's buildings from popping in, as far ahead as you
  choose, and Far shadows draws their shadows.
- **HUD scale:** The HUD at 0.5× to 1.5× its size, each piece keeping its
  place at the screen's edge, or turned off.
- **Free camera:** Modern right-stick and mouse camera controls, with various
  settings, and smooth geometry tracking to keep the camera out of walls. The
  game's own camera shots, the graffiti cam among them, each have a tick in
  Input > Behaviour > Camera, with the free camera on or off, and after one
  the free camera glides back to where you had it.
- **Remapping:** Any button, key, or mouse button on any of the game's
  controls, with two keys for each on the keyboard. Input > Controller layout
  and Input > Keyboard layout.
- **Button prompts:** The game's button icons, and the controls its talks and
  messages name, as your controller's, in Xbox, PlayStation, or Nintendo
  style, or as keys, following your layouts. Auto follows the controller or
  keyboard you last used. Input > Button prompts.
- **Audio effects:** A targeted, discrete sound engine that mimics the original
  hardware's audio effects with minimal performance overhead: 3D audio and
  reverb.
- **Performance:** Smooth frame pacing and optimised engine/renderer on both
  Linux and Windows. On SteamOS, a ROG Xbox Ally X can run the Performance
  preset at a stable 60 fps at just 7 W, and the Modern preset runs at a stable
  60 fps while using 13 W.
- **Music info in pause:** The song playing, its title and artist, drawn in
  the pause menus using the game's font and styling. Can be toggled at any
  time.
- **Skips:** Skip intro leaves out the opening logos, and Skip cutscenes ends
  a story scene at a second press of A. Gameplay > Skips.
- **Graffiti soul indicator:** The soul shown on the HUD while one of an
  area's soul challenges is under way and on track. Gameplay > Graffiti
  souls.
- **See through fix:** Characters and moving objects seen through glass and
  water, tinted by them, where the original hides them. Can be toggled at any
  time.
- **Portable mode:** Everything in one folder that can be moved.

### Developer features

For testing and bug reports, under Developer in the in-game menu. Expect bugs
in these features.

- **Missions:** Restarts the game at any story mission, as any of its
  characters, with save files kept separate from your own. It is not intended
  for playthroughs, as some missions can start bugged.
- **Photo mode:** Holds the world still, hides the HUD, and gives you a camera
  that flies anywhere. Developer > Missions > Photo mode.
- **Input playback:** Records what you press and plays it back, from the game's
  first frame or from a mission picked in Missions. The launcher's `--play`
  plays a recording and closes the game at its end.
- **Logging:** The engine's diagnostic logs, for bug reports, and Log to file,
  which stops or starts writing `last-run.log` at once. Switching too many on
  at once can cause poor performance.
- **Engine switches and Performance:** Parts of the engine turned off, or made
  to work another way, to compare.
- **Experimental:** Changes to try out, each off by default: Random graffiti,
  which sprays designs drawn at random from the ones you've unlocked, and Sun
  flare fix, which hides the sun's glare behind walls it showed over.
- **Far buildings test:** Finds which part of a map Far buildings draws out of
  place.
- **Purge shaders:** Restarts the game and deletes the shader cache as it
  starts.

## Download

The latest release is **b2.2-hotfix**.

| Platform | File |
|---|---|
| Linux x86_64: SteamOS, Ubuntu 22.04+, and most modern distros. | [JSRF-PC-b2.2-hotfix-linux-x86_64.tar.gz](https://github.com/spriteice/JSRF-PC/releases/download/b2.2-hotfix/JSRF-PC-b2.2-hotfix-linux-x86_64.tar.gz) |
| Windows 10 or 11, x86_64. | [JSRF-PC-b2.2-hotfix-windows-x86_64.zip](https://github.com/spriteice/JSRF-PC/releases/download/b2.2-hotfix/JSRF-PC-b2.2-hotfix-windows-x86_64.zip) |
| Linux tools, to build the engine without downloading (optional). | [JSRF-PC-tools-linux-x86_64.tar.gz](https://github.com/spriteice/JSRF-PC/releases/download/b2.2-hotfix/JSRF-PC-tools-linux-x86_64.tar.gz) |
| Windows tools, to build the engine without downloading (optional). | [JSRF-PC-tools-windows-x86_64.zip](https://github.com/spriteice/JSRF-PC/releases/download/b2.2-hotfix/JSRF-PC-tools-windows-x86_64.zip) |

See the [changelog](CHANGELOG-JSRF-PC.md) for what changed in each version,
and the [releases](https://github.com/spriteice/JSRF-PC/releases) page for
every download.

## Installing

### Linux

1. Extract the archive anywhere.
2. Run `./jsrf-pc`. The first time, it builds the engine from your game
   ([Building the engine on the first start](#building-the-engine-on-the-first-start),
   below): pick the folder with `default.xbe` in it, or your disc image (an
   XISO or a full disc image, usually `.iso`), which is unpacked once. It
   remembers your choice.
3. If you like, `./jsrf-pc --install` adds it to your applications menu.

### Windows

1. Extract the archive anywhere.
2. Run `JSRF-PC.exe`. It isn't signed, so the first time Windows may say it
   protected your PC: click More info, then Run anyway.
3. The first time, it builds the engine from your game
   ([Building the engine on the first start](#building-the-engine-on-the-first-start),
   below): pick the folder with `default.xbe` in it, or your disc image (an
   XISO or a full disc image, usually `.iso`), which is unpacked once. It
   remembers your choice.

### Building the engine on the first start

The download holds none of the game, so the first time it runs, the launcher
builds the engine from your own copy, once. It asks first, then downloads its
tools (Python, capstone, and Zig, about 100 MB, each checked) and builds, with
one progress bar: a few minutes. To build without downloading, extract your
system's tools archive (above) into the same folder first. Nothing is
installed: it all stays in that folder. Afterwards it offers to delete the
tools and the code made from your game, and the engine stays. A new release
extracted over the old folder builds its own engine at its first start.

### Saves, settings, and logs

- **Saves:** Kept in the game folder's `UDATA`, as on an Xbox. Copy it to back
  them up. A game played from a disc image keeps them in its unpacked copy,
  in `~/.local/share/jsrf-pc` on Linux or `%LOCALAPPDATA%\JSRF-PC` on Windows.
- **Settings and logs:** The `README.txt` in the download says where they are
  kept, and lists the launch options.
- **Portable mode:** Make a folder named `portable` next to the launcher, and
  the settings, saves, logs, and cache stay inside it. See
  [portable mode](docs/portable-mode.md).

### Your game

You need the **standalone USA (NTSC-U) disc** or the **European (PAL) disc**. A
translated copy of either works too, as long as only its text and files were
changed: the European build has been tested with a Russian translation of it.
The Japanese disc and the Sega GT 2002 combo disc won't work. The engine is
built for the disc you have, and the two keep their saves apart. All game files
must be legally acquired.

## Playing

Any controller SDL knows works, over USB or Bluetooth: Xbox, PlayStation,
Switch Pro, Steam Deck, and many more. The keyboard and mouse work too: W A S D
to move, the arrow keys for the camera, Space or the left mouse button to jump,
Left Shift or the middle mouse button to boost, and E or the right mouse button
to spray. Input > Keyboard layout changes any of them, with two keys for each
control. [Playing](docs/playing.md) has every key, the in-game menu, and the
graphics options. A controller is the recommended way to play.

## Status

The game can be completed 100%. This has been verified with the main story, all the Golden Rhino's graffiti, every Graffiti Soul, every challenge run, and unlocking every character. Please still expect minor bugs while the engine is still in beta.

- **Works:** The game can be played from start to finish with no major
  issues.
- **Known issues:** Each is described in the
  [latest release's notes](https://github.com/spriteice/JSRF-PC/releases/latest).
  - VS mode can't be started: the game doesn't see a second controller.
  - Occasional crashes from bugs not yet found.
  - Some elements half a pixel out of place.
  - Sounds cutting out when many play at once.
  - Chuo Street's tentacle boss disappearing while it hangs overhead.
  - Crowds and objects floating in the sky in a couple of places, with Draw
    distance set high.
  - Short stutters with Upscaling's Textures at 4× or more on older graphics
    cards.
  - The free camera going through a half pipe's wall, mostly with Half pipe
    cam unticked.
  - The sun's glare showing over walls the sun is behind.
  - Some glass on buildings too light in shadow, with See through fix on.
  - Black screenshots on Windows.

**Found a bug?** [Open an issue](https://github.com/spriteice/JSRF-PC/issues)
and attach the `last-run.log` from that run.

## How it works

The game's x86 code is translated, function by function, into C and compiled
for your CPU, so its logic runs at native speed with no interpreter or JIT.
The Xbox hardware it talks to, the NV2A graphics chip, the MCPX audio chip, and
the kernel, is still emulated, using the
[xboxrecomp toolkit](docs/xboxrecomp-toolkit.md) and [xemu](https://xemu.app)'s
hardware models.

## Building from source

The generated code is made from the game's program, so it is never in this
repository: you make it on your own machine, from your own `default.xbe`.
[Building on Linux](docs/building-on-linux.md) has every step, and how the
Windows build is cross-compiled.

## Legality

The releases contain **nothing of the game**: no game data and none of its
code. The engine, the game's code translated into a native program, is built
on your PC from your own copy at the first start, and stays there. This
repository holds no game code at all, only the tools to recompile the game's
code from your own disc.

*Jet Set Radio Future* is © SEGA. This is an unofficial fan project, not
affiliated with or endorsed by SEGA. If you represent a rights holder and have
a concern, please open an issue.

## Licence

JSRF-PC is under the GNU General Public License, version 2 or any later
version, with one additional permission: the code made from your game's
program is never under it. The code from JSRF Unleashed and xboxrecomp stays
under the MIT licence, and the MCPX audio-processor code extracted from xemu
under LGPL-2.1-or-later. The releases up to b1.4 were MIT, and stay so. See
[LICENSE](LICENSE) and [NOTICE](NOTICE).

## Credits

- [JuMatt](https://github.com/JuMatt): the original port,
  [JSRF Unleashed](https://github.com/JuMatt/JetSetRadioFuture-Unleashed),
  which JSRF-PC is built on, with the original widescreen and resolution
  scaling.
- [xboxrecomp](https://github.com/sp00nznet/xboxrecomp): the static
  recompilation toolkit this is a port on top of. Its documentation is kept at
  [docs/xboxrecomp-toolkit.md](docs/xboxrecomp-toolkit.md).
- [xemu](https://xemu.app): the NV2A and MCPX APU hardware models, without
  which none of the graphics or audio would exist.
- [Dear ImGui](https://github.com/ocornut/imgui): the library the in-game menu
  is built with.
- [Super-xBR](https://github.com/libretro/glsl-shaders) by Hyllian: the
  upscaling the sharper menus, textures, and graffiti are drawn with.
- [Free Input Prompts](https://juliocacko.itch.io/free-input-prompts) by
  Juliocacko and
  [Free Controller & Key Prompts](https://thoseawesomeguys.com/prompts/) by
  Xelu: the button prompts' pictures.
- Miggas (JSRF-Recomp) and mstan (JSRFRecomp): the idea behind Skip cutscenes,
  ending a scene through the game's own end. None of their code is used.
- Smilebit and SEGA, who made the game.
