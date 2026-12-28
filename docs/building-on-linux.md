# Building on Linux

How to build JSRF-PC from source, from your own `default.xbe`.

The generated code, hundreds of thousands of lines of C translated from the
game's program, is not in this repository and never will be: it is derived
from SEGA's binary. You make it on your own machine with the pipeline in
[`tools/recomp`](../tools/recomp). The steps below run it with the options this
game needs: `--exclude-manual port/overrides` tells it about the
hand-written overrides in [`port/`](../port), and `--back-edge-yield` lets a
guest thread that is busy in a loop hand the CPU to the others. The
[getting-started guide](GETTING_STARTED.md) explains the pipeline in more
depth; it is written for the toolkit in general.

## Steps

These build the game for the Linux PC you run them on. They have been tried on
a fresh Ubuntu 24.04; the dependency script also knows Debian, Arch, and Fedora.

1. **Get the source and the build tools.** You need git and Python 3.10 or
   later; on Debian and Ubuntu, `sudo apt install git python3-venv` gets both.
   Then:

   ```sh
   git clone https://github.com/spriteice/JSRF-PC.git
   cd JSRF-PC
   bash tools/linux/install_deps.sh
   ```

   The script asks for your password, because it installs packages with
   `sudo`.

2. **Set up Python.** The tools need one package, `capstone`, at the
   version CI tests them with (`.github/ci/tools-requirements.txt`):

   ```sh
   python3 -m venv .venv
   . .venv/bin/activate
   pip install capstone==5.0.9
   ```

   If you open a new terminal later, run `. .venv/bin/activate` again first.

3. **Add your game file.** Copy `default.xbe` from your disc into a folder
   called `game_files`, or take it straight from a disc image:

   ```sh
   mkdir -p game_files
   python3 -m tools.xiso get /path/to/game.iso default.xbe -o game_files/
   ```

4. **Translate the game's code to C.** The result goes in `port/recomp/gen`,
   which git ignores: it is made from the game, so it stays on your machine.

   ```sh
   python3 -m tools.xbe_parser game_files/default.xbe --json game_files/default_analysis.json
   python3 -m tools.disasm game_files/default.xbe
   python3 -m tools.func_id game_files/default.xbe
   python3 -m tools.abi_analysis game_files/default.xbe
   python3 -m tools.recomp game_files/default.xbe --all --split 1000 --split-bytes 1000000 \
       --back-edge-yield --exclude-manual port/overrides --gen-dir port/recomp/gen
   ```

   The last command should report `0 failed`. With `--jobs N` added, it
   translates on N processes, a third faster with four; each loads the data
   itself, about 0.7 GB, and the files are the same for any N.

5. **Build the engine.**

   ```sh
   cmake -S port -B build -DCMAKE_BUILD_TYPE=Release -DNV2A_GL_CONTEXT=sdl
   cmake --build build -j"$(nproc)"
   ```

