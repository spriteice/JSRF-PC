# xbox_apu — MCPX APU Audio Emulation

> **From the xboxrecomp toolkit,** by Ned Heller (sp00nznet), written for
> the toolkit's own work, much of it on Burnout 3: Takedown, on Windows with
> Direct3D 11. JSRF-PC keeps it for how the APU works. Where it differs from
> how JSRF-PC is built or changed,
> [building-on-linux.md](../../docs/building-on-linux.md) and
> [project-rules.md](../../docs/project-rules.md) are right, and this doc is
> out of date there: say so. The generated code is never edited, and a bug
> is fixed where it starts, not stubbed out or guarded around.

Hardware emulation of the Xbox's MCPX APU (Audio Processing Unit), extracted from [xemu](https://github.com/xemu-project/xemu). The APU is a custom chip with three processors:

- **VP (Voice Processor)** — 256 hardware voices, ADPCM/PCM decode, pitch shifting, envelopes, HRTF 3D audio. xemu's, in `apu_vp.c`.
- **GP (Global Processor)** — the DSP that runs the title's effects image (reverb, the 3D sounds' crosstalk, the sends and mixers). Its DSP isn't run (`apu_dsp.c`). In its place `apu_gpfx.c` follows the effects settings the title gives it, and JSRF-PC's own reverb and 3D placement run from them (`apu_reverb.h`, `apu_hrtf.h`; Audio > Audio effects).
- **EP (Encode Processor)** — the DSP for AC3/DTS encoding. Not run: the front mixbins go straight to the output (`apu_dsp.c`).

The sound goes out through SDL2's audio (`apu_sdl.c`), on Linux and Windows, at 48 kHz stereo 16-bit. If SDL's device doesn't open, `apu_output.c` falls back to `waveOut`, on Windows only.

## How the engine reaches it

- **Start:** port/main.c calls `mcpx_apu_init_standalone` with the guest's
  physical memory, the window at guest VA 0x80000000, as the APU addresses
  physical memory.
- **Registers:** the title's loads and stores to the APU's registers
  (0xFE800000 on) reach `mcpx_apu_mmio_read` and `mcpx_apu_mmio_write`
  through src/kernel's `kernel_mmio.c`, which port/main.c points at its APU
  handlers.
- **Frames:** the VP runs in its own thread (`apu_pacing.c`), at the
  hardware's frame rate, paced on the output's ring (`apu_ring.c`).

## Files

| File | Purpose |
|------|---------|
| `apu.h` | **Public API** — init, shutdown, MMIO |
| `apu_state.h` | APU state struct (VP, GP, EP, DSP core, 256 voices) |
| `apu_regs.h` | MCPX APU register definitions and field masks |
| `apu_core.c` | Start and shutdown, the MMIO handlers, and the 10-second `[APU]` line |
| `apu_output.c` | The output: the back end opened, its `waveOut` fallback, and the test tone |
| `apu_pacing.c` | The frame thread, paced on the output's ring |
| `apu_mixer.c` | The software mixer, which mixes DirectSound's buffers to the output |
| `apu_core.h`, `apu_output.h`, `apu_pacing.h`, `apu_mixer.h` | What each of those four gives the APU's other units, and nothing more: each keeps its own state, which the others read through these (the mixer's voices, the test tone and the mute, the running APU) |
| `apu_vp.c` | Voice Processor — decode, resample, mix, envelopes, HRTF |
| `apu_dsp.c` | The GP and EP, not run: the mixbins passed through |
| `apu_gpfx.c`, `apu_gpfx.h` | The GP's effects settings, followed, and JSRF-PC's own effects run from them |
| `apu_reverb.h`, `apu_hrtf.h` | JSRF-PC's reverb, and the 3D voices placed from their HRTF settings |
| `apu_sdl.c`, `apu_xaudio2.h` | The output, with SDL2's audio, behind the entry points apu_xaudio2.h declares (named for the toolkit's XAudio2 output) |
| `apu_ring.c`, `apu_ring.h` | The output's ring, without SDL: what the APU pushes, what the device pulls, the counts the APU paces itself on, `RECOMP_APU_FAKE_SINK`'s thread, and Audio > Mute (`xa2_set_mute`), silence in place of what the device takes from the ring, at the same pace; apart from `apu_sdl.c` so that tests/apu_pacing links it |
| `apu_device_line.h` | The `[APU]` line saying what the sound device took, made from plain values (tests/apu_device_line) |
| `apu_channels.c`, `apu_channels.h` | The two sides of the sound, in the log (Developer > Logging > RECOMP_APU_CHANNELS) |
| `apu_shim.h` | QEMU compatibility (threads, atomics, clocks), on `qemu_shim.h` |
| `qemu_shim.h` | The QEMU types xemu's code is written against (below) |
| `apu_debug.h` | Debug logging macros |
| `fpconv.h` | IEEE 754 float/int conversion utilities |

