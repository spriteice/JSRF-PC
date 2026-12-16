# Step 5: Building the Runtime

> **From the xboxrecomp toolkit,** by Ned Heller (sp00nznet), written for
> the toolkit's own work, much of it on Burnout 3: Takedown, on Windows with
> Direct3D 11. JSRF-PC keeps it for how the pipeline and runtime work. Where
> it differs from how JSRF-PC is built or changed,
> [building-on-linux.md](../building-on-linux.md) and
> [project-rules.md](../project-rules.md) are right, and this doc is out
> of date there: say so. The generated code is never edited, and a bug is
> fixed where it starts, not stubbed out or guarded around.

## Overview

The lifted C code from Step 4 is just one piece of the puzzle. It expects to run in an environment that mimics the original Xbox: memory at specific addresses, kernel functions available for calling, a D3D8 graphics device, and input from Xbox controllers. The runtime provides all of this.

The runtime has four major subsystems:
1. **Memory Layout** -- map Xbox virtual addresses into Windows process space
2. **Kernel Shim** -- replace 147+ Xbox kernel functions with Win32 equivalents
3. **Graphics** -- draw what the game's own Direct3D 8 tells the NV2A to draw, with OpenGL
4. **Input** -- map the host's pads to the Xbox controller, through SDL2

## Memory Layout

### The Problem

Xbox games use hardcoded absolute addresses for all global variables. When the original code does `mov eax, [0x004D532C]`, it expects a specific variable at that exact address. On Windows, address space layout randomization (ASLR) and existing allocations mean address `0x004D532C` is not available by default.

### The Solution: CreateFileMapping + MapViewOfFileEx

The runtime creates a file mapping object backed by the page file and maps views of it at the exact Xbox virtual addresses:

```c
// Create a 64 MB file mapping (Xbox total RAM)
HANDLE hMapping = CreateFileMapping(
    INVALID_HANDLE_VALUE,   // page file backed
    NULL,                   // default security
    PAGE_READWRITE,         // read-write access
    0, 64 * 1024 * 1024,   // 64 MB
    NULL                    // unnamed
);

// Map the base view at address 0x00000000
void *base = MapViewOfFileEx(
    hMapping,
    FILE_MAP_ALL_ACCESS,
    0, 0,                   // offset 0
    64 * 1024 * 1024,       // 64 MB
    (void*)0x00000000       // requested base address
);
```

### Why Not VirtualAlloc?

An earlier approach used `VirtualAlloc` to reserve memory at the target addresses. This works for the basic case, but fails for **memory mirrors**. The Xbox has 64 MB of physical RAM that is identity-mapped, but some games access it through mirrored addresses (e.g., `0x80000000 + offset` is the same physical memory as `0x00000000 + offset`).

With `VirtualAlloc`, two allocations at different addresses are completely independent -- writing to one does not affect the other. With `CreateFileMapping`, two `MapViewOfFileEx` calls on the same mapping object create true aliases: writes to one view are instantly visible through the other, because they share the same physical pages.

### Mirror Views

The Xbox maps its 64 MB of RAM at multiple address ranges. The runtime pre-maps 28 mirror views:

```c
#define XBOX_NUM_MIRRORS 28

for (int i = 1; i <= XBOX_NUM_MIRRORS; i++) {
    uintptr_t mirror_addr = (uintptr_t)i * 64 * 1024 * 1024;
    g_mirror_views[i-1] = MapViewOfFileEx(
        hMapping,
        FILE_MAP_ALL_ACCESS,
        0, 0,
        64 * 1024 * 1024,
        (void*)mirror_addr
    );
    // Some mirrors will fail (address already in use) -- that's OK
}
```

Not all mirrors succeed -- Windows may have DLLs or other allocations at some addresses. For Burnout 3, 4 out of 33 attempted mirrors fail due to address conflicts. This is acceptable because the game primarily accesses RAM through the base view.

### Section Loading

After mapping, the runtime copies XBE section data to the correct addresses:

```c
// Copy .rdata (read-only data: strings, vtables, constants)
memcpy((void*)XBOX_RDATA_VA, xbe_data + RDATA_RAW_OFFSET, XBOX_RDATA_SIZE);

// Copy initialized .data (global variables with initial values)
memcpy((void*)XBOX_DATA_VA, xbe_data + DATA_RAW_OFFSET, XBOX_DATA_INIT_SIZE);

// Zero-fill BSS (uninitialized globals)
memset((void*)(XBOX_DATA_VA + XBOX_DATA_INIT_SIZE), 0,
       XBOX_DATA_SIZE - XBOX_DATA_INIT_SIZE);

// Copy XDK library data sections
for (int i = 0; i < NUM_EXTRA_SECTIONS; i++) {
    memcpy((void*)g_extra_sections[i].va,
           xbe_data + g_extra_sections[i].raw_offset,
           g_extra_sections[i].size);
}
```

The .text section is NOT copied -- the recompiled code is native Windows code in the compiled binary, not the original x86 instructions. Only data sections need to be at their original addresses.

### NV2A GPU Registers

The Xbox GPU (NV2A) has memory-mapped registers starting at `0xFD000000`. Some game code spin-waits on GPU status registers:

```asm
loop:
    mov eax, [0xFD400700]    ; read GPU status register
    test eax, 0x100
    jnz loop                 ; wait until bit clears
```

In JSRF-PC the generated code sends every load and store in the device registers' range to src/kernel/kernel_mmio.c (`RECOMP_MMIO_LO` to `RECOMP_MMIO_HI` in recomp_types.h), which hands it to the device that owns the address, as the NV2A's interrupt registers or the audio processor's. So a register that a device models reads what the hardware would show, and a wait on it ends as it does on the console. A range no device claims behaves as plain memory.

The toolkit first answered these reads, for Burnout 3, with a zero page mapped on demand, which only works for a title that never needs the hardware's answer: JSRF's music player, for one, takes a silent audio processor for a dirty disc.

### Heap Allocator

The runtime provides a bump allocator for Xbox heap allocations (MmAllocateContiguousMemory, etc.):

```c
#define XBOX_HEAP_BASE  0x00880000   // above stack
#define XBOX_HEAP_SIZE  (~55.5 MB)   // fills remaining 64 MB

static uint32_t heap_cursor = XBOX_HEAP_BASE;

uint32_t xbox_HeapAlloc(uint32_t size, uint32_t alignment) {
    heap_cursor = (heap_cursor + alignment - 1) & ~(alignment - 1);
    uint32_t result = heap_cursor;
    heap_cursor += size;
    if (heap_cursor >= XBOX_HEAP_BASE + XBOX_HEAP_SIZE)
        return 0;  // out of memory
    return result;
}
```

A bump allocator is sufficient because Xbox games rarely free memory -- they allocate during loading and hold everything for the level's duration.

## Kernel Shim

The Xbox kernel provides 366 possible exports. Games import a subset. Burnout 3 uses 147.

### Architecture

Each kernel function needs a **bridge** that:
1. Reads arguments from the simulated Xbox stack (g_esp)
2. Translates Xbox pointers to native pointers (adding g_xbox_mem_offset)
3. Calls the Win32 equivalent
4. Writes the return value to g_eax
5. Handles calling convention differences (Xbox kernel uses stdcall)

### Synthetic VA Scheme

Kernel thunk entries in the XBE contain ordinals (`0x80000000 | ordinal`). At initialization, the runtime replaces each with a synthetic VA:

```c
#define KERNEL_VA_BASE  0xFE000000

// For each imported ordinal:
MEM32(thunk_table_addr + slot * 4) = KERNEL_VA_BASE + slot * 4;
```

When `RECOMP_ICALL` encounters a VA in `[0xFE000000, 0xFE000600)`, it routes to `recomp_lookup_kernel()` which dispatches to the per-ordinal bridge function.

### Bridge Function Example

```c
// Ordinal 116: MmAllocateContiguousMemory
static void bridge_MmAllocateContiguousMemory(void) {
    // stdcall: args on stack, callee cleans
    uint32_t size = MEM32(g_esp + 4);     // arg 1: size
    // (arg 2: alignment - ignored for bump allocator)

    uint32_t result = xbox_HeapAlloc(size, 16);

    g_eax = result;  // return value in eax
    g_esp += 4;      // pop return address
    g_esp += 8;      // pop 2 args (stdcall)
}
```