6. **Package it and play.**

   ```sh
   launcher/linux/package.sh build/jsrf_recomp "$(pkg-config --variable=libdir sdl2)/libSDL2-2.0.so.0"
   tar xzf JSRF-PC-linux-x86_64.tar.gz -C ~
   ~/JSRF-PC-linux-x86_64/jsrf-pc
   ```

   package.sh also builds the launcher, `jsrf-pc`, with your C and C++
   compilers and SDL2's headers (the ones step 1 installed). From here it
   works like the download: see [Installing on Linux](../README.md#linux).

## The European disc

The steps above are for the standalone US disc. The European (PAL) disc's
program is another build of the game, the same code with nearly every address
moved, and a player's translation can be made on it, as the Russian one is.
`port/` is written with the US disc's addresses; `tools/retarget` copies it with
the European build's, from the table in
[`tools/retarget/pal.txt`](../tools/retarget/pal.txt). Two steps change:

- **Step 4:** Run `python3 -m tools.retarget pal build/port-pal` first, and
  give `tools.recomp` that copy's overrides:
  `--exclude-manual build/port-pal/overrides`.
- **Step 5:** Add `-DJSRF_BUILD=pal` to the first `cmake` command. It makes the
  copy again whenever `port/` changes.

An address new to `port/` needs a line in `pal.txt`: `tools.retarget` stops and
names any without one, and so does its test, `tools/retarget/test_retarget.py`.
An engine runs only the build it was made from, and says so when it is given
the other.

## A package for other machines

A package made this way uses your system's SDL2, so it is for the machine that
built it. To make one that runs on other machines too, such as a Steam Deck or
another SteamOS handheld, build it as the release is built, in a container
(Docker here) with your generated code in `port/recomp/gen` and SDL's source
in a work folder:

```sh
mkdir -p ~/jsrf-work
curl -L -o ~/jsrf-work/SDL2-2.30.12.tar.gz \
    https://github.com/libsdl-org/SDL/releases/download/release-2.30.12/SDL2-2.30.12.tar.gz
image="$(launcher/images.sh get linux)"
docker run --rm --network none -v "$PWD":/src -v ~/jsrf-work:/work "$image" \
    /src/launcher/linux/build.sh /work
```

The package is `~/jsrf-work/out/JSRF-PC-linux-x86_64.tar.gz`.
[`launcher/image.sh`](../launcher/image.sh) makes the build image, with each
package at a fixed version,
[`launcher/images.sh`](../launcher/images.sh) pulls it from GitHub's
registry, where it is published (or makes it, if it isn't there yet), and
[`launcher/linux/build.sh`](../launcher/linux/build.sh) builds SDL, the
engine and the package. The work folder must be mounted at `/work`, as here,
for the bundled SDL to match the release's byte for byte.

## Windows

The Windows build is cross-compiled on Linux, in a container like the Linux
package's, with your generated code in `port/recomp/gen`:

```sh
mkdir -p ~/jsrf-work-win
image="$(launcher/images.sh get windows)"
docker run --rm -v "$PWD":/src -v ~/jsrf-work-win:/work "$image" \
    /src/launcher/windows/build.sh /work <version>
```

The package is `~/jsrf-work-win/out/JSRF-PC-windows-x86_64.zip`.
[`launcher/windows/deps.sh`](../launcher/windows/deps.sh) fetches and builds
what it needs: [llvm-mingw](https://github.com/mstorsjo/llvm-mingw), SDL2's
MinGW development package and libepoxy, each at a fixed version.
[`launcher/windows/build.sh`](../launcher/windows/build.sh) then builds the
engine with the toolchain file
[`launcher/windows/llvm-mingw.cmake`](../launcher/windows/llvm-mingw.cmake),
and [`launcher/windows/package.sh`](../launcher/windows/package.sh) packages
it. Unlike the Linux build, it doesn't take its version from git:
`<version>` above is the version, such as `b1.3`.

## The package without the engine

From b2, the release's packages carry no engine, and nothing else made from
the game: the player's own PC builds the engine at its first start, from
their copy of the game, with tools of its own (Python with capstone, and Zig).
The launcher's setup ([`launcher/setup`](../launcher/setup)) does it, with the
package's kit, and the package's README.txt says what the player sees. Both
are made in the build images, as the packages above are:

1. [`launcher/kit/make_kit.sh`](../launcher/kit/make_kit.sh) compiles the
   engine's own code with Zig 0.13.0 for the system, once for the US disc and
   once for the European one, and writes the kit: those objects, the pipeline
   that translates `default.xbe`, the link's command, and `kit.json` saying how
   they go together. The setup takes the ones for the player's disc.
2. [`launcher/firststart/package.sh`](../launcher/firststart/package.sh) puts
   the kit in a package with the launcher and the libraries, and makes the
   tools archive beside it (`JSRF-PC-tools-linux-x86_64.tar.gz` and
   `JSRF-PC-tools-windows-x86_64.zip`, one folder, `tools`), from the three
   downloads the setup would fetch.
3. A first start with the game, on a PC, writes `build/engine.stamp`, and
   [`launcher/kit/set_expected.py`](../launcher/kit/set_expected.py) puts its
   hashes in the kit's `expected.txt`. The package is made again with them:
   every player's first start must build the same engine, byte for byte, and
   the setup says so when one doesn't.

The engine's build itself is
[`launcher/kit/build_engine.py`](../launcher/kit/build_engine.py), which the
setup runs with the tools' own Python, never the system's. JSRF-PC Tools'
Build page ([jsrf-pc-tools.md](jsrf-pc-tools.md#build)) runs the same steps
one at a time: the tools' download alone, only the generated code
(`--generate-only`), and a build that compiles the code generated before as
it is when `build/generated/about.txt` says it's from the same `default.xbe`
and kit (`--reuse-generated`).

## The version

The version comes from the release tag the source is at, such as `b1`, and
[versioning](versioning.md) explains it. A clone has the tags. A copy without
its git history, such as a downloaded zip, says `dev` unless it is given one
with `-DJSRF_VERSION=`.