## Output timing

Each 32-sample VP frame has a monotonic deadline. The fill error at a
pull trims the rate by at most 0.5%. The ring target defaults to 40 ms
with a minimum of two callback periods, bounded by the ring capacity.
After three periods of production without a pull the ring retains the
latest target of sound. The normal output report separates short pulls
before the first audio from later ones, counts missing frames and reports
stops. A short pull measures the ring, not speaker output.

The optional raw mix writer runs on its own thread. It drains on normal
exit or restart and reports any omitted 32-sample frames. Treat a capture
with omissions or write errors as incomplete.

## What the log says

Always on: at the open, `[APU] the sound device as opened:` the driver, what
the default device itself mixes at as SDL says, and what SDL hands the ring,
including the negotiated callback size. This can differ from the physical
device period. Once a second the running monitor checks SDL for a stopped
device and retries missing output. A successful reopen retires waveOut.
Normal exit and restart join the frame thread before closing output.
The MMIO state survives until teardown so a failed relaunch can restart
the same device model.
In the
10-second `[APU]` status line, the music's watchdog: the highest count in the
last ten seconds at +0x68 of the sound library's stream handles, which stops
the music at 300 (`apu_core.c`, from port/overrides/sound.c's hook on the
check). The GP reads the first scratch page through GPSADDR and
acknowledges commands at offset 0x810. The first three acknowledgements
include the resolved doorbell offset.

Under Developer > Logging's `RECOMP_APU_STATS`, beside the once-a-second
lines it had: how many times the device pulled and the longest time between
two pulls (`apu_ring.c`); the gaps between voice processor frames, the
longest and how many over 5 ms, with a gap across a halt, the counter off or
a pause counted apart (`apu_pacing.c`); and every ten seconds two lines from
`apu_vp.c`: the front end's traps for an idle voice, the title's methods queued
in one, FEDECPARAM read in one and how often it wasn't the trap's voice, and
how many reports each idle voice took before it left its list; then, for
each voice the title turns off, the time from its VOICE_OFF to the first
frame that finds it out of its list, which is what DirectSound's stop wait
spins on.

Under `RECOMP_APU_WATCH`, `[APUWATCH]` lines (`apu_vp.c`): each change of a
playing voice's BA, LBO, CBO or EBO between two frames that the voice
processor didn't make, said as made by a method or in memory with no method
(at most 2000); and for line B, an ADPCM mono buffer voice started with EBO
12351, what follows its line in memory (its peak and loudness decoded, from
the blocks there that decode as ADPCM, with how many of them do, and a hash
of the bytes, not the bytes) at VOICE_ON and as it passes sample 11647,
then when the game looks at its position after that (a VOICE_LOCK with
nothing changed under it) and stops it.

## Voice Processor Details

PIO methods and VP frames share the frame lock. While trapped the front
end buffers methods in order and reports remaining space in bytes. Returning
to free running drains the FIFO. The VP continues mixing and reports each
idle voice once until it leaves the list or restarts. This also protects
voice stops from concurrent envelope updates. See the related observations
by rtaranu in xboxrecomp #334 and #340.

The VP processes 256 hardware voices per frame:

- **ADPCM decode**: Xbox ADPCM (4-bit, 64-sample blocks)
- **PCM formats**: 8-bit unsigned, 16-bit signed, 24-bit
- **Buffer end** — EBO includes the final source sample. One-shots retire after the resampler mixes the final output frame, including short buffers.
- **Pitch**: Log2 fixed-point (4.12 format). Pitch 0 = 48kHz native rate.
- **Envelopes**: Multi-segment amplitude envelopes (attack, decay, sustain, release)
- **HRTF**: Head-Related Transfer Function for 3D positional audio
- **Mixbins**: 32 output channels, voices route to any combination
- **Filters**: Per-voice low-pass/high-pass (IIR biquad)

## Register Map (Key Registers)

```
Offset      Name                   Description
──────────────────────────────────────────────────
0x1000      NV_PAPU_ISTS           Latched notifications, trap level and global summary
0x1004      NV_PAPU_IEN            Source and master enables
0x1100      NV_PAPU_FECTL          Frontend control
0x1300      NV_PAPU_FEDECMETH      Decoded method
0x1304      NV_PAPU_FEDECPARAM     Decoded argument
0x1324      NV_PAPU_FEMEMADDR      Completion address
0x1334      NV_PAPU_FEMEMDATA      Completion write
0x2000      NV_PAPU_SECTL          Synth engine control
0x2008      NV_PAPU_XGSLIM         Sample period (zero disables wrap)
0x200C      NV_PAPU_XGSCNT         Writable sequencer sample count
0x202C      NV_PAPU_VPVADDR        VP voice address base
0x3000+     NV_PAPU_GP*            Global Processor registers
0x4000+     NV_PAPU_EP*            Encode Processor registers
```

[`apu_regs.h`](apu_regs.h) defines the offsets. The table in
[`apu_core.c`](apu_core.c) handles the main register bank and the VP
method window at 0x20000. The addresses are byte offsets into the APU
aperture. Each aligned word has one atomic storage location. Partial
writes update only their lanes, including when an access spans two words.
An unlisted main register retains ordinary storage. VP writes queue while trapped.
PIO_FREE reports the available space in bytes. RECOMP_APU_STATS logs the
first four writes to each of 0x2008 and 0x200C before applying masks.
The same trace reports the count, limit, wrap count, waits with the
sequencer off and the state of both experiments. The guest totals count
SECTL transitions into and out of counter mode, XGSCNT writes and arrivals
of PIO methods 0x104 and 0x10C. Totals include changes between VP frames.
A queued method counts once on arrival. These methods appear in the DSP
recovery path. Their hardware effects remain unknown.

JSRF sets a limit of 2,048 samples and clears the count before enabling
the sequencer. Each full VP frame advances XGSCNT by 32 samples, including
when the front end is trapped. At the limit the counter keeps any remainder.
A zero limit lets the 32-bit count run freely. Turning the counter off takes
effect at the next due frame. DSP command acknowledgements continue.
Every output slot gets 32 fresh stereo samples. When the DSP does not
run, the monitor clears just that slot before adding the test tone or
software mixer to the finished 256-sample batch. This prevents old
samples from leaking through a stop or accumulating across batches.
A waiting worker consumes no slot.

Only the optional RECOMP_APU_SEQUENCER_HOLD=1 experiment defers that
frame until resume or 5 ms after the last full frame. Startup, test tones
and software mixer output bypass it.

