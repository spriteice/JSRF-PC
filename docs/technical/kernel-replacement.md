# Xbox Kernel Replacement

> **From the xboxrecomp toolkit,** by Ned Heller (sp00nznet), written for
> the toolkit's own work, much of it on Burnout 3: Takedown, on Windows with
> Direct3D 11. JSRF-PC keeps it for how the pipeline and runtime work. Where
> it differs from how JSRF-PC is built or changed,
> [building-on-linux.md](../building-on-linux.md) and
> [project-rules.md](../project-rules.md) are right, and this doc is out
> of date there: say so. The generated code is never edited, and a bug is
> fixed where it starts, not stubbed out or guarded around.

Mapping 147 Xbox kernel imports to Windows equivalents for recompiled game code.

## How Xbox Kernel Imports Work

The Xbox kernel exposes functions through ordinal-based imports. Unlike Windows DLLs which export by name, the Xbox kernel export table uses only ordinal numbers. The game's XBE file contains a kernel thunk table -- an array of entries where each entry stores `0x80000000 | ordinal`:

```
Thunk table at VA 0x0036B7C0:
  [0] = 0x80000001  → ordinal 1  (AvGetSavedDataAddress)
  [1] = 0x80000002  → ordinal 2  (AvSendTVEncoderOption)
  [2] = 0x80000003  → ordinal 3  (AvSetDisplayMode)
  ...
  [146] = 0x80000168 → ordinal 360 (HalInitiateShutdown)
```

On real Xbox hardware, the kernel loader replaces each ordinal entry with the actual function pointer before the game runs. In our recompilation, we perform this replacement ourselves during initialization.

## Synthetic VA Scheme

Each kernel thunk slot gets a synthetic virtual address in the 0xFE000000 range:

```c
#define KERNEL_VA_BASE  0xFE000000u

// Slot i gets VA: 0xFE000000 + i*4
// Slot 0: 0xFE000000
// Slot 1: 0xFE000004
// Slot 2: 0xFE000008
// ...
```

During initialization, the ordinal entries in Xbox memory are replaced with these synthetic VAs:

```c
void xbox_kernel_bridge_init(void) {
    for (int i = 0; i < XBOX_KERNEL_THUNK_TABLE_SIZE; i++) {
        uint32_t thunk_va = XBOX_THUNK_TABLE_VA + i * 4;
        uint32_t entry = BRIDGE_MEM32(thunk_va);

        if (entry & 0x80000000) {
            uint32_t ordinal = entry & 0x7FFFFFFF;
            g_slot_ordinals[i] = ordinal;

            uint32_t data_va = kernel_data_va_for_ordinal(ordinal);
            if (data_va) {
                // DATA export: write the VA of the data, not a function pointer
                BRIDGE_MEM32(thunk_va) = data_va;
            } else {
                // FUNCTION export: write synthetic VA
                BRIDGE_MEM32(thunk_va) = KERNEL_VA_BASE + i * 4;
            }
        }
    }
}
```

When recompiled code does `call [0x0036B7C0]`, it reads the synthetic VA (e.g., 0xFE000000) and triggers RECOMP_ICALL. The kernel lookup recognizes the 0xFE000000 range and dispatches to the appropriate bridge function.

## Data vs Function Exports

Some kernel ordinals export data, not functions. For example:

| Ordinal | Export | Type |
|---------|--------|------|
| 16 | ExEventObjectType | Data (type object) |
| 156 | KeTickCount | Data (counter) |
| 322 | XboxHardwareInfo | Data (hardware info struct) |
| 324 | XboxKrnlVersion | Data (version struct) |

The game reads these thunk entries and **dereferences** the result to access the data:

```asm
mov eax, [0x0036B800]    ; read thunk entry for KeTickCount
mov ecx, [eax]           ; dereference to get the tick count value
```

For data exports, the thunk entry must point to actual readable memory containing the expected structure. A "kernel data area" is allocated at 0x00740000 with the necessary structures:

```c
// XboxHardwareInfo at kernel data area
BRIDGE_MEM32(XBOX_KERNEL_DATA_BASE + KDATA_HARDWARE_INFO + 0) = 0;     // Retail
BRIDGE_MEM8(XBOX_KERNEL_DATA_BASE + KDATA_HARDWARE_INFO + 4)  = 0xA1;  // NV2A rev A1
BRIDGE_MEM8(XBOX_KERNEL_DATA_BASE + KDATA_HARDWARE_INFO + 5)  = 0xB1;  // MCPX rev B1

// XboxKrnlVersion
BRIDGE_MEM16(XBOX_KERNEL_DATA_BASE + KDATA_KRNL_VERSION + 0) = 1;     // Major
BRIDGE_MEM16(XBOX_KERNEL_DATA_BASE + KDATA_KRNL_VERSION + 2) = 0;     // Minor
BRIDGE_MEM16(XBOX_KERNEL_DATA_BASE + KDATA_KRNL_VERSION + 4) = 5849;  // Build (XDK version)

// KeTickCount - updated every ~1ms by a background thread
BRIDGE_MEM32(XBOX_KERNEL_DATA_BASE + KDATA_TICK_COUNT) = GetTickCount();
```

## Per-Ordinal Bridge Functions

The [shared export table](../../tools/xbe_parser/kernel_exports.inc) selects
bridges and specifies the guest calling convention. A bridge reads guest
arguments, translates addresses and returns results in guest registers.
The [kernel guide](../../src/kernel/README.md#kernel-thunk-table) describes
the cleanup rules for implemented and stubbed calls.

### Stack Argument Access

After the ICALL dispatcher pops the dummy return address (`g_esp += 4`), arguments are at:

```c
#define STACK_ARG(n) ((uint32_t)BRIDGE_MEM32(g_esp + (n) * 4))
```

### Address Translation

Xbox pointers (32-bit VAs in Xbox memory) must be translated to native pointers:

```c
#define XBOX_TO_NATIVE(va) ((va) ? (void*)((uintptr_t)(va) + g_xbox_mem_offset) : NULL)
```

An address that isn't 0, made in the bridge or checked first, uses
`XBOX_TO_NATIVE_NONNULL` (kernel_bridge.h), the same with no NULL arm:
`memset` and `memcpy` are never to be handed NULL, and GCC's `-Wnonnull`
warns where one might be.

### Example: NtCreateFile Bridge

```c
static void bridge_NtCreateFile(void) {
    uint32_t handle_ptr = STACK_ARG(0);   // PHANDLE → Xbox VA
    uint32_t desired    = STACK_ARG(1);   // ACCESS_MASK → value
    uint32_t obj_attr   = STACK_ARG(2);   // POBJECT_ATTRIBUTES → Xbox VA
    uint32_t io_status  = STACK_ARG(3);   // PIO_STATUS_BLOCK → Xbox VA
    uint32_t alloc_size = STACK_ARG(4);   // PLARGE_INTEGER → Xbox VA
    uint32_t file_attr  = STACK_ARG(5);   // ULONG → value
    uint32_t share      = STACK_ARG(6);   // ULONG → value
    uint32_t disposition = STACK_ARG(7);  // ULONG → value
    uint32_t create_opt = STACK_ARG(8);   // ULONG → value

    // Extract filename from OBJECT_ATTRIBUTES → ANSI_STRING
    // (Xbox uses ANSI, not Unicode, for kernel paths)
    char *xbox_path = extract_xbox_path(obj_attr);
    char win32_path[MAX_PATH];
    xbox_path_to_win32(xbox_path, win32_path);

    // Open via Win32
    HANDLE h = CreateFileA(win32_path, desired, share, NULL,
                           disposition_to_win32(disposition),
                           file_attr, NULL);

    // Write handle back to Xbox memory
    if (handle_ptr)
        BRIDGE_MEM32(handle_ptr) = (uint32_t)(uintptr_t)h;

    // Write IO_STATUS_BLOCK
    if (io_status) {
        BRIDGE_MEM32(io_status + 0) = 0;  // Status = SUCCESS
        BRIDGE_MEM32(io_status + 4) = 0;  // Information
    }

    g_eax = (h != INVALID_HANDLE_VALUE) ? 0 : 0xC000000F; // STATUS_NO_SUCH_FILE
}
```

## Kernel Function Categories

### Memory Management (~15 ordinals)

| Xbox Function | Implementation |
|---------------|---------------|
| MmAllocateContiguousMemory | Bump allocator (returns Xbox VAs in heap region) |
| MmAllocateContiguousMemoryEx | Bump allocator with alignment |
| MmFreeContiguousMemory | No-op (bump allocator doesn't free) |
| NtAllocateVirtualMemory | Bump allocator |
| NtFreeVirtualMemory | No-op |
| ExAllocatePool / ExAllocatePoolWithTag | Bump allocator |
| MmMapIoSpace | Returns Xbox VA for NV2A register range |

Key insight: all memory allocations go through the bump allocator because allocated memory must be in the Xbox VA space for MEM32() to work. Using VirtualAlloc directly would return native addresses that recompiled code cannot access through the MEM macros.

### File I/O (~8 ordinals)

| Xbox Function | Win32 Equivalent |
|---------------|-----------------|
| NtCreateFile | CreateFileA (with Xbox→Win32 path translation) |
| NtReadFile | ReadFile |
| NtWriteFile | WriteFile |
| NtClose | CloseHandle |
| NtQueryInformationFile | GetFileSize / GetFileInformationByHandle |
| NtQueryVolumeInformationFile | GetDiskFreeSpaceEx (for drive space queries) |

Xbox file paths use device notation (`\Device\CdRom0\`, `D:\`, `T:\`) which must be translated to Windows paths pointing at the game data directory.

### Threading (~10 ordinals)

| Xbox Function | Implementation |
|---------------|---------------|
| PsCreateSystemThreadEx | Runs start routine synchronously (single-threaded model) |
| KeSetEvent / KeResetEvent | Stubbed (no real threading) |
| KeWaitForSingleObject | Returns immediately (STATUS_SUCCESS) |
| KeInitializeDpc / KeInsertQueueDpc | Stubbed |
| KeInitializeCriticalSection | No-op |
| KeEnterCriticalSection | No-op |
| KeLeaveCriticalSection | No-op |

That table is the toolkit's first answer, for Burnout 3, which ran single-threaded. In JSRF-PC the title's threads are host threads: each PsCreateSystemThreadEx starts one (src/kernel/kernel_thread.c), and the events, waits and critical sections are real ones (src/kernel/kernel_sync.c and kernel_sched.c). The DPCs are queued in src/kernel/kernel_interrupt.c and run by the kernel's timer thread (kernel_timer.c). A suspend of another thread is counted, and that thread stops at its next recompiled function's entry rather than where it is, on Windows as on Linux (src/kernel/README.md, Threading).

For JSRF's vector 5 sound interrupt, the [APU voice diagnostics](../../src/apu/README.md#following-a-sound-through-slot-reuse) distinguish the handler reading a trap, DirectSound looking up its owner and the next voice list walk observing removal. A queued DPC count cannot establish which voice retired.

Every thread that runs the title's code, the host threads that run its interrupt routines, DPCs and timers among them, takes the guest lock first (`xbox_guest_lock_acquire`, kernel_sched.c), and there it gets the Xbox's float modes, MXCSR 0x1F80, as the console's kernel gives each new thread (src/kernel/kernel_float.c). On the host a thread's MXCSR is whatever the thread that made it, or a library loaded on it, left there. A thread's first take says in the log what it found, with an `[SSE]` line, and a later one puts the modes back, and says so, if host code changed them in between.

### Graphics (~10 ordinals)

| Xbox Function | Implementation |
|---------------|---------------|
| AvSetDisplayMode | Records the framebuffer the display scans out, and its format (kernel_hal.c) |
| AvGetSavedDataAddress | Returns pointer to AV data area |

Direct3D 8 isn't the kernel's: JSRF links its own, which runs recompiled ([pipeline/05-runtime.md](../pipeline/05-runtime.md), Graphics).

NV2A push buffer functions spin-wait on GPU registers:

```c
// Original Xbox code (simplified):
void NV2A_PushCommand(uint32_t cmd) {
    while (MEM32(0xFD003210) & 0x100)  // wait for GPU ready
        ;
    MEM32(0xFD003200) = cmd;           // write command
}
```

The NV2A's registers are modelled in JSRF-PC: every load and store in the device registers' range reaches the device that owns it, through src/kernel/kernel_mmio.c ([pipeline/05-runtime.md](../pipeline/05-runtime.md), NV2A GPU Registers), so a wait on a register that a device models ends as it does on the console. The toolkit stubbed such functions for Burnout 3, where those registers read as zero.

### Input (~3 ordinals)

| Xbox Function | Win32 Equivalent |
|---------------|-----------------|
| XInputGetState | XInputGetState (almost identical API) |
| XInputGetCapabilities | XInputGetCapabilities |
| XInputSetState | XInputSetState (rumble) |

Xbox input is nearly 1:1 with the Win32 XInput API. The main difference is the Xbox controller struct layout. In JSRF-PC, src/input fills the Xbox's controller state from SDL2's GameController API, on Linux and Windows.

### Audio (~5 ordinals)

| Xbox Function | Implementation |
|---------------|---------------|
| DirectSoundCreate | Returns stub object (no audio) |
| DirectSoundCreateBuffer | Returns stub buffer |
| DirectSoundDoWork | No-op |

That table is the toolkit's, for Burnout 3. JSRF brings its own DirectSound, statically linked in the title, which drives the emulated audio processor (src/apu) through its registers, so JSRF-PC's runtime provides no DirectSound of its own.

### HAL and System (~20 ordinals)

| Xbox Function | Implementation |
|---------------|---------------|
| HalReadSMCTrayState | Returns "disc present" |
| HalReadWritePCISpace | Returns 0 (no PCI) |
| KeBugCheck / KeBugCheckEx | Logs and continues (does not crash) |
| KeQueryPerformanceCounter | QueryPerformanceCounter |
| KeQueryPerformanceFrequency | QueryPerformanceFrequency |
| RtlEnterCriticalSection | A real critical section (kernel_sched.c) |

## Implementation Breakdown

Of the 147 kernel imports in Burnout 3:

| Category | Count | Notes |
|----------|-------|-------|
| Fully bridged (real functionality) | ~68 | Memory, file I/O, timing, input |
| Stubbed (return success) | ~79 | Threading, audio, network, crypto |
| Not hit during gameplay | ~20 | Debug, online, rare error paths |

## The Resource Load Queue

One of the most important kernel interactions is file loading. The game uses a ring buffer queue to request file loads:

```c
// Queue structure: 24 entries x 80 bytes each
// Entry layout: 64B filename + 4B flag_ptr + 4B resource_ptr + 4B param + 4B status

static void bridge_resource_load(void) {
    // Read filename from Xbox .rdata (use pristine XBE copy to avoid corruption)
    uint32_t name_va = MEM32(entry_ptr + 0);
    // VA -> file offset must come from the title's section table; the values
    // below are this build's .rdata for illustration only.
    size_t file_offset = (name_va - 0x36B7C0) + 0x35C000;
    const char *name = (const char *)(g_xbe_data + file_offset);

    // Open and read from game data directory
    // The game directory defaults to the current working directory's "game"
    // subfolder (see kernel_path.c); override per-title as needed.
    char path[MAX_PATH];
    snprintf(path, sizeof(path), "game/%s", name);
    FILE *f = fopen(path, "rb");

    // Write file data directly into the resource VA buffer
    uint32_t resource_va = MEM32(entry_ptr + 68);
    fread((void *)XBOX_PTR(resource_va), 1, file_size, f);
}
```

The resource VA points into Xbox heap memory. File data is loaded directly into the Xbox memory map so the game's existing code can process it via MEM macros.

## Common Gotchas

### Return Values in g_eax

All kernel bridge functions must set `g_eax` before returning. For NTSTATUS functions, 0 = STATUS_SUCCESS. For allocation functions, the return value is a pointer (Xbox VA or native, depending on the function). Forgetting to set g_eax causes the caller to see stale values from previous calls.

### Pointer vs Value Arguments

Some arguments are pointers (Xbox VAs that need translation), others are plain values. Translating a value as a pointer or vice versa causes crashes. Each bridge function must know its parameter types from the Xbox kernel documentation.

### Guest Stack Cleanup

`kernel_thunk_dispatch` consumes the guest return address before the
bridge runs. After the bridge or fallback returns, it advances `g_esp` by
the cached callee cleanup size. A bridge must leave that adjustment to
dispatch. Cdecl callers remove their own arguments.