### Kernel Function Categories

| Category | Count | Approach |
|----------|-------|----------|
| Memory (MmAlloc, NtAllocateVirtualMemory, ...) | 12 | Bump allocator |
| File I/O (NtCreateFile, NtReadFile, NtClose, ...) | 8 | Win32 CreateFile/ReadFile |
| Threading (PsCreateSystemThreadEx, KeWaitFor...) | 15 | Mostly stubbed (single-threaded) |
| Synchronization (RtlEnterCriticalSection, ...) | 10 | Win32 CriticalSection |
| String/RTL (RtlInitAnsiString, RtlCompare...) | 20 | Direct reimplementation |
| AV/Video (AvSetDisplayMode, ...) | 5 | Stubbed (using our own D3D) |
| Hardware (HalReadSMBus, HalReturnToFirmware, ...) | 8 | Stubbed |
| Network/Xbox Live (XNetStartup, ...) | 15 | Stubbed |
| Data exports (KeTickCount, HardwareInfo, ...) | 12 | Static data in kernel data area |
| Other | 42 | Case-by-case |

For Burnout 3, approximately 68 kernel functions are bridged to actual Win32 implementations, and 79 are stubbed (return success without doing anything).

### Data Exports

Some kernel ordinals are data exports, not functions. The thunk entry must point to actual readable memory:

```c
// Ordinal 156: KeTickCount - pointer to tick counter
#define KDATA_TICK_COUNT  (XBOX_KERNEL_DATA_BASE + 0x020)
MEM32(thunk_slot_156) = KDATA_TICK_COUNT;

// In the update loop:
MEM32(KDATA_TICK_COUNT) = GetTickCount();
```

The kernel data area is a 4 KB block at `0x00740000` that holds all data exports.

### Host clock

Use [host_clock.h](../../src/platform/host_clock.h) for elapsed time and
deadlines. Linux and SteamOS read `CLOCK_MONOTONIC` in nanoseconds. Windows
uses the performance counter (QPC) and its native frequency. The clock is
available in constructors and before the logger starts. The Linux signal
handler can read it without locking or allocating.

| Caller needs | Interface |
|---|---|
| Whole milliseconds, microseconds or nanoseconds | `host_clock_ms()`, `host_clock_us()`, `host_clock_ns()` truncate fractions using integer arithmetic. |
| Pacing, profiling or a shader budget | `host_clock_seconds()` and `host_clock_fractional_ms()` retain fractions. |
| An absolute deadline | `host_clock_time()` returns a normalized `timespec` on the host clock. Keep the deadline anchored when advancing it by a period. |
| Native counter or elapsed ticks | `host_clock_ticks()` and `host_clock_hz()` preserve the kernel counter interface. Subtract ticks before using `host_clock_scale()` for a duration. |

Display timestamps share the clock's OS origin with DRM on Linux and DWM
on Windows. The pad and scripted input each establish their own origin on
first use. The overrides keep their constructor origin. `host_info_seconds()`
starts at `host_info_start()`, while `host_info_us()` keeps the host origin.
The kernel still owns the guest timestamp counter's origin and rate.

Use `host_clock_delta(now, start)` for a duration between full-width
readings in the same units. A cross-thread reading just before its origin
counts as zero elapsed time. Keep the raw samples for deadline comparisons.
The presenter publishes its first swap reference before the measured
refresh period so the pacing thread can read them in the opposite order.

Keep UTC for calendar timestamps and save metadata. Realtime waits retain
their OS clock. Random graffiti uses elapsed milliseconds for loading and
keeps its existing random seed. The reverb cost uses elapsed nanoseconds.

## Shared hashes

The engine, port and JSRF-PC Tools use [platform/hash.h](../../src/platform/hash.h).
Start `fnv1a32` or `fnv1a64` with the matching offset basis. To continue over
another byte span, pass the previous result unchanged. Each skater trace
part starts fresh. The heap guard uses `fnv1a64_bytes` for both the exposed
edges of a block and the five-word diagnostic key. This entry point takes
a byte pointer directly and shares the loop with `fnv1a64` in the shader cache.
The prompt and playback loops keep their 32-bit indices and use
`fnv1a32_step` for each byte. The single-step and multiplicative helpers
are unsigned expressions that evaluate each argument once. This keeps
the operations in the original loops during compiler optimization.

