# xbox_kernel — the Xbox kernel

> **From the xboxrecomp toolkit,** by Ned Heller (sp00nznet), written for
> the toolkit's own work, much of it on Burnout 3: Takedown, on Windows with
> Direct3D 11. JSRF-PC keeps it for how the kernel works. Where it differs
> from how JSRF-PC is built or changed,
> [building-on-linux.md](../../docs/building-on-linux.md) and
> [project-rules.md](../../docs/project-rules.md) are right, and this doc is
> out of date there: say so. The generated code is never edited, and a bug
> is fixed where it starts, not stubbed out or guarded around.

Does on the host what the console's kernel does for the game, for each of
the kernel's exports the game imports: memory, files, threads,
synchronisation, timers, interrupts and DPCs, crypto, and the hardware
abstraction layer. The game reaches each through its kernel thunk table,
which `kernel_bridge.c` routes to the export's `bridge_*` function, in the
file of its subsystem. This
library also takes the game's loads and stores to the devices' registers
(`kernel_mmio.c`), and runs the NV2A's interrupts and its pushbuffer.

It is written against the Win32 API. On Windows that is Windows itself; on
Linux, src/platform's `win32_compat.c` gives the same calls on POSIX.

## Files

| File | Purpose |
|------|---------|
| `kernel.h` | The public header: types, constants and prototypes |
| [`kernel_guest.h`](kernel_guest.h) | Checked 32-bit guest records and [processor and thread fields](../../docs/technical/memory-layout.md#guest-kernel-records-and-thread-information) |
| `kernel_bridge.c` | The bridge: the game's thunk table routed to each ordinal's `bridge_*` function, the kernel data exports, the crypto exports' bridges, the devices' periodic work, and indirect calls resolved |
| `kernel_bridge.h` | What the kernel files share: the guest's registers as a bridge sees them, then a block for each file, its bridges among them |
| `kernel_sched.c` | The guest lock, its hand-overs and reports, the guest's critical sections, the wait log, what each guest thread is doing, and the freeze watch |
| `kernel_handle.c` | The guest's handles, and the check a bridge makes before it writes through a pointer the title chose |
| `kernel_init.c` | The kernel layer's start and end (`xbox_kernel_init`, `xbox_kernel_shutdown`), and its log (`xbox_log`) |
| `xbox_memory_layout.h`, `.c` | The guest's address space: the XBE's sections at their addresses, RAM's mirrors, the stack, and the guest's registers. The memory it maps is its own: the files split from it (`xbox_contig.c`, `nv2a_device.c`, `recomp_abi.c`) reach it through the header's calls (`xbox_GetMemoryOffset` and the rest) |
| `xbox_contig.c` | The allocator over the contiguous window |
| `nv2a_device.c`, `.h` | The NV2A's side of the address space: the kick, the register queue, the fence and counter mirrors, and the acknowledgement thread, which the header starts and stops |
| `recomp_abi.c` | The recompiled code's ABI check, and the native half of the guest's setjmp and longjmp |
| `xbox_heap.c` | The guest heap behind the kernel's memory calls |
| `xbox_runtime.c` | Guarded worker stacks, private thread data and launch data outside the game heap |
| `kernel_memory.c` | Pool, system and contiguous memory bridges and memory statistics |
| `xbox_virtual.c` | Guest virtual reservations, page state, protection and queries |
| `kernel_file.c` | File I/O: NtCreateFile, NtReadFile, and the rest |
| `kernel_path.c` | The Xbox's device paths (`\Device\CdRom0\`, `D:\`, `T:\` ...) as host paths |
| `kernel_apc.c` | The file requests' APCs, delivered at the thread's next alertable wait |
| `kernel_io.c` | The I/O manager: devices and IRPs |
| `kernel_thread.c` | Threads: priorities, suspend and resume, KeDelayExecutionThread |
| `kernel_float.c` | The Xbox's float modes, MXCSR 0x1F80, on every thread that runs the game's code, set where it takes the guest lock, and their `[SSE]` lines |
| `kernel_sync.c` | Synchronisation: events, semaphores, mutexes |
| `kernel_timer.c` | Timers, and the timer thread: KeTickCount, the timers and DPCs that are due, and the devices' periodic work |
| `kernel_interrupt.c` | Interrupt objects, and the DPC queue |
| `kernel_rtl.c` | The runtime library: critical sections, counted strings, time fields |
| `kernel_hal.c` | The hardware abstraction layer: IRQLs, performance counters, system time, PCI |
| `kernel_crypto.c` | Crypto: SHA-1, RC4, HMAC |
| `kernel_ob.c` | The object manager: reference counts, lookup by name |
| `kernel_xbox.c` | EEPROM settings and network PHY. [kernel_settings](../../tests/kernel_settings/test_main.c) checks the raw video and audio replies through the guest bridge. |
| `kernel_mmio.c` | The devices' registers: each guest load and store in their range, sent to the device that owns it by address |
| `nv2a_intr.c` | The NV2A register table, display vertical blank and GPU software methods |
| `nv2a_pb_scan.c`, `nv2a_pb_exec.c`, `.h` | The game's NV2A pushbuffer: a read-only survey of it, and the part of it that decides the surface drawn into and clears it, which hands each method to the two below. Its header has the methods and the report for the survey, and where a DMA offset lands (`nv2a_dma_resolve`) |
| `nv2a_pb_raster.c`, `.h` | The pushbuffer's software rasteriser, and the state it keeps from the methods |
| `nv2a_pb_fence.c`, `.h` | The GPU's semaphores, and the fences the title waits on |
| `icall_feedback.c`, `recomp_icall_feedback.h` | The indirect-call targets the game reaches, kept for the next run of the pipeline |
| `recomp_trace.c` | Function tracing, for the recompiler's `--trace-functions` (a diagnosis only: project-rules.md, Never do) |
| `guest_callers.c`, `.h` | The guest's callers, read from its stack: what the crash report, the checks, the heap's and the locks' reports name |

## Memory Layout

The Xbox has 64 MB of unified RAM. `xbox_MemoryLayoutInit` maps it at the
guest's own addresses, with each section of the XBE at the address its
header gives, using `CreateFileMapping` + `MapViewOfFileEx`.

### Why CreateFileMapping?

The Xbox has **mirror regions** — the same physical memory appears at multiple virtual addresses (26-bit address bus wrapping). `CreateFileMapping` gives us true aliases where writes through one address are instantly visible at all mirrors. `VirtualAlloc` would give separate copies. On Linux, `win32_compat.c` backs the mapping with `memfd_create`.

We create 28 mirror views covering 1.75 GB of address space:

```c
// The core mapping
HANDLE h = CreateFileMapping(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 64*1024*1024, NULL);

// Primary view at Xbox base (0x10000000 on host)
MapViewOfFileEx(h, FILE_MAP_ALL_ACCESS, 0, 0, XBOX_TOTAL_RAM, target_base);

// Mirror views every 64 MB
for (int i = 1; i < 28; i++)
    MapViewOfFileEx(h, FILE_MAP_ALL_ACCESS, 0, 0, XBOX_TOTAL_RAM, target_base + i * 64MB);
```

### Contiguous memory

JSRF uses a separate 64 MiB window starting at guest `0x80000000`. D3D
and the APU both depend on that mapping. Startup fails if it is missing.
The initial kernel header at `0x80010000` is temporary data in this view.
The game can allocate those pages during startup.

`xbox_contig.c` tracks live ranges by physical offset under the heap lock.
Both allocation calls use 4 KiB pages. The extended call checks the
inclusive low and high offsets and alignment, including fixed requests.
Allocation prefers the smallest fitting gap before growing upward.
The top 128 KiB stays available for GPU instance memory. A larger claim
can extend into unused pages only.

Guest protection flags are tracked per page. JSRF's write-combined buffers
remain writable on the host. Cache attributes are reported to the guest
without changing the host cache policy. Reuse restores write access before
zeroing the entire allocation, then applies the requested protection.
Only a live block's base can release it. The renderer reads an atomic
serial per page and a high-water mark that survives releases.

`tests/contiguous_memory` checks startup placements, bounds, protection,
reuse, GPU claims and concurrent allocation through the production code.

### Worker stack diagnostics

Worker stack guards also bound the guest caller scan. A lock contention
report can request 256 words even when the worker has just started and
its stack pointer is only a few words below the next guard. The scan
keeps callers through the last readable word and stops at the boundary.

### Memory statistics

`MmQueryStatistics` reports guest pages. Available pages are the pages
in the game heap inside RAM without a live physical commitment. Reserved
virtual bytes include committed bytes. A committed inaccessible page still
counts until decommit or release. Extra mapped space and the contiguous
window do not increase physical RAM. The pool includes device objects and
counts shared pages once. Stack pages cover the fixed stack region, live
worker stacks and kernel stacks. The image figure covers the loaded
section span. There is no separate guest page cache. With `RECOMP_MMTRACE`
the minute report includes these figures for comparison across JSRF plays.

With that switch on, the ordinary RAM mirrors start inaccessible. The
first data access restores the existing view and records the fault address
and instruction pointer for the minute report. File I/O counts as a
potential access even on a short read and has a zero instruction pointer.
Probing leaves the tiled aperture alone. The default mapping stays eager.
An unused mirror at one report may still be accessed later in the run.

### Physical addresses and write watches

`platform/xbox_physical.h` keeps the window tag in guest physical addresses.
The APU uses bit 31 and a 26-bit offset. NV2A also receives offsets with
the tag removed. Its DMA path still checks the high-water mark and the
loaded image. The renderer uses that path unless its heap override applies.

`xbox_watch.h` lets a caller watch writable pages in one live contiguous
allocation. A page accepts one owner. Arm before reading, fall back to
hashing on failure and keep hashing RAM because it has writable aliases.
Guest protection queries keep reporting the original flags. The first
write to each page notifies its owner before restoring write access.
Protection changes and release invalidate the affected pages. Unwatch
before reusing or dropping the owner, even after a release.

Direct stores, including APU frame updates and GPU clears, can fault on
any writer thread. The handler runs independently of the heap guard.
Callbacks may only update lock-free host state. A notification marks data
stale and gives no guarantee that a writer has finished. File reads open
the destination before entering the OS and prevent rearming until return.
`tests/mm_protect` exercises both paths. Renderer caching is unchanged.

### Global State

```c
// Defined in xbox_memory_layout.c, used everywhere
extern ptrdiff_t g_xbox_mem_offset;  // Add to Xbox VA → get native pointer

// Simulated x86 registers (the register model)
extern uint32_t g_eax, g_ecx, g_edx, g_esp;  // Volatile
extern uint32_t g_ebx, g_esi, g_edi;          // Callee-saved
extern uint32_t g_seh_ebp;                     // SEH frame pointer
```

### API

```c
// Initialize — call FIRST before anything else
BOOL xbox_MemoryLayoutInit(const void *xbe_data, size_t xbe_size);
void xbox_MemoryLayoutShutdown(void);

// Query
void     *xbox_GetMemoryBase(void);    // Native pointer to Xbox VA 0
ptrdiff_t xbox_GetMemoryOffset(void);  // g_xbox_mem_offset value
BOOL      xbox_IsXboxAddress(uintptr_t address);
HANDLE    xbox_GetMappingHandle(void); // For creating additional mirror views

// The guest heap (xbox_heap.c)
uint32_t xbox_HeapAlloc(uint32_t size, uint32_t alignment, XboxHeapCall call);
void     xbox_HeapFree(uint32_t xbox_va, XboxHeapCall call);
```

### Virtual memory and pool blocks

The guest heap tracks non-overlapping ranges through the end of the primary
mapping. A virtual reservation owns whole 4 KiB pages, including the last
page of a short request. A fixed address must fit in a free range. A request
that cannot fit fails in full. The same best-fit allocator supplies pool
blocks in 16-byte units, or whole pages above 4,080 bytes. The host table
keeps their size and owner outside guest memory. A release must name the
exact base and the correct allocator.

`xbox_virtual.c` records protection per page under the heap lock. Reserve
and decommit deny access in the primary view. Commit zeroes newly accessible
pages and preserves already committed pages. Guest queries stop at a change
in reservation, state or protection. A release restores host write access
before returning the range to the guard or pool. Mirrored views have their
own host protections. The heap's virtual byte count includes reservations.

`tests/virtual_memory` checks the guest calls and host permissions with the
heap guard both off and on. `tests/thread_start_memory` exercises the first
380-byte allocation after the workers start.

### Device register dispatch

[`kernel_mmio.c`](kernel_mmio.c) first offers accesses to the NV2A
register table. The port routes the [APU](../apu/README.md) and the
two [USB controllers](../usb/ohci.h) through the MCPX hooks. A handled
write ends there. Only unclaimed writes reach the plain mapping.
[`mmio_word.h`](../platform/mmio_word.h) splits APU and USB accesses at
word boundaries and supplies each handler with the data and lane mask.

### NV2A registers and pushbuffer ordering

[`nv2a_intr.c`](nv2a_intr.c) describes the modeled words in one table.
Byte and word stores affect only their lanes, including when a store crosses
a register boundary. Unmodeled words retain ordinary storage. Each interrupt
status clears the bits written as ones. Reading `PMC_INTR_0` combines the
enabled sources. Only the device publishes the PGRAPH trap and DMA_GET.

D3D submits work by writing DMA_PUT. The worker acquires one PUT per turn.
Both PFIFO status words derive LOW_MARK from the low 28 bits of GET and PUT
at the read, including before the first kick. The guest can update other
bits of those words. The worker never polls them.

In queued mode the walk publishes GET with a full barrier **before reading
each command header**. GET stays at a call while the walk is in its
subroutine. On completion the worker publishes the submitted PUT as GET.
D3D patches a reserved NOP to NOP(5), requests a `PFB_WBC` flush, then
checks GET to decide whether to sleep. The flush completes on the writing
thread with a full barrier. Together, the barriers prevent D3D from seeing
an old GET while the walk sees an unpatched NOP and misses the wake-up.

With `RECOMP_NV2A_QUEUE=0`, a separate pending bit clears between walks
and the worker mirrors PUT to GET before executing. With no executor or
scan, GET also mirrors PUT. The [queue test](../../tests/nv2a_queue/test_main.c)
protects the flush and FIFO status pages against worker access in both modes.
The [interrupt test](../../tests/vblank_ack/test_main.c) exercises status,
enable, trap and interrupt delivery through the same MMIO entry points.

## Kernel Thunk Table

The [export table](../../tools/xbe_parser/kernel_exports.inc) defines the
guest ABI and the runtime policy for each export. Edit it once. The C
preprocessor expands it into switches in `kernel_routes.h` and
`kernel_exports.h`. The XBE parser reads the same file to build
`KERNEL_EXPORTS` when imported. The whole parser directory travels with
the first-start kit. The audit and remap tools use that parser metadata.

* `KERNEL_FUNCTION` records the ordinal, name, convention, argument bytes,
  route, policy flags and zero-based timeout argument index (−1 if absent).
  Use `BRIDGE` only when `bridge_<name>` handles guest addresses, allocations
  and handles correctly. `STUB` returns zero and still cleans the guest stack.
* `K_BLOCK` gives up the guest lock around the bridge. `K_LOG_WAIT`,
  `K_LOG_SIGNAL` and `K_LEAF` control wait logging and caller lookup.
  `K_STALL_ONLY` counts a wait whose bridge handles the lock itself.
  `K_SPIN` excludes critical-section churn from stall duration.
* `KERNEL_DATA` records the ordinal, name and storage offset. Of 34 data
  exports, 24 have guest storage. A −1 marks an unsupported object. The
  existing fallback cannot provide a readable object for those ten slots.

`xbox_kernel_bridge_init` reads the XBE thunk table, applies the title's
ordinal remap, and resolves backed data before caching function routes.
Both the main run and extra function slots use `resolve_function_slot`.
Dispatch consumes the four-byte return address separately. For stdcall
the callee pops all argument bytes. Fastcall sizes include up to two
register arguments in ECX and EDX, so only the remainder is popped.
Cdecl has zero callee cleanup. An unknown ordinal also pops zero and
triggers the missing-size warning.

[The pinned nxdk definition](../../tools/kernel_audit/xboxkrnl.exe.def)
is the independent ABI reference for [tool tests](../../tools/kernel_audit/test_bridge_ordinals.py).
The [engine test](../../tests/kernel_exports/) compares compiled routes,
cleanup, storage and policy against the parser across the directory.
See [kernel replacement](../../docs/technical/kernel-replacement.md) for
the thunk mechanism.

### Initialization

```c
xbox_kernel_init();         // Open the kernel log
xbox_kernel_bridge_init();  // Route the game's thunk table to the bridge, set up kernel data area
```

### Kernel Data Exports

Some kernel ordinals are data exports (not functions). They are kept in a
kernel data area at `XBOX_KERNEL_DATA_BASE` (0x00740000), each at its
`KDATA_*` offset in xbox_memory_layout.h, and `kernel_data_va_for_ordinal`
in `kernel_routes.h` gives each backed ordinal's address.

## File I/O

Xbox file I/O uses NT-style APIs (NtCreateFile, NtReadFile). `kernel_path.c` translates the Xbox's paths to the host's:

```
Xbox Path          → Host Path
───────────────────────────────────────
\Device\CdRom0\    → <game_dir>/
D:\                → <game_dir>/
T:\                → <save_dir>/TitleData/
U:\                → <save_dir>/UserData/
Z:\                → <save_dir>/Cache/
```

A title's saves, `E:\UDATA` and `E:\TDATA`, go to the user folder when
there is one: the folder `JSRF_USER_DIR` gives (the launchers' data
folder's `saves`), or, after `xbox_path_init`, the one `xbox_path_set_user_dir` gives,
made if need be. A run that must not touch the player's saves gives its
own: one started at a mission (`port/missions.c`) gives `mission-saves` in
the save folder. Without a user folder, they stay among the game's files,
as `E:\` is the game folder.

## Guest interrupt objects

`KeInitializeDpc` clears the 28-byte Xbox KDPC. The next four bytes can
belong to a different driver object. `KeInitializeInterrupt` clears the
112-byte KINTERRUPT and stores the vector, routine, context, Irql, Mode and
ShareVector. The host connection table still controls delivery.

[Layout checks](../../tools/kernel_audit/test_guest_layouts.py) cover the
guest sizes, offsets and field widths. [usb_interrupt](../../tests/usb_interrupt/test_main.c)
calls both production initializers on prefilled memory and checks the
complete records and the following four bytes.

## Threading

Xbox threads use `PsCreateSystemThreadEx` with NT-style parameters. We create Win32 threads with a wrapper that sets up the register context:

```c
// The kernel bridge's bridge_PsCreateSystemThreadEx creates a thread that:
// 1. Looks up the start routine via recomp_lookup()
// 2. Sets up ESP for the new thread
// 3. Calls the recompiled function
NTSTATUS PsCreateSystemThreadEx(
    PHANDLE ThreadHandle,
    ULONG   ThreadExtraSize,
    ULONG   KernelStackSize,
    ULONG   TlsDataSize,
    PULONG  ThreadId,
    PVOID   StartContext1,
    PVOID   StartContext2,
    BOOLEAN CreateSuspended,
    BOOLEAN DebuggerThread,
    PVOID   StartRoutine        // Xbox VA → resolved via recomp_lookup()
);
```

The creator allocates the thread information block (TIB) before starting
the host thread. `PsCreateSystemThreadEx` allocates each worker's stack
and then its TIB while it still holds the guest lock. `kernel_timer_start`
and `xbox_OhciInit` also allocate their threads' TIBs before launch.

The runtime region starts at the next 64 KiB boundary at or above the end
of all loaded sections and fits below the main TLS data at `0x00700000`.
Virtual allocations on the game heap retain their 4 KiB base alignment.
Eight 512 KiB worker stacks each have an inaccessible 4 KiB page below
them in the primary mapping. Ten 8 KiB slots hold private thread state
for the workers, timer and USB controller. The last 8 KiB hold launch data.
The timer and USB interrupt stacks still use their existing slices.

A worker releases both slots on return or explicit termination. A failed
spawn returns its slots and reports insufficient resources. The heap no
longer counts this storage in its runtime totals. Sharing the heap once
let the order of stack and TIB allocations move guest objects by a page
(known bug 101). `tests/thread_start_memory` compares both worker start
orders and checks that the first game allocation stays at the heap base.

A thread that suspends itself (NtSuspendThread) stops at once and gives the
guest lock up. A suspend aimed at another thread is counted, and that thread
stops only at its next checkpoint, on entry to a recompiled function, with the
guest lock given up and none of the runtime's own locks held
(`kernel_thread.c`). Linux has always done that; Windows has since known bug
49, where Windows' own `SuspendThread` stopped CRI's spinner thread inside the
guest heap's lock as it started, and the game hung before the Sega logo.
On Linux, `RECOMP_SUSPEND_REAL=1` makes a suspend of another thread stop it
where it is, by a signal. Windows has no such switch.

A thread starts on the console with MXCSR at 0x1F80: rounding to nearest,
nothing flushed to zero, every exception masked. On the host it starts with
whatever the thread that made it, or a library loaded on it, left there. So
every thread that runs the game's code gets the Xbox's modes where it takes
the guest lock (`kernel_float.c`, called first in `xbox_guest_lock_acquire`).
Its first take says in the log what it found:

```
[SSE] thread 1003 enters the game's code: MXCSR 0x1FA0, the Xbox's modes
```

A later take costs one read of the register, and if host code changed the
modes in between, it puts them back and says so. Only the modes are
compared: bits 0 to 5 are flags that any inexact operation sets, so 0x1FA0
is the Xbox's modes too.

## Synchronization

Full implementations of:

| Xbox API | Win32 Implementation |
|----------|---------------------|
| NtCreateEvent | CreateEvent |
| NtSetEvent / KeSetEvent | SetEvent |
| NtWaitForSingleObject | WaitForSingleObject |
| NtWaitForMultipleObjectsEx | WaitForMultipleObjects |
| NtCreateSemaphore | CreateSemaphore |
| NtReleaseSemaphore | ReleaseSemaphore |
| RtlInitializeCriticalSection | InitializeCriticalSection |
| RtlEnterCriticalSection | EnterCriticalSection |
| RtlLeaveCriticalSection | LeaveCriticalSection |

### What the log says about them

Always on: a `[KERNEL] first call of ordinal N` line for each ordinal's first
call, at most one an ordinal the title imports, with the slot, the guest
caller and the seconds since the start, so every log says which kernel calls
the game made (by number; the names come with one table of the exports).

Under Developer > Logging's `RECOMP_LOCK_WATCH`, the `[LOCK]` report every
5 s, headed with the seconds since the start, gives each thread's takes of
the guest lock, held and queued, the hand-overs, and the figures b3's rows
are held to:

- **queued while nobody held it:** the time from the lock's release to the
  take of a thread that was already queueing then, the wake's cost;
- **changes of hands by priority:** the last holder's priority to the
  taker's, with a count for each pair;
- **interrupts:** the display's and the APU's raises since the last report,
  how many waited over 1 ms for the lock before their routine could run,
  and the longest wait (`kernel_interrupt.c`, `nv2a_intr.c`);
- **since the start:** the display's and the APU's interrupts raised and
  claimed, the APU's taken on a spinning thread, and the DPCs queued and run;
- **DPCs and the timer thread:** the longest wait of a DPC from queued to
  run; the timer thread's passes, the longest gap between two, and the
  latest a timer and the vblank fired after their due tick, in milliseconds
  on the tick's own clock (`kernel_timer.c`, `nv2a_intr.c`);
- **the timing work-arounds:** the critical section's releases that slept
  20 us for a waiter, and on Linux the polling wait's 1 ms laps
  (`src/platform/win32_compat.c`).

Always on, once a minute from the report thread, three `[MEM]` lines: the
heap's bytes by call (the pool, virtual memory, system memory and the rest),
each live now and at its peak, with its live blocks (`xbox_heap.c`); the
contiguous window's live bytes, peak, blocks and how far into the window
anything has gone (`xbox_contig.c`); and each guest thread's deepest
stack at a kernel call, of its stack's size: the main thread's 8 MB, a
spawned thread's own, or the 256 KB worker slice the kernel timer thread
(for its life) and the OHCI controller's thread (for each interrupt) run the
game's code on, which each says with `xbox_thread_on_worker_stack`. The
crash report's "thread stack top" names the slice too, and is 0 only for
the main thread and the host's own threads. The figures are read without a
lock, a moment apart at worst, so the report thread never waits on a thread
that has stopped.

Under Developer > Logging's `RECOMP_MMTRACE`, a `[MMTRACE]` line for each
block the heap or the contiguous window hands out or takes back: the
seconds since the start, the call, the size and alignment, the address, and
the guest return address of the kernel call that asked.

Always on, in the pushbuffer's ten-second report (`nv2a_pb_exec.c`), beside
D3D's short waits for a fence: its long waits, for a point 32 KB or more of
the push buffer ahead of the walk, which the game's own code sleeps out
until the walk raises NOP(5) there. The line gives how many, how long in all
and the longest, how far ahead each point was, and how long before the wait
ended the walk had written the number it waited for. Then how often the
title read PFIFO's CACHE1_STATUS, counted in `kernel_mmio.c`.

## NTSTATUS Codes

```c
#define STATUS_SUCCESS                0x00000000
#define STATUS_TIMEOUT                0x00000102
#define STATUS_PENDING                0x00000103
#define STATUS_NO_MEMORY              0xC0000017
#define STATUS_ACCESS_DENIED          0xC0000022
#define STATUS_OBJECT_NAME_NOT_FOUND  0xC0000034
#define STATUS_OBJECT_NAME_COLLISION  0xC0000035
// ... full list in kernel.h

#define NT_SUCCESS(Status) ((NTSTATUS)(Status) >= 0)
```

## Calling Conventions

| Convention | Used By | Example |
|-----------|---------|---------|
| `__stdcall` | Most kernel functions | `xbox_NtCreateFile(...)` |
| `__fastcall` | Kf* and ObfDereference | `xbox_KfRaiseIrql(NewIrql)` |