The model draws on xboxrecomp's [sample counter](https://github.com/sp00nznet/xboxrecomp/commit/5e40efb)
and [sequencer hold](https://github.com/sp00nznet/xboxrecomp/pull/264).
Only the register programming is confirmed for JSRF. Its bit 3 service
reprograms the sequencer, restarts DSP processing and requests a 10 ms
stall. There is no evidence this should happen every 42.67 ms.
`RECOMP_APU_SAMPLE_IRQ=1` enables that experiment by latching ISTS bit 3
on wrap. The ordinary IEN mask and write-one-to-clear rules apply.
The two switches are independent. Leave both unset for normal play.

The timer's vector 5 query and guest reads use the same interrupt
calculation. Writing a one acknowledges a latched notification. The trap
source stays asserted while the full mode field equals TRAPPED. HALTED
shares one bit but raises no trap. The summary requires both the global
enable and an enabled source.

The frame lock protects pause and wake decisions. The decode lock covers
publication of an idle voice's method, argument and trap mode. Guest
methods wait in the FIFO until the guest returns to free running.
When both locks are needed, take the frame lock first. Method dispatch
releases the decode lock before taking a voice lock. The
[register cases](../../tests/apu_registers/test_main.c) exercise the
public MMIO path and the [trap cases](../../tests/apu_trap_lines/test_main.c)
check an idle report across another method.

### Following a sound through slot reuse

Each executed VOICE_ON advances the slot's generation. A VP frame
waiting for an unlock must recheck both ACTIVE and the generation.
A replacement starts on the next list walk. Reading FEDECPARAM during
an idle trap checks ACTIVE under both locks. The first violation logs
`[CHECK] ... idle report for active voice` even with statistics off.
It leaves the report and the game's handling unchanged.

With `RECOMP_APU_STATS=1`, join `[VOICE]` lines within one process.

* `play` and `stop` identify the guest caller's return address and game
  handle. `where` is the guest position address. A nonzero `req` tags
  methods submitted on that thread inside the call, even if the FIFO
  drains later. Zero leaves the caller unknown. A play can issue an OFF
  before an ON when the game's buffer is busy.
* `push` samples the single-copy positional buffer's status before play
  on the skater's animation path. For a successful query (`hr=00000000`),
  bits in `0x80000001` are the game's busy test. With Skate push overlap
  enabled, `copy=1` through `3` select alternate buffers. Zero keeps the
  original, including on exhaustion or setup failure. Match by `req` to
  see whether a stop actually followed. Status alone cannot prove a cut.
  [skate_sound](../../tests/skate_sound/test_main.c) drives these overrides
  with synthetic service calls. Live allocation and audibility need a game run.
* Match `start` and `off` by hardware slot `v` and `gen`. The latter is
  the title's VOICE_OFF. Other endings are `release`, `source-end`,
  `stream-stop` and `stream-empty`. Age counts 32-sample VP frames.
  BA, LBO, CBO and EBO are the buffer base, loop, fetch and end positions.
  The fetch position can lead audible output.
* `handler` records the DirectSound owner table entry if the guest
  reaches the per-voice handler for this trap. `out` means a walk saw
  the slot absent. `reuse` means another start arrived first. Both give
  the previous start's idle reports and parameter reads. A handle, an
  owner or a slot alone cannot identify an individual sound.

[apu_fe_race](../../tests/apu_fe_race/test_main.c) runs 20 independent
three-thread checks and injects an active voice at parameter read.
[apu_mix](../../tests/apu_mix/test_main.c) replaces a locked voice during
the wait and checks its first sample and position.

## The QEMU shim

xemu's code is written for QEMU's types, and `qemu_shim.h` gives it those,
with C11 equivalents and the Win32 primitives (`src/platform` provides them
on Linux), so the code compiles standalone. `apu_shim.h` includes it.

| QEMU Type | Replacement | Notes |
|-----------|-------------|-------|
| `hwaddr` | `uint64_t` | Hardware address |
| `MemoryRegion` | Struct with size + opaque | MMIO region stub |
| `PCIDevice` | Struct with devfn + config space | PCI device stub |
| `QemuMutex` | Struct holding a `CRITICAL_SECTION` | Win32 mutex |
| `QemuCond` | Struct holding a `CONDITION_VARIABLE` | Win32 condition variable |
| `QemuThread` | Struct holding a `HANDLE` | Win32 thread |
| `qemu_irq` | `int` | Interrupt stub |

Helper macros:
```c
muldiv64(a, b, c)    // 128-bit multiply-divide (uses _umul128 on MSVC)
ctz32(val)            // Count trailing zeros
GET_MASK(v, mask)     // Extract masked field
SET_MASK(v, mask, val)// Set masked field
```

## Dependencies

- src/platform — the Win32 primitives, on POSIX on Linux
- SDL2 — the sound output
- `kernel32` and `winmm`, on Windows