The input order is part of the recording and shader cache formats.

| Caller | Input to the hash |
|---|---|
| Mission progress | `fnv1a32_le32` consumes four bytes per field, low byte first, including presence flags. Zero remains reserved for New Game progress. |
| Shader program | Hash each source separately, then hash the two 64-bit digests in vertex and fragment order. |
| Shader state | Hash the 32-bit layout, the 32-bit kind and then the payload. Both shader keys use the existing little-endian host representation. |
| Draw distance | `fnv1a32_step` mixes each whole word once. |
| Tools mission walk | Start with `1469598103934665603` XOR the mission number. For each 64-bit flag word, XOR the result of `fnv1a64_step` with the previous hash shifted right by 29. |

`hash_mul32` and `hash_mul64` return the wrapped product before the caller
selects table bits. `hash_mul_ptr` uses the 32-bit multiplier at pointer width.
The vertex cache keeps its own vector scramble and additive key combination.

## Graphics

JSRF links its own Direct3D 8, from the XDK, so it runs recompiled like the rest of the game's code: it builds NV2A commands in a push buffer in guest memory, as on the console. The runtime consumes that push buffer (src/kernel/nv2a_pb_exec.c, with the NV2A's interrupt registers modelled in src/kernel/nv2a_intr.c), and [src/nv2a_gl](../../src/nv2a_gl) draws it with OpenGL: the register combiners become GLSL fragment shaders, and the vertex programs GLSL vertex shaders ([technical/nv2a-shaders.md](../technical/nv2a-shaders.md)). src/d3d holds only the D3D8 types and the NV2A's texture swizzling.

## Input System

### Xbox Controller Mapping

[src/input](../../src/input/README.md) fills the Xbox controller's state from the host's pads, through SDL2's GameController API, on Linux and Windows.

## Game-Specific: Manual Function Overrides

Not all translated functions work correctly. The runtime supports **manual overrides** -- hand-written C functions that replace specific translated functions. The toolkit's Burnout 3 port chose them by address, in a switch in `recomp_lookup_manual()`, with about 33 overrides.

JSRF-PC does it by name instead. A file of `port/overrides/` defines the function under its generated name, or wraps it, calling the generated body by the same name with `_gen` on the end:

```c
// In port/overrides/, use the eight hex digits of the guest address.
OVERRIDE(XXXXXXXX)                // replaces the generated function
{
    ...
}

extern void sub_YYYYYYYY_gen(void);
OVERRIDE(YYYYYYYY)                // wraps it: the generated body runs inside
{
    ...
    sub_YYYYYYYY_gen();
    ...
}
```

Each definition has a row in `port/overrides/override_table.h`. The
`OVERRIDE` macro emits the public `void sub_XXXXXXXX(void)` and a private
body. When the body exits, `override_return` uses the row's byte count
to finish an unconsumed frame. A generated body can consume the frame
itself. Leave stack cleanup to the wrapper even on an early return.
See the [port reference](../../port/README.md) for scratch storage and
the stack probe.

The recompiler's `--exclude-manual port/overrides` (tools/recomp/manual_scan.py) reads those definitions and leaves the generated bodies out, or names them `_gen` for a wrap, so the game's calls reach the hand-written function. `recomp_lookup_manual()` is still in recomp_manual.c, and `RECOMP_ICALL` still asks it before the dispatch table, and the kernel after it for a callback, but it returns NULL for every address.

In JSRF-PC an override is the right place only when the game function's own logic is the cause ([project-rules.md](../project-rules.md), Where code goes 6). It reimplements that logic, and is named for what it does. It never stubs a function to get past a crash, and a trace while looking for a cause comes from `--trace-functions` (tools/recomp), not an override.

## Build System

JSRF-PC is built with CMake from `port/` ([building-on-linux.md](../building-on-linux.md), step 5), into one executable, `jsrf_recomp`, that links the generated code, the hand-written code in `port/`, and the runtime's libraries in `src/`: the kernel, the device models, the OpenGL renderer and input. The Windows build is cross-compiled on Linux with llvm-mingw (building-on-linux.md, Windows).

