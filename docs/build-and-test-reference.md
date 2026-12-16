# Build and test reference

How test builds of JSRF-PC are made, checked, delivered, and reported. It is
written by the maintainer ("I", who never builds by hand and only runs the
builds) for whoever makes them ("you"), and goes with the project rules.

Where this file and the repo's own docs (README.md,
docs/building-on-linux.md, tools/README.md, launcher/linux/package.sh, and
launcher/windows/package.sh) disagree, stop and tell me. Don't pick one.

## At a glance: a test build

In order, with where each step is said in full:

1. **Where:** claim the PC in PC-IN-USE.md, in my Claude folder's
   `building-on-pc\`, or build in the sandbox while another thread has it
   (Where the work runs).
2. **The tree:** the commit under test with its diff, and the same tree
   hash on both machines (On my PC).
3. **Build:** the generated code with 0 failed, then both packages in
   their pinned images (Building).
4. **Check:** the tests, the compatibility checks, and the comparison with
   the last tested packages (Building 4, Compatibility checks).
5. **Deliver:** the folder in `test-builds/`, with TESTING.md, its test
   list, and REPORT.md for a change (Delivery package, Test checklist,
   Test list), or less for a light build (Light builds).
6. **Read back:** my results and every log in full, and every step still
   untested, per device (Test list; project rules, Workflow 5).

Each build delivered to me counts towards the thread's four, a light build
too: after its fourth, a thread hands off before another is made (the
project instructions, section 1; not in a pre-approved thread). TESTING.md,
or a light build's NOTE.md, says which of the thread's it is.

## Test devices

- **Primary:** ROG Xbox Ally X: x86_64, SteamOS 3.9.5, glibc 2.43, Z2
  Extreme with AMD Radeon Graphics, 24 GB shared memory.
- **Windows:** desktop PC: Windows 11, i7-10700K, 32 GB DDR4, RTX 2080 Ti
  with 11 GB video memory. It is also where test builds are made (Where
  the work runs, below).
- **Occasionally:** Lenovo Yoga laptop: Windows 11, Ryzen 7 8840HS, Radeon
  780M, 16 GB shared memory. When it's free, an extra Windows test device
  for AMD's Windows driver, where known bug 4 shows. Nothing is built on
  it, and no test waits for it.
- **Windows, unattended:** a Dell OptiPlex: Windows 11, an Intel Core
  i5-2500, 8 GB, Nvidia Quadro 600 (1 GB). It is JSRF-PC's alone (since
  28 November 2026): nobody plays on it and nothing is built on it, and it
  stays on and signed in, nights included: it takes playback runs with
  nobody at the pad, over SSH from the PC (Playback runs, On the
  OptiPlex), and is the low end of what JSRF-PC is tested on. Its plays
  are compared only with its own.
- On the Ally X I test in Desktop Mode (KDE). Ask me whether the session is
  X11 or Wayland (`echo $XDG_SESSION_TYPE` on the device). Every build must
  also work in Game Mode (gamescope).
- I only run builds you deliver. I don't build by hand: you build on the
  Windows PC yourself, or in the cloud while another thread has it (When
  the PC is busy, below). Nothing on the devices is installed or changed but
  what "On my PC" (below) lists, and on the Ally X and the OptiPlex what
  "Playback runs" (below) lists, unless I say so.

## Where the work runs

Two machines share the work, at the same time:

- **The cloud,** a thread's sandbox: the code, the diagnosis, the CI jobs
  in the build image (CI, below), a test's repeated runs on Linux
  (Repeated runs), test builds while another thread has the PC (When the
  PC is busy, below), the delivery folder in the shared folder, and every
  commit and push.
- **My Windows PC,** through a Remote Control session, in `Building\` in my
  Claude folder: the generated code, both packages and their checks, the
  comparison with the last tested package, the Windows tests, a test's
  repeated runs on Windows, and the rest of CI when a server it downloads
  from is down (CI, Repeated runs).

So the PC builds while the cloud runs CI, and neither waits for the other.
The shared folder's building-on-pc/README.md says how the tree and the
files move between them, and what the PC has installed.

### On my PC

- **Set up once:** Docker, through WSL 2, for the build image, and Git and
  Python for the checkout and the Windows tests, each at the version
  building-on-pc/README.md lists, and Windows' own OpenSSH client for
  playback runs on the Ally X and the OptiPlex, with its one key and its
  list of known hosts, a line for each device, in `Building\ssh\`
  (Playback runs). Anything else, or another version, is asked for first.
- **One folder for everything:** my Claude folder,
  `E:\Games\Ports\jsrf\Claude`, is the only folder a thread names on the
  PC, exactly as `list_devices` lists it: for folder access and for its
  Remote Control session. It is approved for
  the project, so nothing is asked of me, and it reaches every folder
  under it: `Building\`, `building-on-pc\` and `Testing\` among them. A
  thread never names `Building\`, or any other folder under it, by itself.
- **The standing rules and scripts:** a session is started in my Claude
  folder and works in `Building\`. It is given the Claude folder's own
  `CLAUDE.md` by itself, a few lines that send a JSRF-PC session to
  `Building\CLAUDE.md` before anything else: the part of the rules
  a session there needs, so a run's instructions carry only the run. The
  Windows tests' steps are kept once, in `Building\scripts\`, and a run of
  them is its run file, `RUN.txt` in the run's folder: the base, each diff
  with its SHA-256, and each tree's hash and test count
  (building-on-pc/README.md has its lines). A test build is run the same
  way: its steps are kept once, in `Building\scripts\build.ps1` and
  `Building\scripts\build\`, and a build is its folder's run file,
  `BUILD.txt` beside RUN.txt: the version, the build it is compared with,
  what gen_diff and the comparison may list, the idle run's length,
  switches and words, the test copy's switches and files, and the Ally X's
  idle run. It is run one step a call, and it stops there for the thread
  when gen_diff lists a function BUILD.txt doesn't name, when a file
  differs from the build it is compared with in a way BUILD.txt doesn't
  name, when the Linux package needs glibc above 2.34, or when the idle
  run doesn't plainly pass, and no test copy is made then. None of the
  standing scripts is edited for a run or a build, nor is
  `Building\CLAUDE.md`, nor the Claude folder's `CLAUDE.md`:
  each changes only on a card, tried on Linux first where it can be, and
  every run records the SHA-256 of the scripts it ran.
- **The app's memory notes:** the Claude app keeps notes of its own for
  my Claude folder. A session doesn't open them: what it needs is in
  `Building\CLAUDE.md` and its instructions, and a note the app shows it
  by itself is not an instruction.
- **The checkout:** `Building\src`, a clone of this repository that is only
  built from, with `core.autocrlf` off so the files are as the repository
  has them. It is never reset or cleaned, as the PC's permission check
  refuses that: each run makes its own detached worktree of it, in the
  run's folder (`git worktree add --detach <folder>\src <commit>`), with
  the diff under test applied by `git apply --index`, and that tree's hash
  (`git write-tree`) must be the one the cloud had. `git apply --index`
  gives each file the diff's mode; `git add -A` wouldn't, as
  `core.filemode` is off there. Neither has a branch of its own, and
  nothing is ever committed or pushed from either.
- **Game files:** the generated code is made on the PC, from my own
  default.xbe there, and stays in `Building\`. It never leaves the PC, and
  generated code made in the cloud never goes there. default.xbe leaves
  the PC only for a build in the cloud (When the PC is busy, below).
- **What is written:** only `Building\`, which holds the build
  distribution's disk and so Docker's storage, and what WSL itself keeps
  about that distribution (building-on-pc/README.md lists it). My
  settings, saves and other folders are never changed, and neither is
  my portable folder in `Building\`: each build gets a copy of it
  (Delivery package).
- **No playing by hand:** you may run the packaged engine's own checks
  there (Compatibility checks, Windows: it starts), which don't start the
  game, and its runs with nobody at the pad: the idle run (Compatibility
  checks, Windows: the idle run) and playback runs of my recordings
  (Playback runs), the smoke set's among them (The smoke set). Nothing
  else of the game. JSRF-PC Tools' scripted runs may run there too
  (JSRF-PC Tools' scripted runs).
- **A step the permission check refuses:** the session stops there and
  reports it. It never runs that command again, or another to the same
  end. The thread then asks me on a card whether to accept it in the
  Claude app or to change the step.
- **One run at a time on each machine:** a build, a CI job or a repeated
  run never shares the PC with another, as load changes what timing tests
  find. Within one build, the steps that don't depend on each other run
  at the same time: its Windows tests beside the build in `jsrf-build`,
  and its two packages together. An idle run, a playback run, a run of
  JSRF-PC Tools' scripts and a repeated run are always alone on the
  machine. A batch's send or fetch for the Ally X or the OptiPlex isn't a
  run: it may share the PC with one, under the PC's SSH slot (When the PC
  is busy). In the cloud, a commit's CI jobs run side by side, but the
  engine tests that start threads or measure time run alone after them
  (CI, Before a commit); its build and its repeated runs are each alone
  there too.

### When the PC is busy

One thread has the PC at a time, from this project or another that uses
it. The claim is kept on the PC, in `building-on-pc\PC-IN-USE.md` in my
Claude folder, so every project reads the same one, and there is no other
copy. A thread reads it and claims the PC there before its Remote Control
session starts, naming its project and thread, and clears it when the
session ends, moving its entry to the top of `PC-HISTORY.md` beside it.
It does both with the standing claim script, `building-on-pc\claim.py`,
run through the folder link's own shell, which also waits for the PC and
keeps the waiting line, the state paragraph's last sentence, in turn.
Each write is guarded by the file's SHA-256 as the script last read it,
so a claim made in between is never overwritten. A thread without the
folder link's shell, as another project's may be, claims by hand through
folder access, with the guard on the file's time (`device_commit_files`'
`expectedMtimeMs`, from the copy it read), keeping the state paragraph's
form that the claim file's header gives: if the write is refused, it
reads the file again. What a thread leaves on the PC, such as a build's
folder, is its own entry in `building-on-pc\PC-LEFT.md`, not part of the
claim. building-on-pc/README.md has the script's lines.

The folder link's own shell is for file steps in my Claude folder: the
claims, a run's files into its folder and its reports out of it, and a
test list into `Testing\`. Nothing of the game, a build, a test or
another folder is run through it: those are the session's.

The thread ends its Remote Control session with `stop_remote_control` as
soon as the session's last reply is in: the one its instructions ask for
at the end, with its reports written. A reply that asks a question, stops
at a refused step, or says it is still working or waiting isn't the
last, and a batch the session started on another device runs on by
itself. The Claude app pauses a thread's folder tools while its session
runs, and sometimes they don't come back after it: the thread then asks
the coordinator straight away for a worker thread with folder access,
which does the file steps the thread has written out (the claims, the
history entries, copying files), as the project instructions say. That is
for tools that are paused, stuck or gone, never for a refusal: a step the
folder link refuses is handled as a refused step on the PC is (On my PC, A
step the permission check refuses), and goes on a card.

A batch on the Ally X or the OptiPlex holds that device's own claim
beside the PC's (Playback runs), from its send to its fetch. Its send and
its fetch, each a short session that runs only `ssh` and `scp` from its
own run's folder, hold the PC's SSH slot for their minutes
(`building-on-pc\PC-SSH-IN-USE.md`, one at a time, claim.py's `pcssh`),
not the PC's claim. So they run whether the PC is free or another
thread's run holds it, never touch that run, and don't wait for the
game's processes. A send made inside a run that holds the PC's claim
anyway, such as a build's idle run on the Ally X, needs no slot.

While another thread has the PC, or the thread can't reach the folder, a
test build doesn't wait: it is made in the cloud, in the thread's sandbox.
A release build still waits for the PC, as it checks its generated code
against the kept copy (What is kept between builds).

- **In the sandbox:** the generated code (Building, 1), both packages
  (Building, 2 and 3), their compatibility checks but the Windows start
  check, and the comparison with the last tested packages in the shared
  folder's `test-builds/`. They use the same published build images,
  which the sandbox pulls and keeps for as long as the thread lasts (What
  is kept between builds). TESTING.md names the machine it was built on
  (Test checklist).
- **Game files:** default.xbe is copied from my game folder into the
  sandbox. It and the generated code made from it stay there, are never
  sent anywhere else, and go when the thread ends.
- **What waits for the PC:** the work that needs Windows itself, under the
  thread's own claim once the PC is free: the Windows package's start
  check and idle run (Compatibility checks, Windows: it starts, and
  Windows: the idle run) and its setup for testing (Delivery package),
  and the Windows tests before a commit where Windows could differ (CI,
  Before a commit).
  A test's repeated runs on Windows wait for it too (Repeated runs).
- **Delivery:** the Linux package is delivered as soon as its checks pass,
  and the Windows package once the PC is free. Work for Windows starts its
  testing only then (Test checklist, Order).
- **If the sandbox can't get its build images** either (CI, When a
  server is down), the build and the CI jobs wait for whichever is back
  first, the server or the PC.
- **One run at a time:** the sandbox runs its build, its thread's CI and
  a repeated run one after another, never two at once (On my PC), and a
  commit's CI jobs side by side, as CI, Before a commit says.

### Playback runs

Input playback (Developer > Playback) plays back a run I recorded: every
press the game read, by the game's own frame, with nobody at the pad. From
the first test build that carries it, you may play my recordings yourself,
unattended, and read their logs.

- **A run** is its folder, as the shared folder's
  `input-playback/RUNS.md` lists it: my recording (`recording.txt`), the
  steps you wrote for it (`steps.txt`: the settings and Developer switches
  set before it, and the in-game menu's rows, marks in the log and
  screenshots at its idle moments and frames), and the settings and saves
  it starts from (`profile/`), which stay on the device it was recorded
  on. A batch on the OptiPlex plays the PC's runs, so it takes a copy of
  each run's `profile/` across with them, into the batch's folder there,
  as the run folder's own: it is never changed there, and each play still
  plays its own copy of it. The engine plays it with `--play` on a copy
  of them, made for each play in the run's `plays/<date>-<time>/` with its
  screenshots, so my own settings and saves are never opened, and it ends
  at the recording's end, or when it drifts off route (docs/playing.md,
  Playback).
- **Never by hand:** you never record a run, or press anything during
  one. A run's log shows what a log can; how anything looks or feels
  stays mine to judge (project rules, Workflow 4).
- **Minimized and muted:** every run, on the PC, the Ally X and the
  OptiPlex, starts the game with the launcher's `--minimized`, and with
  `mute=1` (Audio > Mute) in the run's own copy of the settings, so a run
  doesn't take my screen, keyboard or sound while I use the machine. On
  Linux the window may show for a moment as it opens (docs/playing.md,
  Settings keys).
- **On the PC:** through a Remote Control session, under the PC's claim
  (When the PC is busy), in the build's folder, on a copy of my portable
  folder made as for testing (Delivery package), and alone on the PC. A
  batch of them is run as a test build is (On my PC, The standing rules
  and scripts): its steps are kept once, in `Building\scripts\plays.ps1`
  and `Building\scripts\plays\`, and a batch is its folder's run file,
  `plays\PLAYS.txt` (the package, the runs' folder, and a play line for
  each run, as the Ally X's BATCH.txt writes it), run one step a call. The
  plays run in a hidden Windows PowerShell of their own, which outlives
  the session's tool call, and a play that stops before it starts, or
  writes no log, ends the batch there.
- **On the Ally X:** over SSH from the PC's session, in Desktop Mode, on
  power and on my network. The session copies the Linux package and the
  run folders across with `scp`, starts a batch of runs that outlives the
  connection (`systemd-run --user`), kept awake with `systemd-inhibit` so
  no power setting changes, and copies each run's log back. The batch
  wakes the Ally X's screen and holds it on while it runs, with Plasma's
  own inhibitor (`kde-inhibit --power --screenSaver`), so the game paces
  itself by the screen's refreshes as it does when I play: the log says
  so with `[WIN] counting the display's refreshes from the kernel`, and a
  play paced by the game's own clock instead (`[WIN] frames are paced by
  the game's clock: no display`) ends the batch. It leaves the screen as
  it found it, off again if it was off, and changes no Plasma setting. Its
  scripts are the standing ones in `Building\scripts\allyx\`, started by
  `Building\scripts\allyx-batch.ps1` from the batch's run file,
  `BATCH.txt` (building-on-pc/README.md has its lines). A batch holds
  the Ally X's claim, `building-on-pc\ALLY-X-IN-USE.md` beside the PC's,
  kept the same way, with `ALLY-X-HISTORY.md` and, for what a batch leaves
  there, `ALLY-X-LEFT.md`, and nothing else runs there while it is held.
  What I set up there once: SSH turned on (`sudo systemctl enable --now
  sshd`), a password for `deck`, and the PC's key in
  `~/.ssh/authorized_keys`. Nothing is installed, and `sudo systemctl
  disable --now sshd` undoes it. Game Mode isn't run this way: I test it
  myself.
- **On the OptiPlex:** over SSH from the PC's session, as for the Ally X,
  to its account `jsrf` (a standard user, with no admin rights), signed
  in at the OptiPlex's own desktop, on power, with its screen on. The
  OptiPlex is JSRF-PC's alone, so no run waits for me there: a game found
  running there is a leftover of an earlier batch, and the batch stops
  and says so rather than closing it. The session copies the Windows
  package and the run folders into
  `C:\Users\jsrf\jsrf-test\batches\<batch>\` with `scp`, and starts the
  batch through the scheduled task "JSRF-PC batch", so that it runs on
  jsrf's desktop, where the game has a screen, and outlives the
  connection. Its scripts are the standing ones in
  `Building\scripts\optiplex\`, started by
  `Building\scripts\optiplex-batch.ps1` from the batch's run file,
  `BATCH.txt`, and its plays are the PC's own `Building\scripts\plays\`
  (building-on-pc/README.md has their lines). The batch keeps Windows
  awake, with the screen on, while it runs, and the session copies each
  run's log back. The 1 GB card shows no frame at my PC's settings, so
  each play's copy of the settings there also sets the Default resolution
  and turns off MSAA, SMAA, anisotropic filtering and the upscaling
  (`resolution`, `msaa`, `smaa`, `aniso`, `upscale_2d`, `upscale_3d` and
  `upscale_graffiti`), and leaves the draw distance as recorded. A batch
  holds the OptiPlex's claim, `building-on-pc\OPTIPLEX-IN-USE.md` beside
  the PC's, kept the same way, with `OPTIPLEX-HISTORY.md` and
  `OPTIPLEX-LEFT.md`, and nothing else runs there while it is held. My
  game folder is there, in `jsrf-test\game\`, copied by me: no thread
  moves game files there, and every run only reads it. What I set up
  there once (the shared folder's spare-pc/SETUP.md): Windows' own
  OpenSSH Server, with password and keyboard-interactive logins off and
  SSH let in from my own network only; the account jsrf, with the PC's
  key in its `authorized_keys`; the scheduled task; and the power
  settings. Nothing else is installed, and SETUP.md's last part undoes
  it.
- **What comes back:** a batch's results, on the PC or the Ally X, reach
  the shared folder only through the standing copy-back script (the
  shared folder's standing-scripts/stage-c/cloud/fetch-results.py), which
  keeps only the files on its fixed list, each checked against the
  batch's SHA256SUMS.txt and as text, with my first name put as `<user>`,
  so no picture, save, package, profile or generated code can pass.
- **In TESTING.md,** a playback run is a step, `Playback: <run> on
  <device>` (Test checklist), and it passes when its log, read in full,
  shows what the step says I'd see.

### JSRF-PC Tools' scripted runs

JSRF-PC Tools' script mode plays a steps file on the tool's own window,
with nobody at it, and checks what the window shows and what is on disk
(docs/jsrf-pc-tools.md, Scripts). You may run it yourself, unattended, on
the PC and on the Ally X, with the steps files in `launcher/tools/scripts/`
of the build under test, and read what it writes. The game never starts.

- **On copies, never my files:** each play is on its own copy of a
  JSRF-PC folder, made in the run's folder: a placeholder launcher and a
  `data` folder whose saves are a copy of the ones playback runs start
  from (my portable folder's copy for testing on the PC, the Playback
  folder's on the Ally X), with no game folder in its settings. The
  tool's own user folders (`APPDATA` and `LOCALAPPDATA` on Windows, `HOME`
  and the `XDG_` folders on Linux) point into the run's folder too, so my
  settings, my saves, the game's files and other emulators' folders are
  never opened. After the run, it checks that the saves it copied from
  and my own folders are unchanged: the Playback folder's `portable/` and
  deck's `~/.config/jsrf-pc`, `~/.local/share/xbased` and `~/.wine` on
  the Ally X, and my portable folder and `%LOCALAPPDATA%\JSRF-PC\` on the
  PC.
- **On the PC:** through a Remote Control session, under the PC's claim,
  alone on the PC, by the standing scripts: a run is `tools\TOOLS.txt` in
  the run's folder, run one step a call (check, run, results) by
  `Building\scripts\tools.ps1`, which is never edited for a run. The
  tool's window shows on my screen for a few minutes and ignores my mouse
  and keyboard while a script plays.
- **On the Ally X:** as a batch, as playback runs are (Playback runs, On
  the Ally X): over SSH from the PC's session, in Desktop Mode, on power,
  under the Ally X's claim, alone on the machine, as `tools` and `script`
  lines in the batch's BATCH.txt, which `Building\scripts\allyx\tools-run.sh`
  plays before the batch's idle run and plays. The tool's window shows on
  the screen for a few minutes and ignores the pad, mouse and keyboard
  while a script plays.
- **Its verdict:** a play is PASS only when the tool ends by itself with
  exit 0 and an END line with no step failed, or, for a play closed from
  outside, when its window is closed as its cross closes it after every
  step before its last (a pause), and it ends with exit 0, no END line and
  no step failed.
- **What comes back:** each play's `script.log` and the run's verdicts,
  text only, by the standing copy-back script's fixed list (Playback runs,
  What comes back). The screenshots stay in the run's folder on the PC,
  where a thread may look at them through folder access.
- **In TESTING.md,** a scripted run is a step, `Tools script: <steps file>
  on <device>`, and it passes when the run's verdict for it is PASS.

### What is kept between builds

In `Building\cache\` and Docker's storage, so a build makes only what
changed:

- the build images: `linux` and `windows` for the packages, and `linux
  tests` for CI. `launcher/image.sh` makes them, and CI's first job
  publishes them on GitHub's registry (`ghcr.io/spriteice/jsrf-pc-build`)
  on a push to `main` that finds them missing, before its other jobs
  start, each named for its groups and image.sh's SHA-256 and never
  replaced. The package is public, so they're pulled without signing in.
  `launcher/images.sh get` uses the image Docker has, or pulls it, or,
  while it isn't published yet, makes it: from Ubuntu's snapshot archive,
  or the same versions from Ubuntu's own archive when the snapshot fails,
  while that archive still has them, its log giving image.sh's own lines
  with the seconds each came at. So a new image.sh names new images. Each
  CI job's log says which image it ran in: the published one, by the
  registry's digest, or one made here;
- the conformance image, for CI only: `launcher/image-386.sh` makes it
  from Alpine for i386 (linux/386), and it is published and got the same
  way, named for that file's SHA-256. Alpine's archive keeps only each
  package's newest version, so making it from scratch again needs the
  file's versions brought up to date, which names a new image;
- `launcher/windows/deps.sh`'s downloads and SDL's source, each still
  checked by its SHA-256 every time it is used;
- the generated code, tagged with default.xbe's SHA-256 and one hash of
  what makes it: every tracked file in `tools/`, `templates/runtime/` and
  `port/overrides/` (`git ls-files -s -- tools templates/runtime
  port/overrides`), and the versions of Python and capstone that ran
  the pipeline (docs/building-on-linux.md installs capstone 5.0.9, the
  version CI tests the tools with). It is used only when both match, and
  made again otherwise. `templates/runtime/` is in it because the pipeline
  copies its recomp_types.h into the generated code, and the engine
  compiles against that copy. `port/CMakeLists.txt` refuses to build with a
  copy that isn't the tree's header, so a kept copy that missed a change to
  it stops the build instead of building without the change;
- the last tested packages, for the comparison (Compatibility checks).

Nothing else is kept. Every build of SDL and the engine, and every test,
runs from scratch, as on GitHub and as the release is built. A release
build makes its generated code fresh (docs/release-checklist.md, step 7):
if that differs from the kept copy with the same tags, tell me before
going on, as the pipeline then isn't repeatable.

When the generated code is made again because the hash of what makes it
changed, compare it with the kept copy the change's base used:
`python3 tools/gen_diff.py <kept> <new>` (tools/README.md). It
counts the functions that are the same, changed, changed only in their
comments, renamed (as `sub_XXXXXXXX` becomes `sub_XXXXXXXX_gen` when
`port/overrides/` wraps it), added and removed, and lists the
addresses of those changed, renamed, added and removed, never their code
or names, so its report goes in
TESTING.md (Test checklist, Built from). Each function it lists is
accounted for there before delivery, as the package comparison's
differences are: by what the change does, one reason covering as many
functions as it explains, or by what you found when you looked. A change
that shouldn't alter the code, such as a new tool or test in `tools/`,
lists none, and a change to `templates/runtime/` alone changes only the
copy of its recomp_types.h, whose functions have no address. The sandbox
keeps no generated code between threads, so there the kept copy is made
from the base commit first.

The cloud's sandbox keeps its build images the same way, for as long as
the thread lasts. A build image made there or on the PC, while one isn't
published, is never published itself.

## Building

### Before you start

- **Source:** `main`. `upstream` is JuMatt's history up to 0.5.9, kept as a
  record and never merged (docs/upstream.md).
- **Tags:** fetch this repository's tags (`git fetch --tags origin`). The
  version comes from them, and without them it is `dev`.
- **Game files:** my own USA (NTSC-U) disc, the standalone one. Other
  regions and the Sega GT 2002 combo disc do not work. The build needs only
  its default.xbe.
- **Sandbox:** the cloud's network is limited (package registries and
  GitHub). If a tool or file can't be fetched, say so and ask me for it.
  Ask before installing system packages, there or on the PC. A Python
  virtual environment, in a container or the thread's own folder, isn't
  one (Building, 4).
- **On the PC,** the steps below are the standing build scripts', run
  from the build's BUILD.txt (On my PC, The standing rules and scripts),
  never copied or changed for a build.

### 1. Generated code

Follow docs/building-on-linux.md, steps 2 to 4: capstone in a
virtual environment, default.xbe in `game_files/`, then the pipeline into
`port/recomp/gen`. Its last command must report `0 failed`. Use `python3`,
not `py -3`.

The generated code is large and derived from SEGA's binary. It stays on the
machine that made it, in `Building\` on the PC (or the sandbox), and is
never committed or copied anywhere else.

### 2. Linux package

docs/building-on-linux.md's own build links the system's SDL2, so its
package only runs on the machine that built it. Test builds are made as the
release is, the way docs/building-on-linux.md's "A package for other
machines" says:

- The build image: `ubuntu:22.04` by digest, set up by
  `launcher/image.sh linux`, and pulled with `launcher/images.sh get
  linux` (What is kept between builds).
- `launcher/linux/build.sh /work`, with no network: SDL 2.30.12 from source
  (`launcher/linux/sdl.sh`), the engine with the release flags, then
  `launcher/linux/package.sh`, which builds the launcher, `jsrf-pc`, a C
  program with the setup inside, as JSRF-PC.exe is
  (`launcher/build_launcher.sh`).

The build image is pinned. The recipe names the image, every package
installed in it with its version, and every option given to SDL's CMake,
and nothing else is installed. If something must be, add it to the recipe
first, and tell me. A package in the image can change what SDL builds with
no error: installing libibus-1.0-dev turned on IBus in the bundled SDL, and
`-DSDL_IBUS=OFF` keeps it off. sdl.sh stops if SDL's configuration isn't the
one recorded in `launcher/linux/sdl-config.h`.

### 3. Windows package

Cross-compiled on Linux, as the release is, the way
docs/building-on-linux.md's "Windows" says:

- The build image: `ubuntu:22.04` by digest, set up by
  `launcher/image.sh windows`, and pulled with `launcher/images.sh get
  windows`.
- `launcher/windows/build.sh /work <version>`: llvm-mingw 20241217 (UCRT),
  SDL2 2.30.0 (the MinGW development package) and libepoxy 1.5.10, built
  with meson 1.12.1 (`launcher/windows/deps.sh`), then the engine with
  `launcher/windows/llvm-mingw.cmake`, then `launcher/windows/package.sh`.

Those versions are pinned, like the Linux image, and each download is
checked by its SHA-256 (`launcher/windows/fetch.sh`). A download is tried 5
times, with pauses of 10 to 40 s, as GitHub's release downloads time out
now and then; so are SDL's source and llvm-mingw for CI
(`.github/ci/fetch.py`). libepoxy's source has three sources, the same file
at each: its tag's archive on GitHub, then Debian's and Ubuntu's archives,
and each try goes to each in turn. So while GitHub is up, the Windows
package needs no other server but PyPI, for meson.

### Packages without the engine

The release's packages, from b2, carry no engine: the player's PC builds it
at the first start (docs/building-on-linux.md, "The package without the
engine"). Each is made in the same build image as the package with the
engine: the kit (`launcher/kit/make_kit.sh`), then the package and the tools
archive (`launcher/firststart/package.sh`), which ends with the package
check. The engine's hashes come from a first start with my game on the PC
(`launcher/kit/set_expected.py`), and Linux's first start runs in WSL there.

Test builds for other changes stay packages with the engine built in, as
above. A change to the setup (`launcher/setup`), the kit or the packages
without the engine is tested with those packages: a first start with the
game on the PC, from the tools archive, for each system, and the engine it
builds checked against the kit's hashes.

### The version

- Each build has one version string, shown in File > About and on the log's
  first line. docs/versioning.md says how it is made.
- Both packages carry the same one. The Linux build takes it from git, and
  the Windows build is given it with `-DJSRF_VERSION=` and package.sh's
  version argument.
- A build with uncommitted changes gets its own with `-DJSRF_VERSION=`,
  naming the commit and the change (as in `ce20630-menu2`), so no two test
  builds share one.

### 4. Tests

- Tool tests: `python3 -m pytest -q tools launcher`, with pytest, pefile, and numpy
  installed beside capstone (the versions in `.github/ci/tools-requirements.txt`).
  In the sandbox they run in the `linux tests` image, with the engine
  tests, as CI's GCC job runs them:
  `.github/ci/docker.sh "linux tests" .github/ci/linux.sh gcc`. A runner of
  the thread's own never stands in for them.
- Engine tests: `python3 tests/run_all.py`, which runs
  `tests/<name>/run.py` for each folder in `tests/` that has one, or only
  the tests named. gl_backend, gl_aa, gl_card, index_runs, psh_consts,
  big_batch and draw_steps need EGL and OpenGL headers, and run only on
  Linux. The last four also need GCC.
- Report what passed, and what didn't run and why. `tests/run_all.py`
  counts a test that can't run on the machine as skipped, apart from those
  that passed: its run.py says why and exits with 77. A test that runs on
  only one platform says so in a `Runs on:` line in its run.py's docstring,
  and with `--no-skips`, as CI runs it, one that skips where it says it runs
  fails (CI, Skips).

## CI

GitHub runs `.github/workflows/ci.yml` on every push and pull request, with
none of the game's files. The engine is built against an empty
generated-code folder, and `.github/ci/link_check.py` checks that its link
lacks only what the generated code defines, then stubs that out so the rest
links and can be packaged. The engine is never run. Its first job, Build
image, publishes any build image not yet published for this image.sh, on a
push to `main`, and the jobs in those images start after it (What is kept
between builds).

| Job | What it checks |
|---|---|
| Build image | Nothing: on a push to `main`, it publishes each build image not yet published (`launcher/images.sh publish`). |
| Linux, GCC | The engine and the runtime built with GCC, and the link; the Debug build too, as far as the link, with the recompiler's register check and indirect-call records (`port/CMakeLists.txt`); the engine tests; the tool tests, and CI's own (`.github/ci/test_ci.py`); both builds' warnings (below); and, on GitHub, for information only, the engine tests' line coverage of `src/` and `port/` (below). |
| Linux, clang, and the package | The Linux package, made by `launcher/linux/build.sh` as the release is, and the package check; the engine tests built with clang; the build's warnings. |
| Thread sanitizer | The engine tests that start threads (their `Runs alone:` line says threads), built with clang's ThreadSanitizer (`tests/run_all.py --tsan`). |
| Address and undefined-behaviour sanitizers | Every engine test, built with GCC's AddressSanitizer, its leak check included, and UndefinedBehaviorSanitizer (`tests/run_all.py --asan`). |
| Recompiler conformance tests | The recompiler's lifter against the CPU: each snippet in `tools/conformance` assembled by GCC and run, then lifted and its C run beside it, and the two compared (`python3 -m tools.conformance`), in the 32-bit conformance image (`launcher/image-386.sh`, linux/386). The corpus phase, which needs MSVC, is skipped. |
| Windows build and package | The Windows package, made by `launcher/windows/build.sh` as the release is, and the package check; the build's warnings. |
| Windows tests | The engine tests that run on Windows, on GitHub's Windows Server 2022, built with llvm-mingw. Before a commit where Windows could differ, on my Windows PC too (Before a commit, below). |

- The **override tests** use `tests/override_test.py` to build complete
  production units with `runtime.c` and the checked-in `recomp_types.h`
  template. `boost_haze` drives the camera constructor and draw through
  `camera.c` and `widescreen.c`. `display_hold` checks the prompt hook and
  deferred release in `prompts.c`. `override_returns` checks the eight
  pad entry points in `input.c`, the stack probe in `runtime.c` and the
  original, single-pass and two-pass mesh draws in `graffiti.c`. The
  intermediate draw uses a nested guest frame. The last draw returns
  on the caller's frame. The same test links `menus.c` and
  `prompt_buttons.c` to cover a skipped node inside a model walk and a
  delegated font call. It checks scratch storage before and after a return.
  A separate invocation injects two bad generated returns in the same
  source file and requires one diagnostic per override. The ordinary
  override runs fail on unexpected `[CHECK]` output.
  The Linux-only `fence_wait` wrapper
  drives both the wait and distance hooks in `gpu.c`. Its threaded fence
  checks run separately with waiting enabled and disabled.
  The helper uses `nm` (or `llvm-nm` on Windows) to find unresolved
  symbols and generates failing stubs from declarations in the overrides
  and their headers. Supply expected calls in the fixture. `display_hold`
  checks that unexpected game and runtime calls exit with the callee's
  name. Missing definitions without a supported prototype fail at link time.
- The **headless renderer tests** `big_batch`, `index_runs`,
  `psh_consts` and `draw_steps` share `tests/renderer_sources.txt`.
  Keep the list in sync with the production units split from `nv2a_gl.c`.
  Each runner omits the files its test includes directly. `draw_steps`
  also links the widescreen maths, see-through fix and uniform table.
  These tests leave the rest of the engine unresolved, so omitting a
  unit can hide a missing call until a case reaches it. `index_runs`
  checks both the shipped limits from `nv2a_regs.h` and the old limits.
- **Draw diagnostics** — `draw_steps` checks the first-sight depth and
  viewport reports, frame dump counters and the replacement draw for
  `RECOMP_GL_XRAY=1`. The periodic `[SURFACE]`, `[PIPE]`, `[MOVERPOS]`
  and `[SINTAB]` reports have retired. For placement, use
  `RECOMP_GL_MOVERS` with a draw count or `RECOMP_GL_DUMP_WORLD=1`
  alongside framebuffer dumps. `vc_debug` checks that old probe settings
  leave the vertex cache alone.
- **DMA routing** — `RECOMP_GL_DMACENSUS=1` counts position arrays and
  texture uploads by address range. A heap address below the arena mark
  is ambiguous. The counts alone cannot identify the correct mapping.
  The census must never read either candidate to compare their contents.
  `draw_steps` checks all five position routes with guest memory unavailable.
- **Known bugs:** a test that fails today in a known way is listed in
  `tests/known-failures.txt`, a race the thread sanitizer finds today in
  `tests/tsan.supp`, and what the address and undefined-behaviour
  sanitizers find today in `tests/asan-known.txt`, each with its known bug,
  the change that removes it, and the release that is to fix it (or, in
  tsan.supp, that it is there by design), which `tests/run_all.py` checks
  every line has. Such a failure is reported on the run and doesn't fail
  it. Anything else does. The fix for a bug takes its lines out, and each
  release checks them (docs/release-checklist.md, step 4). Each entry in
  tsan.supp also says how many reports it may hide in each test ("hides at
  most", about twice the most seen in 30 runs, as the count varies with
  timing), and a test in which one hides more, or any in a test it doesn't
  name, fails: so an entry can't quietly hide a new race in another test,
  or many more of the same. An entry names the narrowest thing that covers
  its bug: the register path's two (`recomp_mmio_read` and `_write`) are
  `race_top:` entries, which hide only the game's own access in them.
- **Skips:** no job goes green on a test that didn't run. Every job that
  runs the engine tests passes `tests/run_all.py --no-skips`: a test that
  skips on a platform its `Runs on:` line names (Linux and Windows without
  one) fails, and so does one that runs where that line says it doesn't, as
  the line is out of date. No list of skips is kept: a test ported to
  Windows changes its own line. `--no-skips` also sets `TEST_NO_SKIPS`, under
  which a case a test would leave out fails, as gl_aa's and gl_backend's
  cases that need 4 samples a pixel or S3TC, which the build image has. A
  GL test with no EGL context fails, so a build image that lost EGL turns
  the jobs red.
- **Warnings:** our code (all but `third_party/` and the generated code) is
  built with `-Wall -Wextra`, and each build job counts the warnings in it,
  once a place (`.github/ci/count_warnings.py`), against its line in
  `.github/ci/warnings.txt`. A count above the line fails the job. A count
  below it passes, and the job's log says the line can come down: a later
  change to CI lowers it, so a code commit never has to change `.github/`.
  At 0, any warning fails the job, as `-Werror` would. The job's log lists
  every warning it counted. These are the static checks of the project
  rules (Workflow 4).
- **Coverage:** on GitHub, the GCC job runs the engine tests again built
  with GCC's line counts (`tests/run_all.py --coverage`), and its log ends
  with each file's lines reached, the files of `src/` and `port/` no test
  builds, and the totals (`.github/ci/coverage.py`). It is for information
  only: it fails nothing, and nothing keeps it, so the cloud's runs before
  a commit leave it out (`linux.sh gcc --no-coverage`). A test that builds
  a piece cut out of a file by text (project rules, How it's written,
  "Tests link the code they test") counts towards the piece, not the
  file. GCC writes a program's counts from an exit handler, which
  `_exit()` skips, so a test that ends with `_exit()`, as one whose
  threads run on does, calls
  `__gcov_dump()` just before it, under `TEST_COVERAGE`, which `--coverage`
  defines: without that, the files it runs read as never run. And each
  compile's counts have names of their own (`tests/coverage_cc.py`, the
  compiler `--coverage` runs), so the programs a test builds from the same
  files (gl_backend's 15) add up, where CI's GCC would keep only the last
  one's. The report names each test whose program still wrote no counts
  (an `_exit()` without the dump, a crash or a timeout), with the files
  that then read as never run.
- **Before a commit,** the jobs the project rules' check 6 gives it run
  on its tree (project rules, Before every commit, 6). Its rows for
  Markdown hold only while no job or test reads a Markdown file, so a
  change that makes one read it names that file here. One is named:
  docs/building-on-linux.md, which `launcher/kit/test_kit.py` reads in
  the GCC job's tool tests, to check that the kit's pipeline commands are
  the doc's. Those rows don't hold for a commit that changes it: with
  nothing but Markdown changed, it still gets the GCC job on its exact
  tree before it.
  - **In the cloud:** every job but Build image and the Windows tests is
    a script in `.github/ci`, run in the build image by
    `.github/ci/docker.sh`, so the same commands run there as on GitHub.
    "Every job" runs the six side by side, as GitHub does, with two
    options GitHub's runs don't take: the GCC and clang jobs leave out the
    engine tests that start threads or measure time (`--side-by-side`), as
    load on the machine changes what they find, and the GCC job leaves out
    the coverage pass (`--no-coverage`, Coverage above).
    Each of those tests says so in a `Runs alone:` line in its run.py's
    docstring (threads, timing or both), and `tests/run_all.py` goes by the
    line: it stops if a test's own files have words that start threads, or
    read the clock or sleep, that its line doesn't say, and a test that
    times through a helper with another name says so in its line. Once all
    six have ended, those tests run alone, built with GCC and then with clang
    (`.github/ci/alone.sh`):
    - `.github/ci/docker.sh "linux tests" .github/ci/linux.sh gcc --side-by-side --no-coverage`
    - `.github/ci/docker.sh "linux tests" .github/ci/linux.sh clang --side-by-side`
    - `.github/ci/docker.sh "linux tests" .github/ci/tsan.sh`
    - `.github/ci/docker.sh "linux tests" .github/ci/asan.sh`
    - `.github/ci/docker.sh conformance .github/ci/conformance.sh`
    - `.github/ci/docker.sh windows .github/ci/windows.sh`
    - then, alone: `.github/ci/docker.sh "linux tests" .github/ci/alone.sh`

    Where check 6 gives the GCC job by itself (an earlier commit of those
    pushed together, or a commit's new tree after `main` moved onto
    commits that don't overlap it), it runs alone on the sandbox and
    whole, but for the coverage pass:
    `.github/ci/docker.sh "linux tests" .github/ci/linux.sh gcc --no-coverage`.
    The shared folder's cloud-builds/sandbox/run-ci.sh runs either way
    (`all`, or the jobs it is given). The sanitizer jobs run every test
    side by side, as they leave timing checks out (`TEST_SANITIZER`,
    `tests/run_all.py`). In ten trials of this on 28 November 2026 no test
    failed, where with every test side by side cpuprof's timing check
    failed (the shared folder's ci-time/FINDINGS.md).

    Each job runs in its published build image, pulled or kept (What is
    kept between builds). Behind the sandbox's proxy, `CI_DOCKER_ARGS`
    gives Docker what it needs, and `CI_BASE` a base image for a build
    image made there (the top of docker.sh). The shared folder's
    cloud-builds/SANDBOX.md has the recipe, with a script that starts
    Docker and sets both. The Windows job's downloads may be
    kept between runs too; each job's builds and tests still run from
    scratch.
  - **On my Windows PC:** the Windows tests, as GitHub runs them, by the
    standing scripts (On my PC, The standing rules and scripts): the
    Python version in ci.yml, llvm-mingw from `.github/ci/llvm_mingw.py`
    (in `Building\cache\llvm-mingw-tests`, where a zip with its SHA-256
    isn't downloaded again, nor a copy unpacked whole from it unpacked
    again), then `python tests/run_all.py`, in the run's own worktree (On
    my PC, The checkout), with TEMP and TMP set to an empty `tmp\` in the run's
    folder, so the tests' own temporary folders are made there too, and
    the run shows it left nothing behind (On my PC, What is written). The
    PC runs Windows 11, not GitHub's Windows Server 2022, so GitHub's run on
    the push is still the one that counts. A pre-approved thread reads
    that run when it ends (Review pack).

    They run there only where Windows could differ: the commit, or one
    pushed with it, changes the platform layer (`src/platform/`), the
    kernel's threads, timers or locks (`src/kernel/`), anything in
    `launcher/`, code built only for Windows (under `_WIN32`), how the
    tests are built or run, or a test that starts threads or measures
    time. When unsure, it could. For any other commit, GitHub's Windows
    tests on its push are its Windows tests, and its review pack says so.
  - **When a server is down:** if the cloud can't get its build images
    because a server is down (GitHub's registry, or, for an image not
    published yet, both of Ubuntu's archives), its jobs run on my Windows
    PC instead, from the images the PC keeps: each job's script in the
    image of its groups, as docker.sh runs it, in a checkout with nothing
    but the commit's tree, and the Windows job with its downloads kept.
    Say so in the review pack.
  - The two machines run their jobs at the same time: the PC its own one
    after another, the cloud its own as In the cloud says.

### Repeated runs

For the hosted `thread_start_memory` stability check, include
`[thread-start-stability]` in the tip commit message of an authorized
push to `codex/b3`. The Linux GCC and native Windows llvm-mingw jobs each
[run the test](../.github/ci/thread_start_stability.py) 20 times in sequence
after their normal checks. Each run rebuilds the test and compares early
and reverse worker starts in fresh processes. A missing test, skip, failure,
timeout or missing pass message stops the step without a retry. Check both
step logs for the pushed SHA and 20/20 consecutive passes. A skipped step
or a single pass in the normal suite gives no stability result.

A known failure that comes and goes, as known bugs 19 and 22 were, or a
race the sanitizer finds only sometimes (bug 20), is measured by running
its test many times: at least 20 runs, reporting how many failed and how.
A fix for one is shown by the same count with and without it, on the same
machine. Where they go:

- **On Linux:** in the thread's sandbox, in the `linux tests` build image,
  where CI's GCC job runs the engine tests, once for each run:
  `.github/ci/docker.sh "linux tests" python3 tests/run_all.py <test>`.
- **On Windows:** on my PC, by the standing scripts, as a `repeat` line in
  the run file asks (On my PC, The standing rules and scripts;
  building-on-pc/README.md has the run file's lines).

Either way it is one test at a time, alone on its machine (On my PC, One
run at a time on each machine).

A new or changed test that starts threads or measures time is run the
same way before its commit (project rules, How it's written): 20 runs in a
row on Linux, and 20 on Windows if it runs there, and it passes every one.
While another thread has the PC, its Windows runs wait until the PC is
free (When the PC is busy). The review pack gives both counts.

### The same engine

For a byte comparison on `codex/b3`, put an `Engine-Compare-Base` trailer
in the tip commit of the authorized push. Give the full 40-character SHA
of the ancestor to compare against. For the shared hashes, the trailer is
`Engine-Compare-Base: 6322c829eeae8f43963fe4f5bf537ca4c73f7d16`.
[Hosted CI](../.github/workflows/ci.yml) compares the pushed revision
against that ancestor on all three builds, including on follow-up fixes.
The job summary records both revisions, the image ID, file counts and
the SHA-256 of each sorted manifest.

[engine_pair.sh](../.github/ci/engine_pair.sh) exports each revision into
a fresh container at `/src`. Both builds use the same image and the
[regular release commands](../.github/ci/engine.sh), version `ci` and the
link check's stubs. [engine_bytes.py](../.github/ci/engine_bytes.py) checks
every `.o`, `.obj` and complete `.a` under `/work/build` or `/work/build-win`.
Missing files and changed digests fail the job. On failure,
`tools/compare_engines.py` gives a separate diagnostic report. A skipped
comparison or an explained difference leaves byte equality unverified.

A change to what the game runs that leaves the engine the same, byte for
byte, needs no test build (project rules, What the game runs). Its review
pack shows that with the engine built from the base tree and from the
change's tree, each checkout mounted at the same path, in each way it's
built:

- with GCC, in the `linux tests` image, as `.github/ci/linux.sh gcc`
  configures it;
- with clang and the options `launcher/linux/build.sh` gives, as the Linux
  package is built;
- as the Windows package, by `launcher/windows/build.sh` with llvm-mingw
  in the `windows` image.

Every object and static library is compared by SHA-256, and every one must
be the same. A linked program isn't compared, as its link's timestamp
differs on every build. No build here has the generated code, so a change
to what makes it (the parts of `tools/` the pipeline runs,
`port/overrides/`, and `templates/runtime/`, which it compiles
against) can't be shown this way. The shared folder's
rules-review/code-quality-2026-11-05/ci/masks/evidence/engine-objects-before-and-after.txt
is an example.

### A pure move

A change that only moves code into other files, such as a big file split
into units (project rules, How it's written 2), can't pass The same
engine: a static the files now share goes extern, and the compilers
inline differently across the new file boundary, so its objects differ
though no line of its logic changed. Its review pack shows that it is a
move instead:

- **CI** on its exact tree, every job (project rules, Before every
  commit, 6).
- **The move check:** `tools/move_check.py` on what is staged against its
  base, with every file it takes code from and every unit it puts code
  into, in one run (tools/README.md, move_check). Its report goes in the
  pack whole, with a word for each line it lists.
- **The engine comparison:** `tools/compare_engines.py` on the engine
  built from the base tree and from the change's tree, in each way The
  same engine builds it, with the statics the move check names as gone
  extern given to `--extern` (tools/README.md, compare_engines). Its
  reports go in the pack whole, with a word for each function it sorts as
  anything else.

Neither tool shows what the game does, so a move still rides a test
build: its commit, however much it moves, is carried by one test build,
alone or with other items (Batches), and that build's testing is its
testing. A change that moves code and changes it too isn't a pure move:
the move is its own commit first (project rules, How it's written 2).

## Compatibility checks

Run these on every build you deliver. Both build.sh scripts end by running
`launcher/check_package.py` on the package they made, and it checks any
other package too (`python3 launcher/check_package.py <package>`). Report
its output. If a check fails, fix it before delivering, except glibc
(below).

### Linux: glibc

The Ally X has glibc 2.43, so a binary that needs anything newer won't
start. The published floor is glibc 2.34 (the package's README.txt). Stay
within it so other distributions keep working.

check_package.py checks that the engine, the launcher and the bundled SDL2
need glibc 2.34 at most, and nothing else from the system but libc, libm,
libGL.so.1 and SDL2 (the engine), libc, libm and SDL2 (the launcher, which
opens OpenGL itself for the setup's window) or libc and libm (SDL2). It also
checks that the engine doesn't need libstdc++: the menu's C++ runtime is
linked in.

Also report:

- `ldd bin/jsrf_recomp` with `LD_LIBRARY_PATH=lib`, in the build image,
  noting any library that is neither bundled nor expected on SteamOS.
- The build image's glibc (`ldd --version`, which build.sh prints).

If the newest version is above 2.34, name the symbol responsible
(`objdump -T <binary> | grep GLIBC_<version>`) and tell me before
delivering. If it is above 2.43, do not deliver; fix it first.

### Windows: DLLs

check_package.py checks that each program and DLL imports only the DLLs
bundled beside it (SDL2, libepoxy-0 and libwinpthread-1 in `engine/`) or
ones that are part of Windows 10 and 11. package.sh prints the DLLs the
launcher and the engine import. Report the list.

### Windows: it starts

On the PC, from the package as delivered, `engine\jsrf_recomp.exe
--version` prints the build's version, which shows that Windows loads it
and every DLL it needs, and `engine\jsrf_recomp.exe --check-game` on my
game folder prints `ok`. Neither starts the game. Report both outputs.

### Windows: the idle run

On the PC, the package as delivered then plays the game's title on its
own, with nobody at the pad, to show that the build gets that far and stays
up:

- **How:** with the standing idle run, `Building\scripts\idle-run.ps1`, run
  from there and never copied (the shared folder's
  building-on-pc/idle-run/README.md says how), on a second copy of my
  portable folder, made as for testing (Delivery package), so the copy I
  test with isn't touched, minimized and muted as a playback run is
  (Playback runs). The game shows its title and the scene behind it, and
  about 3 minutes 40 seconds in (the game's frame 13415) goes back to the
  intro, loading the title again. The run ends there, and the game is
  closed through its window, not killed. input-playback/PHASE-0.md's six
  idle runs are what it looks like.
- **Passes** when its log, read in full on the PC, has the build's version
  on its first line, shows the title loaded at the start and again after
  the timeout (two `[LOAD]` lines for mission 0000005A's stage 00010000),
  and has no crash or freeze report (`[CRASH]` or `[FROZEN]`). The script
  checks those lines and says which it found. Report it with the other
  checks in TESTING.md.
- **If it fails,** the build isn't delivered until it's fixed, or until
  I've seen why and said to go on.
- **Its pacing,** for information only: `tools/logsum.py`'s totals and
  finish line for the run go in TESTING.md beside the last tested build's
  idle run. The title plays the same way each time, so a build that drops
  frames shows there. They fail nothing. A run started minimized is
  compared only with one started minimized too (the first has none): a
  window opened minimized on Windows puts no frame on screen until it is
  shown, so the presenter's lines (`[PRESENT]`) count none, and no display
  is measured.

### Linux: the idle run

On the Ally X, the Linux package as delivered plays the same idle run, so
Linux gets the check on every build that Windows has:

- **How:** as a batch with only its idle line (Playback runs, On the
  Ally X), on a copy of the Playback folder's portable folder, so nothing
  of mine there is touched, minimized and muted, with the screen woken
  and held. The game is closed through its window, not killed.
- **Passes** as the Windows idle run does, from the same log lines, and
  its log's `[WIN]` line also shows it paced by the screen's refreshes.
  If the Ally X is off, asleep, in Game Mode, off power or in use, the
  run waits for the next build, and TESTING.md says so; it fails nothing
  then.
- **If it fails,** as the Windows idle run.

### Linux and Windows: package contents

check_package.py checks that each package holds exactly the files it lists:
the launcher, JSRF-PC Tools, the engine and its bundled libraries,
README.txt, VERSION, and `licences/` with a licence for each of them, plus
the icon on Linux. So no
game files, logs, source, or anything left over from debugging. A file added
to a package goes on that list in the same commit. It also checks that text
files have the platform's line endings once: LF on Linux, CRLF on Windows,
never `\r\r\n`.

A package without the engine holds the same files but the engine, and its
kit: check_package.py checks the kit's own files (kit.json, expected.txt
and build_engine.py, with LF line endings on both systems), the engine's
path and the version in kit.json, the hashes' form in expected.txt, and
that its tools are the ones the setup asks for. The tools archive beside it
must hold one folder, `tools`, with Python, capstone, Zig and the mark the
setup reads, and no link pointing out of it.

### Linux and Windows: against the last tested package

Compare each package with the last one I tested: the files it holds, and
each file's size and SHA-256. Every difference comes from the change or the
version, or is explained in TESTING.md before delivery. A library built here
differs in its build ID and build folder each time, so for those compare
what it exports and needs (`objdump -T` and `objdump -p`) and its size. A
bundled library that changed when its source and recipe didn't means the
build image changed: find why before delivering.

## Delivery package

One folder per build, named `<date>-<commit>-<topic>` (as in
`2026-10-23-ce20630-menu-cleanup`). It is made in `Building\` on the PC,
by the standing build scripts from its BUILD.txt (On my PC, The standing
rules and scripts), or in the sandbox while another thread has the PC
(When the PC is busy),
and kept in the shared folder's `test-builds/`, which stays the record,
holding (a light build holds less: Light builds):

- `JSRF-PC-<version>-linux-x86_64.tar.gz` and
  `JSRF-PC-<version>-windows-x86_64.zip`: the two package.sh outputs,
  renamed with the version, as releases are (docs/versioning.md).
- `SHA256SUMS.txt` for both.
- `TESTING.md`: the test checklist below.
- `<folder>.html`: the test list, made from TESTING.md (Test list, below).
- `REPORT.md`: the change report below, when the build carries a change.
- The full diff against the commit it was built from, when the tree has
  uncommitted changes.

Each package reaches its device the way I fetch it, and its SHA-256 is
checked against SHA256SUMS.txt after every copy:

- **Linux:** the package is attached to your message in the thread, as a
  file I download in the browser on the Ally X. My Linux logs come back
  the same way, attached to my message.
- **Windows:** the package stays on the PC, extracted in
  `Building\<folder>\`, and I run it from there. Before I test, my
  portable folder in `Building\` is copied next to its JSRF-PC.exe as
  `data\` (as `portable\` for a build from before the data folder,
  docs/portable-mode.md), without its logs. In that copy's developer.cfg
  the switches TESTING.md names are set, and every other one goes back to
  its default, so a switch left on from an earlier test can't change this
  one. The build then starts with my settings and saves, ready to
  test. Progress I make there stays in that build's copy. Its test list
  goes to `Testing\` (Test list, below). A package made in the cloud is
  copied there from `test-builds/` once the PC is free, then set up the
  same way.

Never include game files, generated code, or logs in what you send me,
except inside the packaged build.

My Claude folder, on the Windows PC, has `Building\` for builds (Where the
work runs), `building-on-pc\` for the PC's claim (When the PC is busy),
`Testing\` for test lists, with their results in
`Testing\Results\`, and `Source\` for source backups
(docs/release-checklist.md, step 12). The shared folder's
test-lists/README.md has its path.

## Test checklist (TESTING.md)

- **What it is:** the change in one or two lines, the version string, which
  of this thread's test builds it is (At a glance), and the packages with
  their SHA-256.
- **Built from:** the commit, whether the tree had uncommitted changes and
  its tree's hash, the machine it was built on, the generated code
  (functions translated, 0 failed, whether it was the kept copy, and
  gen_diff's report when it was made again for a change to what makes it:
  What is kept between builds), the toolchains, and the build images, by
  name and digest, with their packages.
- **Checks done here:** the compatibility checks, the comparison with the
  last tested package, the tests, and anything run in the sandbox or on
  the PC. Everything else is unverified.
- **What to test:** numbered steps for the areas the change's code touches,
  and nothing else, each saying exactly what to do and on which device,
  what I should see if it works, and what I'd see if it doesn't. A change
  to a shared layer also has the smoke set's runs (The smoke set). A step
  can be a playback run, `Playback: <run> on <device>`, which you run and
  mark from its log (Playback runs).
- **Where:** Desktop Mode, Game Mode, or both on the Ally X, and the Windows
  PC. A step for the laptop is marked optional, and only for a change that
  could act differently on AMD's Windows driver.
- **Switches:** each logging switch, and any other Developer switch, the
  test needs on each device, with its value. On the PC they are set for me
  (Delivery package); on the Ally X the step says which to tick.
- **Saved runs:** in a pre-approved thread (docs/pre-approved-threads.md),
  each step names the saved run that tests it, from the shared folder's
  `input-playback/RUNS.md`, or says that I test it by hand.
- **Order:** one platform at a time, starting with the work's target
  platform. That is Linux (the Ally X) unless the work is for Windows, such
  as a Windows bug. Its steps come first, and testing stays on it, through
  any fixes and new builds, until every step there passes. Only then does
  testing move to the other platform, on the same build, as each build
  carries both packages. After any fix, the steps already passed that it
  could affect are run again on the new build.
- **Release builds:** also a fresh install and an upgrade, on both
  platforms: the Ally X and the Windows PC. The fresh install is the
  package extracted to a new folder, with the settings, cache, and log
  folders renamed first and put back after (not deleted: a disc image's
  saves are in them). The upgrade is the new build started over the
  previous release's settings and saves, which must carry over unchanged.
  docs/release-checklist.md has the rest of a release's steps.
- **What to send back:** the test list's results, the full last-run.log
  from each run, and screenshots of anything visual. The package's
  README.txt says where the log is kept: `data/logs/` beside the launcher
  (in a build from before the data folder, "Where things are kept", and
  `portable/logs/` in portable mode). Linux logs come attached to my
  message in the thread. Windows logs are read on the PC, in the build's
  own `data\logs\` (`portable\logs\` before), so I don't need to send them.

## The smoke set

A fixed set of saved runs (input playback's recordings of my play, which
play back with nobody at the pad), a few minutes each, that goes through
the game end to end: the start to the title, a new game and the tutorial,
one stage in each area, a save and a load, File > Restart, and the garage's
graffiti picker. It finds what a change's own steps can't: a shared layer
breaking a stage nobody was looking at.

- **When:** every test build of a change to a shared layer, and every
  release (docs/release-checklist.md, step 8). A shared layer is any of
  the layers but `port/` in the project rules (Where code goes, 2): the
  recompiler and the pipeline, the kernel, the device models, the renderer
  and the platform layer, and the build itself (the CMake files, the build
  images, the flags). When unsure, it is one.
- **Where:** on the PC and on the Ally X, and on the OptiPlex when it is
  free, with nobody at the pad, as input-playback/RUNS.md says, minimized
  and muted as every playback run is (Playback runs). Each run is a step
  in TESTING.md, and it passes when its log, read in full, shows what the
  step says I'd see.
- **The runs** are the saved runs input-playback/RUNS.md lists for it,
  since input playback shipped in b2.2 (24 November 2026). A new
  feature's own saved run joins them (project rules, How it's written).

## Batches

One test build can carry several ready items, so I test them in one go.

- **What goes in one:** items with the same target platform (Test
  checklist, Order) that don't change the same code. An item whose fix
  could change what another's steps test goes in a build of its own.
- **TESTING.md** has one section for each item, naming its backlog row,
  with its own numbered steps, and one test list is made from it. REPORT.md
  has one section for each item too.
- **A failed step** belongs to its item, which is fixed and built again
  with the rest, and the steps it could affect are run again (Test
  checklist, Order). If it can't be told which item a failure comes from,
  the next build leaves out the items it could be.
- **The commits** are still one for each item (project rules, How it's
  written 2), proposed in turn once that item's steps have passed, in the
  order the build applied them, so the last commit's tree is the one I
  tested. Each has its CI on its own tree, as the project rules' check 6
  gives it (Before every commit, 6).

## Light builds

While I'm judging how something looks or feels, a build between those that
could be committed can be light: what I look at, with less around it. It
is offered on a card, and I choose.

- **It has:** the generated code (0 failed); the package for the device I
  test on, with its SHA-256 and the package check (Compatibility checks);
  the engine and tool tests (Building, 4); for the Windows package, the
  start check, one idle run and the copy of my portable folder (Delivery
  package); and a NOTE.md of a few lines: the version, which of this
  thread's test builds it is (At a glance), what changed since the last
  build, and what to look at.
- **It leaves out:** the other system's package, the comparison with the
  last tested package, TESTING.md and its test list, REPORT.md, and any
  further idle run.
- **It proves nothing for a commit.** The build that is to be committed
  gets everything, as any test build does, and the commit is its tree,
  byte for byte. My logs from a light build are still read in full
  (project rules, Workflow 5), against its NOTE.md.
- **Never light:** a fix for a crash, a hang, a freeze or a lost save; a
  change to the recompiler, the kernel or the build; a release.

## Test list

I mark TESTING.md's steps in a page made from it, on the Windows PC, for
every device's testing, and you read my answers from my Claude folder.

- **Made** with `make_test_list.py` in the shared folder's `test-lists/`,
  from TESTING.md as it is delivered: one page that works offline in any
  browser. Each `- [ ]` step gets Pass, Fail, Skip and a notes box, and an
  empty label line in a step, such as `Browser:`, gets a box to fill.
- **Delivered:** `<folder>.html` is copied from the build's folder to
  `Testing\`, where I open it. If TESTING.md changes, the list is made
  and copied again under the same name: my answers carry over by step, and
  the page says the list changed.
- **Read back** from `Testing\Results\<folder>.results.json`, which the
  page's Save results writes, with test-lists' `read_results.py`. It
  checks that the results are for that list and that version of its text.
  If the file can't reach `Testing\Results\`, I paste the same text into
  the chat (More > Copy results).
- **My results count as my message** (project rules, Workflow 5): a step I
  marked Fail, Skip, or nothing hasn't passed, and one I marked Pass still
  has its log read in full. Record them in TESTING.md's notes, as before.
  In a pre-approved thread, they are what lets a commit through
  (docs/pre-approved-threads.md).

## Change report (REPORT.md)

- **Root cause,** what went wrong and the model behind it, with your
  confidence and the evidence.
- **Diagnosis:** a link to the written diagnosis, and when I agreed it.
- **History:** earlier fixes in the same code, and which of them this
  replaces or removes.
- **Files touched,** with lines added and removed.
- **Why it fixes the root,** whether the same model can cause other bugs,
  and which existing helpers it reuses.
- **Regression test:** the test, and that it fails without the fix. Or why
  there isn't one, and what catches the bug again instead.
- **Overrides:** for each game function override or hook added or changed,
  why it isn't fixed at the source.
- **Short-term steps:** each one the change takes, why now, and the row
  that replaces it (project rules, Long term first), or none.
- **Docs** updated in the change.
- **New functions,** each with why no existing one does the job.
- **Platform impact:** Linux and Windows, saying which were built or
  verified and which were not.
- **Gamescope (Game Mode) risk,** if any.
- **What to test:** the checklist.
- **Unverified:** everything not proven here.
- **Proposed commit message.**

## Review pack

Everything I need to approve one commit, in one file: `REVIEW.md`, in a
folder for that commit in the work's folder in the shared folder, with
what it links to beside it. In this order:

- **What I'm asking:** the commit, and the `origin/main` it goes on,
  checked against GitHub (`git ls-remote origin main`) just before
  writing. The ask itself goes on a card in the thread (project rules, at
  the top).
- **Testing:** each step of the test list, with its device and my result,
  and every step still untested, with the device it needs (project rules,
  Workflow 5).
- **The six checks** (project rules, Before every commit), each with its
  result: what's staged, and the push gate's run on it and the proposed
  message (project rules, Workflow, The push gate); the diff, with its
  SHA-256 and whether it is the test build's byte for byte (or, in a
  batch, its item's part of it); the commit message; the root cause, its
  model and the regression test, or for a feature where it lives; each
  added or edited document, rendered whole; and each CI job with its log,
  the Windows tests' on the PC among them where Windows could differ (CI,
  Before a commit).

Nothing it needs is left to another message or file I haven't been
pointed to.

In a pre-approved thread (docs/pre-approved-threads.md), the pack
is the commit's record, written the same way before the commit. What I'm
asking becomes what is committed and pushed, on which `origin/main`, and
under which pre-approval (my words and their time). If `origin/main` moved
after its tests, the pack also gives the commits it now goes onto, the
check both ways and its answer (docs/pre-approved-threads.md, Alongside
other threads), and what ran again on the new tree. GitHub's run
on the push is added when it ends.

## A row's files in the shared folder

The shared folder holds 50,000 entries at most, files and folders counted
together, so a row keeps there only what is read again.

- **Packed as it's made:** output a run writes more than about 100 files
  at a time (`tools/compare_engines.py`'s `--out` folder, a batch's
  per-play files) reaches the shared folder as one `.tar.gz` beside its
  summary, never as loose files.
- **Cleared after the row's last push:** once GitHub's run on the row's
  last push has passed (or the row is dropped or moved), its thread clears
  the row's work folder, keeping only:
  - every log: `.log` files, and a run's console output (`.out`, `.err`,
    `*-out.txt`);
  - the summaries: every `.md` (the plan, findings, briefs, review packs,
    results, handoffs) and results tables;
  - the diffs the review packs name, and any diff of work not committed;
  - what an open row, an open known bug or these docs name.

  Everything else goes: packages and their parts, engine comparisons and
  their archives, per-play check files, repeated runs' outputs, SHA-256
  lists, stamps, source snapshots and bundles of pushed commits, and
  copies of scripts.
- **Said in the review pack:** what was cleared (files, folders and size)
  is added to the row's last review pack, with GitHub's run.
- **Batches that aren't a row's** (the nightly batch, the OptiPlex's)
  clear their files the same way once their results are read and written
  up.
- **Never cleared this way:** `test-builds/` (its record stays: Delivery
  package), `release-prep/`, `known-bugs/`, and the standing folders
  (`building-on-pc/`, `standing-scripts/`'s scripts, `input-playback/`,
  `test-lists/`, `cloud-builds/`).

## Optional habit

Keep a local, untracked BRINGUP.md in the sandbox listing the commands run
and the errors seen, so a long session can be resumed.