## Startup Sequence

port/main.c's `host_main()`, in order, once the Developer menu's switches are in the environment and the log's own thread has started (The log, below):

1. Load the XBE file from disk, keep it in memory for .rdata string fallback, and check it is the standalone US disc's `default.xbe`
2. Call `xbox_MemoryLayoutInit()` to map sections to Xbox VAs
3. Call `xbox_kernel_init()` to open the kernel log
4. Call `xbox_path_init()` to give the file layer the game's and the saves' folders
5. Call `xbox_kernel_bridge_init()` to wire synthetic VAs
6. Initialize g_esp to XBOX_STACK_TOP
7. Build the flat dispatch table, `recomp_dispatch_init()`
8. Start the audio processor's emulation, `mcpx_apu_init_standalone()` (src/apu), and route its register window to it, unless `JSRF_NO_APU` is set
9. Start the USB host controllers, `xbox_OhciInit()`, which answer the game's own pad driver
10. Call the generated entry point, `xbe_entry_point()`, on this thread, holding the guest lock
11. The game runs from there, on that thread and the threads it starts. The renderer (src/nv2a_gl) opens the window and its OpenGL context, with SDL2, when the game first draws into a surface

## The log

The launchers keep stdout and stderr in `last-run.log`. Start a record with
`recomp_log(RL_INFO, LOAD, " mission %08X\n", mission)`. The logger takes
the literal tag from `src/platform/log_tags.h` at compile time. Use
`recomp_log_i` for the traditional two-space indent and `recomp_log_text`
for a preformatted or untagged body. Continue a record with
`recomp_log_more`. A continuation adds no metadata and needs no shared
state to guess which line is open. A multiline dump is one record.
The heap guard can queue several records before releasing its lock and
marks each separately.

The header is `@I `, `@W ` or `@E ` for information, warning or error.
A tag in the header, as in `@E:HEAP `, leaves the body unchanged. The
caller chooses severity, including for failed opens on the disc versus
ordinary probes for saves and cache files. Once logging starts the same
headers apply in ring mode, direct mode and crash output after shutdown.
Standalone programs that never start logging retain plain stderr.
The kernel keeps the timestamp, severity and subsystem of its own
`xbox_kernel.log` through `recomp_log_to`. It shares the tag table.

### Periodic counters

The logger publishes its monotonic millisecond tick once per drain cycle.
Owners poll a `report_window` at their existing safe points. This keeps GL
calls on the renderer, audio state on the frame thread and the freeze watch
on its independent 20 ms loop. A blocked log write can delay a sample.
The next eligible tick takes one sample, with no burst of missed intervals.
Without a running logger the same window code can use the caller's clock.
Only the GPU's 32-bit fallback extends a wrapping millisecond count.
A backwards sample on a full-width clock cannot trigger an extra report.

| Interval | Samples |
|---|---|
| 1 s | Optional APU loop, gaps, ring and device pulls |
| 5 s | Guest lock and interrupt waits, timer lateness, draw distance and origin |
| 10 s | GPU walk and renderer, presenter, APU totals, traps and stops, CRI lock, logger |
| 60 s | Live and peak heap use by call, contiguous memory and stack use |

GPU and APU totals keep their early first report against uptime. Other
windows wait a full interval. The minute and logger retain fixed deadlines.
A forced renderer report at exit still captures a partial window. The
watchdog, per-event throttles, audio sample counts and profiler clocks
that measure work keep their own timing.

Use `RC_FIELDS` to register a group of named values with the reporter in
`src/platform/recomp_report.h`. It serializes them in the same piece as the
readable line, for example `@I{fence asleep=3 spun=2 us=950 max_us=500}   [NV2A] ...`.
Names carry units. Pace, renderer, audio and interrupt totals stay
cumulative. Only the periodic `audio` group advances the voice totals in
`logsum`. Lock and freeze snapshots use `lock_audio` and `frozen_audio`.
Heap values are gauges and peaks. Queue, fence, timer, draw
and audio diagnostic windows reset on their owning thread. For a shared
interval counter use `RC_TAKE` once and reuse the result for the fields and
the text. The reporter retains no pointers. A sample that cannot fit the
2048-byte combined header and format buffer falls back to its readable
format. The normal piece-size rules still apply to formatted output.

### Delivery

A thread formats its text and copies each numbered piece into its own
256 KiB ring without waiting for file I/O. A piece that takes the ring
from below 128 KiB to that mark or higher signals the logger after the
thread publishes the piece. The header and padding count toward the mark.
Further pieces above the mark send no signal. Draining below it lets the
next crossing wake the logger again.

An auto-reset event on Windows and a nonblocking `eventfd` on Linux keep
the signal pending even if the logger is busy. One wake covers all rings.
The 5 ms timeout drains quiet rings and also works if event creation
fails. The logger merges pieces in sequence order and batches writes by
file. On Windows, `_write` converts LF to CR LF. The logger waits up to
50 ms for a missing sequence number because the game can suspend a thread
partway through a piece.

A piece that won't fit is dropped. The next ordinary drain reports each
affected destination separately in `last-run.log`. For example, if one
thread loses two pieces for `last-run.log` and three for `xbox_kernel.log`,
the two warnings name their respective files and the ten-second summary
counts five drops. The counts refer to pieces, which can be fragments of
a line. The logger checks the final counts before recycling an exited
thread's empty ring.

What other code writes to stderr itself (SDL, the drivers) goes straight to
the file, between the logger's writes.

The log is written at once, as before:

- before `recomp_log_start()`, which `host_main()` calls once the Developer
  menu's switches are in place, and in a program that never calls it (the
  command-line checks, the tests);
- after `recomp_log_end()`, which writes out what the rings hold and is
  called where the process ends: the crash handlers (the POSIX signal
  handler and Windows' crash filter), SIGTERM's, the game's exit (an
  `atexit` handler), File > Restart before it starts the game again, and
  the engine's `_exit()`, `abort()` and `ExitProcess()` calls. From a crash
  it uses only `write()`, the clock and a short sleep, and a thread that
  logs while it runs waits for it, so each thread's lines keep their order.
  A run killed outright (SIGKILL, or Windows' TerminateProcess) can lose
  anything still buffered.
- with `RECOMP_LOG_DIRECT` (a Developer > Logging row): each line written
  by the thread that logs it, the old way, timed, to compare the two on one
  build.

Developer > Log to file waits for the log (`recomp_log_sync()`) before it
swaps the log for the null device, and before it swaps it back.

Every ten seconds the logger's own `[LOG]` line says what the log cost: the
lines and kilobytes, from how many threads, the longest a thread spent on a
piece (including any wake signal), the pieces dropped, and the logger's
longest write. Compare the producer time with the write time to distinguish
the cost of queuing pieces from file I/O.

`RECOMP_LOG_FIRST(n, ...)` logs at most n lines from its place in the code,
and `RECOMP_LOG_EVERY(ms, ...)` at most one each ms milliseconds, the next
after some were held back led by a line saying how many. Use these limits
at sites that emit complete lines. Plain `recomp_log()` stays unlimited.
For example, `nv2a_pb_exec.c` prints a GPU address, eight individual words
and a newline in separate calls. Limiting each site independently could
omit words or join unrelated lines. To limit such a dump, gate the whole
group before printing its first fragment.

The kernel's log limits every place in the code that writes to it, without
being asked: an ERROR, WARN or INFO line from one place (its format string)
is written at most ten times in a second of the clock, and the rest are held
back and counted. A line from a thread that read the clock just before its
second turned, and comes after another thread's line in the next second,
counts in that next second: a place's second never goes back. The place's next line is led by one saying how many were
held; every ten seconds, just before its `[LOG]` line, the logger asks for
what a place that has gone quiet held (`recomp_log_on_report()`), and the
process's end says the rest. A guest loop around a call that fails can log
thousands of lines a second from one place, more than a thread's ring holds:
in two of b3's Ally X plays, a suspend the game tried again each time it
failed logged about 8,900 lines in under a second, and 6,134 were dropped.
DEBUG and TRACE
lines aren't limited, as they are written only when `XBOX_LOG_LEVEL` asks
for them.
