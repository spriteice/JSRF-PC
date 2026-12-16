/**
 * kernel_bridge.c - Bridge between translated game code and kernel functions
 *
 * Problem:
 *   Translated game code calls kernel functions via indirect calls through
 *   the kernel thunk table at VA 0x0036B7C0. In the XBE file, these entries
 *   contain unresolved ordinals (0x80000000 | ordinal). On real Xbox hardware,
 *   the kernel loader replaces these with actual function pointers before the
 *   game runs.
 *
 * Solution:
 *   1. After xbox_MemoryLayoutInit copies .rdata, call xbox_kernel_bridge_init()
 *   2. Replace each ordinal entry in Xbox memory with a synthetic VA
 *   3. When RECOMP_ICALL encounters a synthetic VA, route it to a per-ordinal
 *      bridge function that reads args from the simulated Xbox stack, translates
 *      pointer arguments from Xbox VA→native, and calls the kernel function.
 *
 * Synthetic VA scheme:
 *   Each thunk slot i gets VA 0xFE000000 + i*4
 *   The lookup function checks this range and dispatches appropriately.
 *
 * Why per-ordinal bridges instead of a generic trampoline:
 *   Kernel functions receive Xbox pointers (32-bit VAs) that must be translated
 *   to native pointers by adding g_xbox_mem_offset. Different functions have
 *   different parameter layouts (pointer vs value), so each needs its own bridge.
 *
 * Where the bridges are:
 *   Each in the kernel file of its subsystem, beside the function it calls,
 *   and declared in kernel_bridge.h under that file. Here are the routing,
 *   the kernel data area, the devices' periodic work, and the crypto
 *   exports' bridges: kernel_crypto.c is built into JSRF-PC Tools too, which
 *   has no guest registers.
 */

#include "kernel.h"
#include "platform/switches.h"
#include <string.h>
#include "xbox_memory_layout.h"
#include "kernel_bridge.h"
#include "recomp_icall_feedback.h"
#include "platform/host_info.h"
#include <stdio.h>
/* stdlib.h is load-bearing, not tidiness. Without it C89 implicit declaration
 * makes malloc return `int`, so bridge_spawn_thread truncated its heap pointer
 * to 32 bits and sign-extended it into a `struct bridge_thread_start *`. Every
 * subsequent s->field wrote to an address that had nothing to do with the
 * allocation. MSVC says so (C4013 + C4047 "differs in levels of indirection")
 * but only as warnings, and this file is compiled with /W4 /WX-. */
#include <stdlib.h>
#include <float.h>
#include <unistd.h>   /* usleep */
#include "platform/recomp_log.h"

/* ── Kernel data exports ──────────────────────────────────
 *
 * Some kernel ordinals are DATA exports (structs/variables), not functions.
 * The game reads their thunk entries and dereferences the result to access
 * the data. These cannot use synthetic VAs — they must point to real,
 * dereferenceable addresses in the Xbox VA space.
 *
 * We allocate a "kernel data area" at XBOX_KERNEL_DATA_BASE and populate
 * it with the expected structures.
 */

/**
 * Get the Xbox VA of data for a kernel DATA export ordinal.
 * Returns 0 if the ordinal is not a data export (i.e., it's a function).
 */
static uint32_t kernel_data_va_for_ordinal(ULONG ordinal)
{
    /* Ordinals here are checked BEFORE function routing (see the thunk build
     * loop), so an ordinal listed by mistake turns a real kernel function into
     * a data address -- the title then calls it and jumps into kernel data.
     *
     * This table had a whole block shifted. 17 (ExFreePool), 65
     * (IoCreateDevice), 327 (XeLoadSection) and 328 (XeUnloadSection) are all
     * functions and were all being handed data addresses; Crimson Skies imports
     * every one of them. In the other direction, the genuine exports at 16, 353,
     * 354, 355, 356 and 357 got no thunk at all, so a title reading
     * XboxLANKey or KeTimeIncrement read whatever the function fallback left.
     *
     * test_bridge_ordinals.py now checks every entry below against the export
     * table, which is why the block cannot drift again unnoticed. */
    switch (ordinal) {
    case  16: return XBOX_KERNEL_DATA_BASE + KDATA_EVENT_OBJ_TYPE;
    case  22: return XBOX_KERNEL_DATA_BASE + KDATA_MUTANT_OBJ_TYPE;
    case  30: return XBOX_KERNEL_DATA_BASE + KDATA_SEMAPHORE_OBJ_TYPE;
    case  31: return XBOX_KERNEL_DATA_BASE + KDATA_TIMER_OBJ_TYPE;
    case  40: return XBOX_KERNEL_DATA_BASE + KDATA_DISK_CACHE_PARTS;
    case  41: return XBOX_KERNEL_DATA_BASE + KDATA_DISK_MODEL_STR;
    case  42: return XBOX_KERNEL_DATA_BASE + KDATA_DISK_SERIAL_STR;
    case  64: return XBOX_KERNEL_DATA_BASE + KDATA_IO_COMPLETION_TYPE;
    case  70: return XBOX_KERNEL_DATA_BASE + KDATA_IO_DEVICE_TYPE;
    case  71: return XBOX_KERNEL_DATA_BASE + KDATA_FILE_OBJ_TYPE;
    case 156: return XBOX_KERNEL_DATA_BASE + KDATA_TICK_COUNT;
    case 157: return XBOX_KERNEL_DATA_BASE + KDATA_TIME_INCREMENT;
    case 164: return XBOX_KERNEL_DATA_BASE + KDATA_LAUNCH_DATA_PAGE;
    case 259: return XBOX_KERNEL_DATA_BASE + KDATA_THREAD_OBJ_TYPE;
    case 322: return XBOX_KERNEL_DATA_BASE + KDATA_HARDWARE_INFO;
    case 323: return XBOX_KERNEL_DATA_BASE + KDATA_HD_KEY;
    case 324: return XBOX_KERNEL_DATA_BASE + KDATA_KRNL_VERSION;
    case 325: return XBOX_KERNEL_DATA_BASE + KDATA_SIGNATURE_KEY;
    case 326: return XBOX_KERNEL_DATA_BASE + KDATA_XE_IMAGE_FILENAME;
    case 353: return XBOX_KERNEL_DATA_BASE + KDATA_LAN_KEY;
    case 354: return XBOX_KERNEL_DATA_BASE + KDATA_ALT_SIGNATURE_KEYS;
    case 355: return XBOX_KERNEL_DATA_BASE + KDATA_XE_PUBLIC_KEY;
    case 356: return XBOX_KERNEL_DATA_BASE + KDATA_BOOT_SMC_VIDEO;
    case 357: return XBOX_KERNEL_DATA_BASE + KDATA_IDEX_CHANNEL;
    default:  return 0;  /* Not a data export */
    }
}

/**
 * Initialize kernel data export values at the kernel data area.
 * Called during bridge init, after Xbox memory is mapped.
 */
static void kernel_data_init(void)
{
    /* XboxHardwareInfo (ordinal 322) - XBOX_HARDWARE_INFO
     *   +0: ULONG Flags (0 = retail, 0x20 = devkit)
     *   +4: UCHAR GpuRevision
     *   +5: UCHAR McpRevision
     */
    BRIDGE_MEM32(XBOX_KERNEL_DATA_BASE + KDATA_HARDWARE_INFO + 0) = 0;   /* Retail */
    BRIDGE_MEM8(XBOX_KERNEL_DATA_BASE + KDATA_HARDWARE_INFO + 4) = 0xA1; /* NV2A A1 */
    BRIDGE_MEM8(XBOX_KERNEL_DATA_BASE + KDATA_HARDWARE_INFO + 5) = 0xB1; /* MCPX B1 */

    /* XboxKrnlVersion (ordinal 324) - XBOX_KRNL_VERSION, kernel_xbox.c's,
     * which the log reports too:
     *   +0: USHORT Major
     *   +2: USHORT Minor
     *   +4: USHORT Build
     *   +6: USHORT Qfe
     */
    BRIDGE_MEM16(XBOX_KERNEL_DATA_BASE + KDATA_KRNL_VERSION + 0) = xbox_KrnlVersion.Major;
    BRIDGE_MEM16(XBOX_KERNEL_DATA_BASE + KDATA_KRNL_VERSION + 2) = xbox_KrnlVersion.Minor;
    BRIDGE_MEM16(XBOX_KERNEL_DATA_BASE + KDATA_KRNL_VERSION + 4) = xbox_KrnlVersion.Build;
    BRIDGE_MEM16(XBOX_KERNEL_DATA_BASE + KDATA_KRNL_VERSION + 6) = xbox_KrnlVersion.Qfe;

    /* KeTickCount (ordinal 156) - initialized to current tick count. The
     * kernel's timer thread moves it every millisecond from then on
     * (kernel_timer.c). */
    BRIDGE_MEM32(XBOX_KERNEL_DATA_BASE + KDATA_TICK_COUNT) = GetTickCount();

    /* LaunchDataPage (ordinal 164).
     *
     * This is how a title receives a command line. XGetLaunchInfo reads the
     * page, takes LaunchDataType from its first dword, and copies 3072 bytes
     * from +0x400; a type of 3 means those bytes *are* the command line.
     * Half-Life 2 does exactly that in sub_00596710, and falls back to the
     * empty string at 0x00772EA7 when the call fails -- which is what a NULL
     * page produces, so the engine started with no arguments and no map.
     *
     * On hardware the launcher fills this in before rebooting into the title.
     * RECOMP_CMDLINE does the same thing here, so a title can be told to load
     * a level the way the console would tell it: "+map intro".
     */
    {
        const char *cmdline = sw_text(SW_RECOMP_CMDLINE);

        if (cmdline && *cmdline) {
            uint32_t page = xbox_HeapAlloc(0x1000 + 0x0C00, 4096, XBOX_HEAP_RUNTIME);
            if (page) {
                size_t n = strlen(cmdline);
                size_t i;

                if (n > 0x0BFF)
                    n = 0x0BFF;
                BRIDGE_MEM32(page + 0) = 3;          /* LaunchDataType */
                BRIDGE_MEM32(page + 4) = 0x45410091; /* title id */
                for (i = 0; i < n; i++)
                    BRIDGE_MEM8(page + 0x400 + (uint32_t)i) =
                        (uint8_t)cmdline[i];
                BRIDGE_MEM8(page + 0x400 + (uint32_t)n) = 0;

                BRIDGE_MEM32(XBOX_KERNEL_DATA_BASE + KDATA_LAUNCH_DATA_PAGE) =
                    page;
                recomp_log("  Launch data: type 3 at 0x%08X, "
                                "command line %s\n", page, cmdline);
            } else {
                BRIDGE_MEM32(XBOX_KERNEL_DATA_BASE + KDATA_LAUNCH_DATA_PAGE) = 0;
            }
        } else {
            BRIDGE_MEM32(XBOX_KERNEL_DATA_BASE + KDATA_LAUNCH_DATA_PAGE) = 0;
        }
    }

    /* Object-type exports. Each gets a DISTINCT non-zero value rather than 0.
     *
     * They were all zero, which is wrong twice over: a title that null-checks
     * one sees "no such type", and a title that distinguishes two of them --
     * ObReferenceObjectByHandle takes an expected type and compares it -- sees
     * every type as equal, so a mutant handle passes a check meant for events.
     * The values are opaque to the game; only identity and non-nullness matter,
     * so they are the export ordinal offset into the kernel data area, which
     * also makes a stray one recognisable in a crash dump.
     */
    BRIDGE_MEM32(XBOX_KERNEL_DATA_BASE + KDATA_THREAD_OBJ_TYPE)    = XBOX_KERNEL_DATA_BASE + KDATA_THREAD_OBJ_TYPE;
    BRIDGE_MEM32(XBOX_KERNEL_DATA_BASE + KDATA_EVENT_OBJ_TYPE)     = XBOX_KERNEL_DATA_BASE + KDATA_EVENT_OBJ_TYPE;
    BRIDGE_MEM32(XBOX_KERNEL_DATA_BASE + KDATA_MUTANT_OBJ_TYPE)    = XBOX_KERNEL_DATA_BASE + KDATA_MUTANT_OBJ_TYPE;
    BRIDGE_MEM32(XBOX_KERNEL_DATA_BASE + KDATA_SEMAPHORE_OBJ_TYPE) = XBOX_KERNEL_DATA_BASE + KDATA_SEMAPHORE_OBJ_TYPE;
    BRIDGE_MEM32(XBOX_KERNEL_DATA_BASE + KDATA_TIMER_OBJ_TYPE)     = XBOX_KERNEL_DATA_BASE + KDATA_TIMER_OBJ_TYPE;
    BRIDGE_MEM32(XBOX_KERNEL_DATA_BASE + KDATA_FILE_OBJ_TYPE)      = XBOX_KERNEL_DATA_BASE + KDATA_FILE_OBJ_TYPE;

    /* KeTimeIncrement (ordinal 157) - 100ns units per clock tick. 0x2710 is
     * 1 ms, which is what KeTickCount above is updated at. A title dividing by
     * this to convert ticks to time gets a division by zero if it is left 0. */
    BRIDGE_MEM32(XBOX_KERNEL_DATA_BASE + KDATA_TIME_INCREMENT) = 0x2710;

    /* HalBootSMCVideoMode (ordinal 356) - SMC video mode word from boot. 0 is
     * "no video mode reported", which titles treat as auto-detect. */
    BRIDGE_MEM32(XBOX_KERNEL_DATA_BASE + KDATA_BOOT_SMC_VIDEO) = 0;

    /* IdexChannelObject (ordinal 357) - IDE channel object. Opaque; only ever
     * passed back to Io* routines we stub, so a recognisable non-null is enough. */
    BRIDGE_MEM32(XBOX_KERNEL_DATA_BASE + KDATA_IDEX_CHANNEL) = XBOX_KERNEL_DATA_BASE + KDATA_IDEX_CHANNEL;

    /* HalDiskCachePartitionCount (ordinal 40) - number of cache partitions.
     * Retail consoles report 3 (X, Y, Z). Titles size a partition array from
     * this, so 0 gives a zero-length array and 1 hides two drives. */
    BRIDGE_MEM32(XBOX_KERNEL_DATA_BASE + KDATA_DISK_CACHE_PARTS) = 3;

    /* IoCompletionObjectType (ordinal 64) - type object */
    BRIDGE_MEM32(XBOX_KERNEL_DATA_BASE + KDATA_IO_COMPLETION_TYPE) = 0;

    /* IoDeviceObjectType (ordinal 71) - type object (stub: 0) */
    BRIDGE_MEM32(XBOX_KERNEL_DATA_BASE + KDATA_IO_DEVICE_TYPE) = 0;

    /* XboxHDKey (ordinal 323) - 16 bytes of zeros (no key) */
    memset((void*)((uintptr_t)(XBOX_KERNEL_DATA_BASE + KDATA_HD_KEY) + g_xbox_mem_offset), 0, 16);

    /* XboxSignatureKey (ordinal 325) - 16 bytes of zeros */
    memset((void*)((uintptr_t)(XBOX_KERNEL_DATA_BASE + KDATA_SIGNATURE_KEY) + g_xbox_mem_offset), 0, 16);

    /* XboxLANKey (ordinals 326, 355) - 16 bytes of zeros */
    memset((void*)((uintptr_t)(XBOX_KERNEL_DATA_BASE + KDATA_LAN_KEY) + g_xbox_mem_offset), 0, 16);

    /* XboxAlternateSignatureKeys (ordinals 327, 356) - 256 bytes of zeros */
    memset((void*)((uintptr_t)(XBOX_KERNEL_DATA_BASE + KDATA_ALT_SIGNATURE_KEYS) + g_xbox_mem_offset), 0, 256);

    /* XePublicKeyData (ordinal 357) - 284 bytes of zeros */
    memset((void*)((uintptr_t)(XBOX_KERNEL_DATA_BASE + KDATA_XE_PUBLIC_KEY) + g_xbox_mem_offset), 0, 284);

    /* HAL disk identity strings (ordinals 41/42). The exported symbol is an
     * XBOX_ANSI_STRING whose Buffer must be an Xbox VA the title can deref --
     * HalRandGather reads the bytes for entropy. Build the struct and its text
     * inside the kernel data area so both are addressable. */
    {
        struct { uint32_t str_off, buf_off; const char *text; } d[] = {
            { KDATA_DISK_MODEL_STR,  KDATA_DISK_MODEL_BUF,  "XBOXRECOMP VIRTUAL HDD" },
            { KDATA_DISK_SERIAL_STR, KDATA_DISK_SERIAL_BUF, "XR0000000000" },
            /* XeImageFileName (ordinal 326). Declared but never filled in, so
             * its Buffer held whatever was in the page -- Half-Life 2's CRT
             * reads it while working out the running image's path, took the
             * uninitialised bytes as a char*, and dereferenced 0x68737572
             * (the ASCII "rush"). A disc-booted title's value looks like this. */
            { KDATA_XE_IMAGE_FILENAME, KDATA_XE_IMAGE_BUF,
              "\\Device\\CdRom0\\default.xbe" },
        };
        for (int k = 0; k < (int)(sizeof(d) / sizeof(d[0])); k++) {
            uint32_t str_va = XBOX_KERNEL_DATA_BASE + d[k].str_off;
            uint32_t buf_va = XBOX_KERNEL_DATA_BASE + d[k].buf_off;
            size_t len = strlen(d[k].text);
            memcpy(XBOX_TO_NATIVE_NONNULL(buf_va), d[k].text, len + 1);
            BRIDGE_MEM16(str_va + 0) = (uint16_t)len;        /* Length */
            BRIDGE_MEM16(str_va + 2) = (uint16_t)(len + 1);  /* MaximumLength */
            BRIDGE_MEM32(str_va + 4) = buf_va;               /* Buffer (Xbox VA) */
        }
    }

    recomp_log("  Kernel data exports: initialized at Xbox VA 0x%08X\n",
            XBOX_KERNEL_DATA_BASE);
}

/* ── Per-slot ordinal and bridge function ────────────────── */

/* Ordinal for each slot (read from Xbox memory during init) */
ULONG g_slot_ordinals[XBOX_KERNEL_THUNK_TABLE_SIZE];

/* Log counter - limit output to avoid flooding */
/* Calls per ordinal, for the ranking in the periodic summary. 378 counters
 * is smaller than one of the strings this file prints. */
static unsigned long long g_ordinal_calls[XBOX_KERNEL_THUNK_TABLE_SIZE];
/* Each ordinal's first call said in the log (kernel_thunk_dispatch). */
static unsigned char g_ordinal_seen[XBOX_KERNEL_THUNK_TABLE_SIZE];
static int g_kernel_call_count = 0;

int kernel_call_count(void)
{
    return g_kernel_call_count;
}

/* How many kernel calls get logged before the log goes quiet.
 *
 * The cap keeps a title that makes thousands of calls from burying the
 * console, but a bring-up that gets past early init then has no visibility at
 * exactly the point it stops being obvious. Override with
 * RECOMP_KERNEL_LOG_BUDGET, the same way RECOMP_TRACE_BUDGET works for the
 * function tracer. 0 silences the log entirely.
 */
long kernel_log_budget(void)
{
    const char *env = sw_text(SW_RECOMP_KERNEL_LOG_BUDGET);
    long budget = env ? strtol(env, NULL, 0) : 200;

    return budget < 0 ? 0 : budget;
}

/* RECOMP_KERNEL_IO=1: a line for every file read and event as well as the
 * periodic I/O counts. Without it those calls print nothing. In a 110 s run of
 * JSRF they were 1,300 events and 217 reads, each line its own write to an
 * unbuffered stderr, and the event lines written with the guest lock held. */
int kernel_io_on(void)
{
    return sw_given(SW_RECOMP_KERNEL_IO);
}

/* Guest return address of the call currently in a bridge. */
RECOMP_TLS uint32_t g_xbox_kernel_caller;

/* ── Per-ordinal bridge functions ─────────────────────────
 *
 * Each bridge reads args from the Xbox stack, translates pointer
 * args from Xbox VA→native, calls the kernel function, and stores
 * the result in g_eax.
 *
 * Xbox cdecl: args pushed right-to-left, caller cleans stack.
 * Xbox stdcall: args pushed right-to-left, callee cleans stack.
 * In our case the caller (translated code) does "PUSH32" for each arg
 * before calling, and the kernel function's ret-N is handled by the
 * translated code's own stack adjustment.
 */

/* The audio processor's interrupt, delivered.
 *
 * Vector 5 on the console. DirectSound connects an ISR to it and does its
 * voice bookkeeping there -- retiring stopped voices, clearing the per-voice
 * "stop pending" bit the title's thread then spins on, and advancing the
 * notifier list that tells the streaming code a buffer was consumed. The
 * APU emulation sets ISTS and asks for the line (set_irq); nothing delivered
 * it, because the standalone build has no PCI bus for pci_irq_assert() to
 * assert on. Delivered from the timer tick like the vblank above, and for the
 * same reason: this thread has the guest stack and TIB an ISR needs.
 *
 * Level-triggered: raised again every tick until the ISR acknowledges by
 * writing ISTS (write-1-to-clear, handled in the APU's MMIO path). An ISR
 * that declines is logged the first few times rather than spamming a line a
 * millisecond, and backed off so a misunderstanding costs 16 calls a second
 * instead of a thousand. RECOMP_APU_NO_IRQ=1 restores the old behaviour. */
/* Interrupts raised, and ISRs that claimed one. File scope so the freeze
 * watchdog can say whether the line was silent or merely ignored. */
static unsigned g_apu_raised, g_apu_claimed;

void kernel_apu_tick(void)
{
#define raised g_apu_raised
    extern int mcpx_apu_irq_pending_global(void) __attribute__((weak));
    static unsigned declined, backoff;
    int claimed, forced;

    if (sw_given(SW_RECOMP_APU_NO_IRQ) || !mcpx_apu_irq_pending_global) return;
    if (backoff) { backoff--; return; }
    if (!xbox_GetConnectedInterrupt(APU_VECTOR)) return;

    /* RECOMP_APU_FORCE_HZ=<n>: raise the line on a timer, not only when a
     * voice has something to report.
     *
     * An experiment, and the reasoning behind it. DirectSound's Stop() sets
     * "stop pending" and spins for the flag to clear; the only code that
     * clears it is reached from this vector's handler; and this vector is
     * raised only when the voice processor raises a notification -- which
     * happens when a voice ENDS. So a stop requested on a voice that is still
     * playing waits for a notification that waits for the stop. A run through
     * the tutorial shows exactly that shape: eight VOICE_ON, four VOICE_OFF,
     * ten interrupts, and then a thread spinning forever on the fifth voice.
     *
     * On the console the handler also runs on the voice processor's own frame
     * cadence, which is what drains that queue and refills streaming buffers.
     * Nothing here provides that cadence. If supplying it ends the spin, the
     * missing cadence is the bug and this is where the fix belongs. */
    /* Say what the sound hardware is doing every ten seconds, freeze or no
     * freeze.
     *
     * These numbers only ever appeared inside the freeze report, so a healthy
     * run -- which is most of them now -- printed nothing about audio at all,
     * and the one measurement that matters (how often the voice processor
     * raises a notification) could only be read from a run that had already
     * gone wrong. One line every ten seconds costs nothing and makes a good
     * run as informative as a bad one. */
    { static long long said;
      long long now2 = (long long)GetTickCount64();
      extern void mcpx_apu_debug_print(const char *) __attribute__((weak));
      if (mcpx_apu_debug_print && now2 - said >= 10000) {
          said = now2;
          mcpx_apu_debug_print("  [APU] ");
      } }

    { static long long next;
      const char *e = sw_text(SW_RECOMP_APU_FORCE_HZ);
      long hz = e ? atol(e) : 0;
      forced = hz > 0;
      if (hz > 0) {
          long long now = (long long)GetTickCount64();
          if (now < next) return;
          next = now + (1000 / hz > 0 ? 1000 / hz : 1);
      } else if (!mcpx_apu_irq_pending_global()) return; }

    /* Looked at again once this thread holds the lock: the line is level-
     * triggered, and the thread that held the lock may have taken it on
     * itself in the meantime (xbox_GuestCpuPreempt). */
    {   long long t0 = host_info_us(), waited;
        xbox_guest_lock_acquire();
        waited = host_info_us() - t0;
        claimed = forced || mcpx_apu_irq_pending_global()
                ? kernel_raise_interrupt_locked(APU_VECTOR) : -2;
        /* Its wait for the lock, for the [LOCK] report's latency. */
        if (claimed != -2) kernel_interrupt_latency_note(APU_VECTOR, waited); }
    xbox_guest_lock_release();
    if (claimed == -2) return;
    raised++;
    if (claimed > 0) g_apu_claimed++;
    if (raised <= 3 || (claimed <= 0 && declined < 3)) {
        if (claimed <= 0) declined++;
        recomp_log("  [APU] interrupt #%u -> ISR %s\n", raised,
                claimed < 0 ? "not callable" :
                claimed ? "claimed it" : "declined it");
    }
    if (claimed <= 0) backoff = 16;
#undef raised
}

void kernel_apu_counts(unsigned *raised, unsigned *claimed)
{
    *raised = g_apu_raised;
    *claimed = g_apu_claimed;
}

/* What CRI's file device is doing, once a second.
 *
 * JSRF streams its music through CRI's cvFs layer: ADXT asks the device to
 * read N sectors (sub_001403B0), a per-device server (sub_00140C30 ->
 * sub_00140BA0) issues the actual NtReadFile and runs its completion, and the
 * ADX decoder converts whatever has arrived. When the music stops, the decode
 * rate goes to zero and the voice replays whatever is still in its ring --
 * which sounds like a one-second loop, not like silence, and says nothing
 * about which of those three stages stopped.
 *
 * Everything this needs is in guest memory at fixed addresses, so it can be
 * read from outside without hooking anything: the device's re-entrancy guard,
 * and the handle table. A guard stuck at 1 means the server returned without
 * clearing it and every later call returns immediately; a handle stuck at
 * state 2 with pending=1 means the read was accepted and never issued; state 2
 * with pending=0 means it was issued and the completion never ran.
 *
 * Layout, from the title's own code:
 *   handles: 40 of them, 0x00273780 + n * 0x150, live when byte[0] != 0
 *     +0x01 state (0 idle, 1 done, 2 in flight, 3 error)
 *     +0x0C sector size   +0x14 total sectors   +0x18 position
 *     +0x140 byte offset  +0x144 byte length
 *     +0x148 "issue me"   +0x14C "completion pending"
 *   guard: 0x002615D8
 */
#define CVFS_GUARD   0x002615D8u
#define CVFS_HANDLE0 0x00273780u
#define CVFS_STRIDE  0x150u
#define CVFS_COUNT   40
void kernel_cvfs_watch(void)
{
    static long long next;
    static uint32_t last_pos[CVFS_COUNT];
    static uint8_t  last_state[CVFS_COUNT];
    long long now;
    int n, live = 0;

    if (!sw_given(SW_RECOMP_CVFS_WATCH)) return;
    now = (long long)GetTickCount64();
    if (next && now < next) return;
    next = now + 1000;

    for (n = 0; n < CVFS_COUNT; n++) {
        uint32_t h = CVFS_HANDLE0 + (uint32_t)n * CVFS_STRIDE;
        uint8_t used  = (uint8_t)(BRIDGE_MEM32(h) & 0xFF);
        uint8_t state = (uint8_t)((BRIDGE_MEM32(h) >> 8) & 0xFF);
        uint32_t pos, total, issue, pending;
        if (!used) continue;
        pos     = BRIDGE_MEM32(h + 0x18);
        total   = BRIDGE_MEM32(h + 0x14);
        issue   = BRIDGE_MEM32(h + 0x148);
        pending = BRIDGE_MEM32(h + 0x14C);
        /* Only when something changed, or something is stuck. */
        if (state == last_state[n] && pos == last_pos[n] && state != 2)
            continue;
        live++;
        recomp_log("  [CVFS] h%02d %08X state=%u pos=%u/%u issue=%u "
                        "pending=%u off=%u len=%u%s\n",
                n, h, state, pos, total, issue, pending,
                BRIDGE_MEM32(h + 0x140), BRIDGE_MEM32(h + 0x144),
                (state == 2 && pos == last_pos[n] && state == last_state[n])
                    ? "   <-- STUCK" : "");
        last_state[n] = state;
        last_pos[n]   = pos;
    }
    if (live) {
        recomp_log("  [CVFS] server guard @%08X = %u%s\n",
                CVFS_GUARD, BRIDGE_MEM32(CVFS_GUARD),
                BRIDGE_MEM32(CVFS_GUARD) ? "   <-- HELD: the server is dead" : "");
    }
}


/* ── Generic fallback for simple value-only functions ────── */
static void bridge_generic_stub(void)
{
    /* Success-returning stub for functions whose callers only check for 0.
     * Deliberately silent: the caller (kernel_thunk_dispatch) warns for
     * ordinals with no bridge at all, which is the case worth hearing about. */
    g_eax = 0;
}


/* ── XcSHAInit / XcSHAUpdate / XcSHAFinal (ordinals 335-337) */
static void bridge_XcSHAInit(void)
{
    xbox_XcSHAInit((PXBOX_SHA_CONTEXT)XBOX_TO_NATIVE(STACK_ARG(0)));
    g_eax = 0;
}

static void bridge_XcSHAUpdate(void)
{
    xbox_XcSHAUpdate((PXBOX_SHA_CONTEXT)XBOX_TO_NATIVE(STACK_ARG(0)),
                     (const UCHAR*)XBOX_TO_NATIVE(STACK_ARG(1)),
                     STACK_ARG(2));
    g_eax = 0;
}

static void bridge_XcSHAFinal(void)
{
    xbox_XcSHAFinal((PXBOX_SHA_CONTEXT)XBOX_TO_NATIVE(STACK_ARG(0)),
                    (UCHAR*)XBOX_TO_NATIVE(STACK_ARG(1)));
    g_eax = 0;
}

/* ── XcRC4Key / XcRC4Crypt (ordinals 338-339) */
static void bridge_XcRC4Key(void)
{
    xbox_XcRC4Key((PXBOX_RC4_CONTEXT)XBOX_TO_NATIVE(STACK_ARG(0)),
                  STACK_ARG(1),
                  (const UCHAR*)XBOX_TO_NATIVE(STACK_ARG(2)));
    g_eax = 0;
}

static void bridge_XcRC4Crypt(void)
{
    xbox_XcRC4Crypt((PXBOX_RC4_CONTEXT)XBOX_TO_NATIVE(STACK_ARG(0)),
                    STACK_ARG(1),
                    (UCHAR*)XBOX_TO_NATIVE(STACK_ARG(2)));
    g_eax = 0;
}

/* ── XcHMAC (ordinal 340, 7 args) */
static void bridge_XcHMAC(void)
{
    xbox_XcHMAC((const UCHAR*)XBOX_TO_NATIVE(STACK_ARG(0)), STACK_ARG(1),
                (const UCHAR*)XBOX_TO_NATIVE(STACK_ARG(2)), STACK_ARG(3),
                (const UCHAR*)XBOX_TO_NATIVE(STACK_ARG(4)), STACK_ARG(5),
                (UCHAR*)XBOX_TO_NATIVE(STACK_ARG(6)));
    g_eax = 0;
}

/* ── XcDESKeyParity (ordinal 346, 2 args) */
static void bridge_XcDESKeyParity(void)
{
    xbox_XcDESKeyParity((PUCHAR)XBOX_TO_NATIVE(STACK_ARG(0)), STACK_ARG(1));
    g_eax = 0;
}

/* ── Xc* remaining crypto (ordinals 341-345, 347-351)
 *
 * Split into two kinds, both of which clear the memory-model bar:
 *  - the public-key / DES / ModExp entries are documented stubs that ignore
 *    their arguments (no Xbox Live, no on-console key derivation), so the
 *    pointers pass through without being dereferenced;
 *  - XcBlockCrypt/XcKeyTable/XcCryptService/XcUpdateCrypto are the same shape.
 * XcVerifyPKCS1Signature is worth singling out: it returns TRUE so that
 * signature checks succeed instead of rebooting the dashboard. */
static void bridge_XcPKGetKeyLen(void)
{
    g_eax = (uint32_t)xbox_XcPKGetKeyLen(XBOX_TO_NATIVE(STACK_ARG(0)));
}

static void bridge_XcPKDecPrivate(void)
{
    g_eax = (uint32_t)xbox_XcPKDecPrivate(XBOX_TO_NATIVE(STACK_ARG(0)),
        XBOX_TO_NATIVE(STACK_ARG(1)), XBOX_TO_NATIVE(STACK_ARG(2)));
}

static void bridge_XcPKEncPublic(void)
{
    g_eax = (uint32_t)xbox_XcPKEncPublic(XBOX_TO_NATIVE(STACK_ARG(0)),
        XBOX_TO_NATIVE(STACK_ARG(1)), XBOX_TO_NATIVE(STACK_ARG(2)));
}

static void bridge_XcVerifyPKCS1Signature(void)
{
    g_eax = (uint32_t)xbox_XcVerifyPKCS1Signature(
        XBOX_TO_NATIVE(STACK_ARG(0)), XBOX_TO_NATIVE(STACK_ARG(1)),
        XBOX_TO_NATIVE(STACK_ARG(2)));
}

static void bridge_XcModExp(void)
{
    g_eax = (uint32_t)xbox_XcModExp((PULONG)XBOX_TO_NATIVE(STACK_ARG(0)),
        (PULONG)XBOX_TO_NATIVE(STACK_ARG(1)),
        (PULONG)XBOX_TO_NATIVE(STACK_ARG(2)),
        (PULONG)XBOX_TO_NATIVE(STACK_ARG(3)), STACK_ARG(4));
}

static void bridge_XcKeyTable(void)
{
    xbox_XcKeyTable(STACK_ARG(0), XBOX_TO_NATIVE(STACK_ARG(1)),
        (const UCHAR*)XBOX_TO_NATIVE(STACK_ARG(2)));
    g_eax = 0;
}

static void bridge_XcBlockCrypt(void)
{
    xbox_XcBlockCrypt(STACK_ARG(0), XBOX_TO_NATIVE(STACK_ARG(1)),
        XBOX_TO_NATIVE(STACK_ARG(2)), XBOX_TO_NATIVE(STACK_ARG(3)),
        STACK_ARG(4));
    g_eax = 0;
}

static void bridge_XcBlockCryptCBC(void)
{
    xbox_XcBlockCryptCBC(STACK_ARG(0), STACK_ARG(1),
        XBOX_TO_NATIVE(STACK_ARG(2)), XBOX_TO_NATIVE(STACK_ARG(3)),
        XBOX_TO_NATIVE(STACK_ARG(4)), STACK_ARG(5),
        XBOX_TO_NATIVE(STACK_ARG(6)));
    g_eax = 0;
}

static void bridge_XcCryptService(void)
{
    xbox_XcCryptService(STACK_ARG(0), XBOX_TO_NATIVE(STACK_ARG(1)));
    g_eax = 0;
}

static void bridge_XcUpdateCrypto(void)
{
    xbox_XcUpdateCrypto(XBOX_TO_NATIVE(STACK_ARG(0)),
        XBOX_TO_NATIVE(STACK_ARG(1)));
    g_eax = 0;
}

/* ── Dispatch table: ordinal → bridge function + stack arg bytes ── */

typedef void (*bridge_func_t)(void);

/**
 * stdcall arg byte count for each kernel ordinal.
 * On x86 stdcall, the callee cleans (ret N). Our bridges must do the same
 * via g_esp += N after execution so the simulated stack stays balanced.
 *
 * Special cases:
 *   - KfRaiseIrql/KfLowerIrql: fastcall (arg in ecx), 0 stack bytes
 *   - KeSetTimer: DueTime is LARGE_INTEGER (8 bytes on stack) + Timer + Dpc
 */
static int stdcall_args_for_ordinal(ULONG ordinal)
{
    switch (ordinal) {
    /* ── Display / AV ── */
    case   1: return  0;  /* AvGetSavedDataAddress (void) */
    case   2: return 16;  /* AvSendTVEncoderOption (4) */
    case   3: return 24;  /* AvSetDisplayMode (6) */
    case   4: return  4;  /* AvSetSavedDataAddress (1) */
    case   5: return  0;  /* DbgBreakPoint (void) */
    case   8: return  0;  /* DbgPrint - __cdecl varargs, caller cleans */
    case   9: return  8;  /* HalReadSMCTrayState (2) */
    case  14: return  4;  /* ExAllocatePool (1) */
    case  15: return  8;  /* ExAllocatePoolWithTag (2) */
    case  17: return  4;  /* ExFreePool (1) */
    case  23: return  4;  /* ExQueryPoolBlockSize (1) */
    case  24: return 20;  /* ExQueryNonVolatileSetting (5) */
    case  29: return 16;  /* ExSaveNonVolatileSetting (4) */
    case  35: return  0;  /* FscGetCacheSize (void) */
    case  37: return  4;  /* FscSetCacheSize (1) */
    case  38: return  0;  /* HalClearSoftwareInterrupt (fastcall: arg in ecx) */
    case  39: return  4;  /* HalDisableSystemInterrupt (1) */
    case  44: return  8;  /* HalGetInterruptVector (2) */
    case  47: return  8;  /* HalRegisterShutdownNotification (2) */
    case  46: return 24;  /* HalReadWritePCISpace (6) */
    case  45: return 16;  /* HalReadSMBusValue (4) */
    case  50: return 16;  /* HalWriteSMBusValue (4) */
    case  48: return  0;  /* HalRequestSoftwareInterrupt (fastcall: arg in ecx) */
    case  49: return  4;  /* HalReturnToFirmware (1) */
    case  61: return 36;  /* IoBuildDeviceIoControlRequest (9) */
    case  62: return 28;  /* IoBuildSynchronousFsdRequest (7) */
    case  65: return 24;  /* IoCreateDevice (6) */
    case  66: return 40;  /* IoCreateFile (10) */
    case  67: return  8;  /* IoCreateSymbolicLink (2) */
    case  68: return  4;  /* IoDeleteDevice (1) */
    case  69: return  4;  /* IoDeleteSymbolicLink (1) */
    case  73: return 12;  /* IoInitializeIrp (3) */
    case  74: return  8;  /* IoInvalidDeviceRequest (2) */
    case  79: return 20;  /* IoSetIoCompletion (5) */
    case  81: return  4;  /* IoStartNextPacket (1) */
    case  82: return  8;  /* IoStartNextPacketByKey (2) */
    case  83: return 12;  /* IoStartPacket (3) */
    case  84: return 32;  /* IoSynchronousDeviceIoControlRequest (8) */
    case  85: return 20;  /* IoSynchronousFsdRequest (5) */
    case  86: return  0;  /* IofCallDriver (fastcall: args in ecx/edx) */
    case  87: return  0;  /* IofCompleteRequest (fastcall: args in ecx/edx) */
    /* Missing this entry cost the Xbox Dashboard its whole boot. Ordinal 91 has
     * no bridge, so the generic stub ran -- and with no arg count it left the
     * one pushed argument on the guest stack. The caller (sub_00032859) then
     * ran `pop edi; pop esi; pop ebx` four bytes low and came back with its
     * registers rotated, which destroyed the XApp `this` pointer two frames up.
     * Its scene manager was never created, its scene never loaded, and it
     * returned to firmware -- reported as nothing more than "returning 0". */
    case  90: return  4;  /* IoDismountVolume (1) */
    case  91: return  4;  /* IoDismountVolumeByName (1) */
    case  93: return  8;  /* KeAlertThread (2) */
    case  95: return  4;  /* KeBugCheck (1) */
    case  96: return 20;  /* KeBugCheckEx (5) */
    case  97: return  4;  /* KeCancelTimer (1) */
    case  98: return  4;  /* KeConnectInterrupt (1) */
    case  99: return 12;  /* KeDelayExecutionThread (3) */
    case 100: return  4;  /* KeDisconnectInterrupt (1) */
    case 107: return 12;  /* KeInitializeDpc (3) */
    case 109: return 28;  /* KeInitializeInterrupt (7) */
    case 113: return  8;  /* KeInitializeTimerEx (2) */
    case 119: return 12;  /* KeInsertQueueDpc (3) */
    case 124: return  4;  /* KeQueryBasePriorityThread (1) */
    case 125: return  0;  /* KeQueryInterruptTime (void) */
    case 126: return  0;  /* KeQueryPerformanceCounter (void) */
    case 127: return  0;  /* KeQueryPerformanceFrequency (void) */
    case 128: return  4;  /* KeQuerySystemTime (1) */
    case 129: return  0;  /* KeRaiseIrqlToDpcLevel (void) */
    case 137: return  4;  /* KeRemoveQueueDpc (1) */
    case 139: return  4;  /* KeRestoreFloatingPointState (1) */
    case 142: return  4;  /* KeSaveFloatingPointState (1) */
    case 143: return  8;  /* KeSetBasePriorityThread (2) */
    case 144: return  8;  /* KeSetDisableBoostThread (2) */
    case 145: return 12;  /* KeSetEvent (3) */
    case 149: return 16;  /* KeSetTimer (Timer+DueTime[8]+Dpc) */
    case 150: return 20;  /* KeSetTimerEx (Timer+DueTime[8]+Period+Dpc) */
    case 151: return  4;  /* KeStallExecutionProcessor (1) */
    case 153: return 12;  /* KeSynchronizeExecution (3) */
    case 158: return 32;  /* KeWaitForMultipleObjects (8) */
    case 159: return 20;  /* KeWaitForSingleObject (5) */
    case 160: return  0;  /* KfRaiseIrql (fastcall: arg in ecx) */
    case 161: return  0;  /* KfLowerIrql (fastcall: arg in ecx) */
    case 165: return  4;  /* MmAllocateContiguousMemory (1) */
    case 166: return 20;  /* MmAllocateContiguousMemoryEx (5) */
    case 167: return  8;  /* MmAllocateSystemMemory (2) */
    case 168: return  8;  /* MmClaimGpuInstanceMemory (2) */
    case 169: return  8;  /* MmCreateKernelStack (2) */
    case 170: return  8;  /* MmDeleteKernelStack (2) */
    case 171: return  4;  /* MmFreeContiguousMemory (1) */
    case 172: return  8;  /* MmFreeSystemMemory (2) */
    case 173: return  4;  /* MmGetPhysicalAddress (1) */
    case 175: return 12;  /* MmLockUnlockBufferPages (3) */
    case 176: return  8;  /* MmLockUnlockPhysicalPage (2) */
    case 177: return 12;  /* MmMapIoSpace (3) */
    case 178: return 12;  /* MmPersistContiguousMemory (3) */
    case 179: return  4;  /* MmQueryAddressProtect (1) */
    case 180: return  4;  /* MmQueryAllocationSize (1) */
    case 181: return  4;  /* MmQueryStatistics (1) */
    case 182: return 12;  /* MmSetAddressProtect (3) */
    case 183: return  8;  /* MmUnmapIoSpace (2) */
    case 184: return 20;  /* NtAllocateVirtualMemory (5) */
    case 185: return  8;  /* NtCancelTimer (2) */
    case 186: return  4;  /* NtClearEvent (1) */
    case 187: return  4;  /* NtClose (1) */
    case 188: return  8;  /* NtCreateDirectoryObject (2) */
    case 189: return 16;  /* NtCreateEvent (4) */
    case 190: return 36;  /* NtCreateFile (9) */
    case 191: return 16;  /* NtCreateIoCompletion (4) */
    case 192: return 12;  /* NtCreateMutant (3) */
    case 193: return 16;  /* NtCreateSemaphore (4) */
    case 194: return 12;  /* NtCreateTimer (3) */
    case 195: return  4;  /* NtDeleteFile (1) */
    case 196: return 40;  /* NtDeviceIoControlFile (10) */
    case 197: return 12;  /* NtDuplicateObject (3) */
    case 198: return  8;  /* NtFlushBuffersFile (2) */
    case 199: return 12;  /* NtFreeVirtualMemory (3) */
    case 200: return 40;  /* NtFsControlFile (10) */
    case 202: return 24;  /* NtOpenFile (6) */
    case 203: return  8;  /* NtOpenSymbolicLinkObject (2) */
    case 204: return 16;  /* NtProtectVirtualMemory (4) */
    case 205: return  8;  /* NtPulseEvent (2) */
    case 206: return 20;  /* NtQueueApcThread (5) */
    case 207: return 40;  /* NtQueryDirectoryFile (10: ..., Length, FileInformationClass, FileName, RestartScan) */
    case 210: return  8;  /* NtQueryFullAttributesFile (2) */
    case 211: return 20;  /* NtQueryInformationFile (5) */
    case 215: return 12;  /* NtQuerySymbolicLinkObject (3) */
    case 217: return 8;   /* NtQueryVirtualMemory (2) -- Xbox takes
                             BaseAddress and Info only, not NT's four */
    case 218: return 20;  /* NtQueryVolumeInformationFile (5) */
    case 219: return 32;  /* NtReadFile (8) */
    case 220: return 32;  /* NtReadFileScatter (8) */
    case 221: return  8;  /* NtReleaseMutant (2) */
    case 222: return 12;  /* NtReleaseSemaphore (3) */
    case 223: return 20;  /* NtRemoveIoCompletion (5) */
    case 224: return  8;  /* NtResumeThread (2) */
    case 225: return  8;  /* NtSetEvent (2) */
    case 226: return 20;  /* NtSetInformationFile (5) */
    case 227: return 20;  /* NtSetIoCompletion (5) */
    case 228: return  8;  /* NtSetSystemTime (2) */
    case 229: return 32;  /* NtSetTimerEx (8) */
    case 230: return 20;  /* NtSignalAndWaitForSingleObjectEx (5) */
    case 231: return  8;  /* NtSuspendThread (2) */
    case 232: return 12;  /* NtUserIoApcDispatcher (3) */
    case 233: return 12;  /* NtWaitForSingleObject (3) */
    case 234: return 16;  /* NtWaitForSingleObjectEx (4) */
    case 235: return 24;  /* NtWaitForMultipleObjectsEx (6) */
    case 236: return 32;  /* NtWriteFile (8) */
    case 237: return 32;  /* NtWriteFileGather (8) */
    case 238: return  0;  /* NtYieldExecution (void) */
    case 243: return 16;  /* ObOpenObjectByName (4) */
    case 247: return 20;  /* ObReferenceObjectByName (5) */
    case 250: return  0;  /* ObfDereferenceObject (fastcall: arg in ecx) */
    case 251: return  0;  /* ObfReferenceObject (fastcall: arg in ecx) */
    case 252: return  4;  /* PhyGetLinkState (1) */
    case 253: return  8;  /* PhyInitialize (2) */
    case 255: return 40;  /* PsCreateSystemThreadEx (10) */
    case 258: return  4;  /* PsTerminateSystemThread (1) */
    case 260: return 12;  /* RtlAnsiStringToUnicodeString (3) */
    case 268: return 12;  /* RtlCompareMemory (3) */
    case 269: return 12;  /* RtlCompareMemoryUlong (3) */
    case 270: return 12;  /* RtlCompareString (3) */
    case 277: return  4;  /* RtlEnterCriticalSection (1) */
    case 279: return 12;  /* RtlEqualString (3) */
    case 285: return 12;  /* RtlFillMemoryUlong (3) */
    case 286: return  4;  /* RtlFreeAnsiString (1) */
    case 289: return  8;  /* RtlInitAnsiString (2) */
    case 290: return  8;  /* RtlInitUnicodeString (2) */
    case 291: return  4;  /* RtlInitializeCriticalSection (1) */
    case 294: return  4;  /* RtlLeaveCriticalSection (1) */
    case 301: return  4;  /* RtlNtStatusToDosError (1) */
    case 302: return  4;  /* RtlRaiseException (1) */
    case 304: return  8;  /* RtlTimeFieldsToTime (2) */
    case 305: return  8;  /* RtlTimeToTimeFields (2) */
    case 308: return 12;  /* RtlUnicodeStringToAnsiString (3) */
    case 312: return 16;  /* RtlUnwind (4) */
    case 327: return  4;  /* XeLoadSection (1) */
    case 328: return  4;  /* XeUnloadSection (1) */
    case 333: return 12;  /* WRITE_PORT_BUFFER_USHORT (3) */
    case 334: return 12;  /* WRITE_PORT_BUFFER_ULONG (3) */
    case 335: return  4;  /* XcSHAInit (1) */
    case 336: return 12;  /* XcSHAUpdate (3) */
    case 337: return  8;  /* XcSHAFinal (2) */
    case 338: return 12;  /* XcRC4Key (3) */
    case 339: return 12;  /* XcRC4Crypt (3) */
    case 340: return 28;  /* XcHMAC (7) */
    case 341: return 12;  /* XcPKEncPublic (3) */
    case 342: return 12;  /* XcPKDecPrivate (3) */
    case 343: return  4;  /* XcPKGetKeyLen (1) */
    case 344: return 12;  /* XcVerifyPKCS1Signature (3) */
    case 345: return 20;  /* XcModExp (5) */
    case 346: return  8;  /* XcDESKeyParity (2) */
    case 347: return 12;  /* XcKeyTable (3) */
    case 348: return 20;  /* XcBlockCrypt (5) */
    case 349: return 28;  /* XcBlockCryptCBC (7) */
    case 350: return  8;  /* XcCryptService (2) */
    case 351: return  8;  /* XcUpdateCrypto (2) */
    case 352: return 12;  /* RtlRip (3) */
    case 358: return  0;  /* HalIsResetOrShutdownPending (void) */
    case 359: return  4;  /* IoMarkIrpMustComplete (1) */

    /* Unbridged calls still return to the guest. Fastcall excludes ECX/EDX. */
    case   6: return  4;  /* DbgBreakPointWithStatus (stdcall) */
    case   7: return 12;  /* DbgLoadImageSymbols (stdcall) */
    case  10: return 12;  /* DbgPrompt (stdcall) */
    case  11: return 12;  /* DbgUnLoadImageSymbols (stdcall) */
    case  12: return  4;  /* ExAcquireReadWriteLockExclusive (stdcall) */
    case  13: return  4;  /* ExAcquireReadWriteLockShared (stdcall) */
    case  18: return  4;  /* ExInitializeReadWriteLock (stdcall) */
    case  19: return 16;  /* ExInterlockedAddLargeInteger (stdcall) */
    case  20: return  0;  /* ExInterlockedAddLargeStatistic (fastcall) */
    case  21: return  4;  /* ExInterlockedCompareExchange64 (fastcall) */
    case  25: return 12;  /* ExReadWriteRefurbInfo (stdcall) */
    case  26: return  4;  /* ExRaiseException (stdcall) */
    case  27: return  4;  /* ExRaiseStatus (stdcall) */
    case  28: return  4;  /* ExReleaseReadWriteLock (stdcall) */
    case  32: return  0;  /* ExfInterlockedInsertHeadList (fastcall) */
    case  33: return  0;  /* ExfInterlockedInsertTailList (fastcall) */
    case  34: return  0;  /* ExfInterlockedRemoveHeadList (fastcall) */
    case  36: return  0;  /* FscInvalidateIdleBlocks (stdcall) */
    case  43: return  8;  /* HalEnableSystemInterrupt (stdcall) */
    case  51: return  4;  /* InterlockedCompareExchange (fastcall) */
    case  52: return  0;  /* InterlockedDecrement (fastcall) */
    case  53: return  0;  /* InterlockedIncrement (fastcall) */
    case  54: return  0;  /* InterlockedExchange (fastcall) */
    case  55: return  0;  /* InterlockedExchangeAdd (fastcall) */
    case  56: return  0;  /* InterlockedFlushSList (fastcall) */
    case  57: return  0;  /* InterlockedPopEntrySList (fastcall) */
    case  58: return  0;  /* InterlockedPushEntrySList (fastcall) */
    case  59: return  4;  /* IoAllocateIrp (stdcall) */
    case  60: return 24;  /* IoBuildAsynchronousFsdRequest (stdcall) */
    case  63: return 20;  /* IoCheckShareAccess (stdcall) */
    case  72: return  4;  /* IoFreeIrp (stdcall) */
    case  75: return 20;  /* IoQueryFileInformation (stdcall) */
    case  76: return 20;  /* IoQueryVolumeInformation (stdcall) */
    case  77: return  4;  /* IoQueueThreadIrp (stdcall) */
    case  78: return  8;  /* IoRemoveShareAccess (stdcall) */
    case  80: return 16;  /* IoSetShareAccess (stdcall) */
    case  92: return  4;  /* KeAlertResumeThread (stdcall) */
    case  94: return  8;  /* KeBoostPriorityThread (stdcall) */
    case 101: return  0;  /* KeEnterCriticalRegion (stdcall) */
    case 103: return  0;  /* KeGetCurrentIrql (stdcall) */
    case 104: return  0;  /* KeGetCurrentThread (stdcall) */
    case 105: return 28;  /* KeInitializeApc (stdcall) */
    case 106: return  4;  /* KeInitializeDeviceQueue (stdcall) */
    case 108: return 12;  /* KeInitializeEvent (stdcall) */
    case 110: return  8;  /* KeInitializeMutant (stdcall) */
    case 111: return  8;  /* KeInitializeQueue (stdcall) */
    case 112: return 12;  /* KeInitializeSemaphore (stdcall) */
    case 114: return 12;  /* KeInsertByKeyDeviceQueue (stdcall) */
    case 115: return  8;  /* KeInsertDeviceQueue (stdcall) */
    case 116: return  8;  /* KeInsertHeadQueue (stdcall) */
    case 117: return  8;  /* KeInsertQueue (stdcall) */
    case 118: return 16;  /* KeInsertQueueApc (stdcall) */
    case 121: return  0;  /* KeIsExecutingDpc (stdcall) */
    case 122: return  0;  /* KeLeaveCriticalRegion (stdcall) */
    case 123: return 12;  /* KePulseEvent (stdcall) */
    case 130: return  0;  /* KeRaiseIrqlToSynchLevel (stdcall) */
    case 131: return 16;  /* KeReleaseMutant (stdcall) */
    case 132: return 16;  /* KeReleaseSemaphore (stdcall) */
    case 133: return  8;  /* KeRemoveByKeyDeviceQueue (stdcall) */
    case 134: return  4;  /* KeRemoveDeviceQueue (stdcall) */
    case 135: return  8;  /* KeRemoveEntryDeviceQueue (stdcall) */
    case 136: return 12;  /* KeRemoveQueue (stdcall) */
    case 138: return  4;  /* KeResetEvent (stdcall) */
    case 140: return  4;  /* KeResumeThread (stdcall) */
    case 141: return  4;  /* KeRundownQueue (stdcall) */
    case 146: return  8;  /* KeSetEventBoostPriority (stdcall) */
    case 147: return  8;  /* KeSetPriorityProcess (stdcall) */
    case 148: return  8;  /* KeSetPriorityThread (stdcall) */
    case 152: return  4;  /* KeSuspendThread (stdcall) */
    case 155: return  4;  /* KeTestAlertThread (stdcall) */
    case 163: return  0;  /* KiUnlockDispatcherDatabase (fastcall) */
    case 174: return  4;  /* MmIsAddressValid (stdcall) */
    case 201: return  8;  /* NtOpenDirectoryObject (stdcall) */
    case 208: return 24;  /* NtQueryDirectoryObject (stdcall) */
    case 209: return  8;  /* NtQueryEvent (stdcall) */
    case 212: return  8;  /* NtQueryIoCompletion (stdcall) */
    case 213: return  8;  /* NtQueryMutant (stdcall) */
    case 214: return  8;  /* NtQuerySemaphore (stdcall) */
    case 216: return  8;  /* NtQueryTimer (stdcall) */
    case 239: return 16;  /* ObCreateObject (stdcall) */
    case 241: return 16;  /* ObInsertObject (stdcall) */
    case 242: return  4;  /* ObMakeTemporaryObject (stdcall) */
    case 244: return 12;  /* ObOpenObjectByPointer (stdcall) */
    case 248: return  8;  /* ObReferenceObjectByPointer (stdcall) */
    case 254: return 20;  /* PsCreateSystemThread (stdcall) */
    case 256: return  4;  /* PsQueryStatistics (stdcall) */
    case 257: return  4;  /* PsSetCreateThreadNotifyRoutine (stdcall) */
    case 261: return  8;  /* RtlAppendStringToString (stdcall) */
    case 262: return  8;  /* RtlAppendUnicodeStringToString (stdcall) */
    case 263: return  8;  /* RtlAppendUnicodeToString (stdcall) */
    case 264: return 16;  /* RtlAssert (stdcall) */
    case 265: return  4;  /* RtlCaptureContext (stdcall) */
    case 266: return 16;  /* RtlCaptureStackBackTrace (stdcall) */
    case 267: return 12;  /* RtlCharToInteger (stdcall) */
    case 271: return 12;  /* RtlCompareUnicodeString (stdcall) */
    case 272: return  8;  /* RtlCopyString (stdcall) */
    case 273: return  8;  /* RtlCopyUnicodeString (stdcall) */
    case 274: return  8;  /* RtlCreateUnicodeString (stdcall) */
    case 275: return  4;  /* RtlDowncaseUnicodeChar (stdcall) */
    case 276: return 12;  /* RtlDowncaseUnicodeString (stdcall) */
    case 278: return  4;  /* RtlEnterCriticalSectionAndRegion (stdcall) */
    case 280: return 12;  /* RtlEqualUnicodeString (stdcall) */
    case 281: return 12;  /* RtlExtendedIntegerMultiply (stdcall) */
    case 282: return 16;  /* RtlExtendedLargeIntegerDivide (stdcall) */
    case 283: return 20;  /* RtlExtendedMagicDivide (stdcall) */
    case 284: return 12;  /* RtlFillMemory (stdcall) */
    case 287: return  4;  /* RtlFreeUnicodeString (stdcall) */
    case 288: return  8;  /* RtlGetCallersAddress (stdcall) */
    case 292: return 16;  /* RtlIntegerToChar (stdcall) */
    case 293: return 12;  /* RtlIntegerToUnicodeString (stdcall) */
    case 295: return  4;  /* RtlLeaveCriticalSectionAndRegion (stdcall) */
    case 296: return  4;  /* RtlLowerChar (stdcall) */
    case 297: return  8;  /* RtlMapGenericMask (stdcall) */
    case 298: return 12;  /* RtlMoveMemory (stdcall) */
    case 299: return 20;  /* RtlMultiByteToUnicodeN (stdcall) */
    case 300: return 12;  /* RtlMultiByteToUnicodeSize (stdcall) */
    case 303: return  4;  /* RtlRaiseStatus (stdcall) */
    case 306: return  4;  /* RtlTryEnterCriticalSection (stdcall) */
    case 307: return  0;  /* RtlUlongByteSwap (fastcall) */
    case 309: return 12;  /* RtlUnicodeStringToInteger (stdcall) */
    case 310: return 20;  /* RtlUnicodeToMultiByteN (stdcall) */
    case 311: return 12;  /* RtlUnicodeToMultiByteSize (stdcall) */
    case 313: return  4;  /* RtlUpcaseUnicodeChar (stdcall) */
    case 314: return 12;  /* RtlUpcaseUnicodeString (stdcall) */
    case 315: return 20;  /* RtlUpcaseUnicodeToMultiByteN (stdcall) */
    case 316: return  4;  /* RtlUpperChar (stdcall) */
    case 317: return  8;  /* RtlUpperString (stdcall) */
    case 318: return  0;  /* RtlUshortByteSwap (fastcall) */
    case 319: return 12;  /* RtlWalkFrameChain (stdcall) */
    case 320: return  8;  /* RtlZeroMemory (stdcall) */
    case 329: return 12;  /* READ_PORT_BUFFER_UCHAR (stdcall) */
    case 330: return 12;  /* READ_PORT_BUFFER_USHORT (stdcall) */
    case 331: return 12;  /* READ_PORT_BUFFER_ULONG (stdcall) */
    case 332: return 12;  /* WRITE_PORT_BUFFER_UCHAR (stdcall) */
    case 361: return  0;  /* RtlSnprintf (cdecl) */
    case 362: return  0;  /* RtlSprintf (cdecl) */
    case 363: return  0;  /* RtlVsnprintf (cdecl) */
    case 364: return  0;  /* RtlVsprintf (cdecl) */
    case 365: return  0;  /* HalEnableSecureTrayEject (stdcall) */
    case 366: return  4;  /* HalWriteSMCScratchRegister (stdcall) */
    case 374: return  8;  /* MmDbgAllocateMemory (stdcall) */
    case 375: return  8;  /* MmDbgFreeMemory (stdcall) */
    case 376: return  0;  /* MmDbgQueryAvailablePages (stdcall) */
    case 377: return  8;  /* MmDbgReleaseAddress (stdcall) */
    case 378: return  8;  /* MmDbgWriteCheck (stdcall) */

    /* ── Pool Allocator ── */
    /* ordinal 16 is the ExEventObjectType data export; see
     * kernel_data_va_for_ordinal, which points its thunk at kernel data.
     * 17 is ExFreePool and is a real function. */

    /* ── HAL ── */

    /* ── I/O Manager ── */
    /* ordinal 64 is the IoCompletionObjectType data export; see
     * kernel_data_va_for_ordinal. 65 is IoCreateDevice, a real function. */
    /* case  71: DATA export - IoDeviceObjectType */

    /* ── Kernel Synchronization ── */
    /* case 156: DATA export - KeTickCount */

    /* ── Launch Data ── */
    /* case 164: DATA export - LaunchDataPage */

    /* ── Memory Management ── */

    /* ── NT Virtual Memory ── */

    /* ── NT File I/O & Handle ── */

    /* ── Object Manager ── */
    case 246: return 12;  /* ObReferenceObjectByHandle(3) - Xbox: Handle,Type,Object* */
    case 360: return  0;  /* HalInitiateShutdown (void) */

    /* ── Network / PHY ── */

    /* ── Threading ── */
    /* case 259: DATA export - PsThreadObjectType */

    /* ── Runtime Library ── */

    /* ── Xbox Identity (data exports) ── */
    /* cases 322-328, 355-357: DATA exports */

    /* ── Port I/O ── */

    /* ── Crypto ── */

    /* Not 0: a genuine zero-argument function and an ordinal nobody has
     * written down are both "pop nothing", but only one of them is a
     * problem, and the warning below could not tell them apart -- it
     * accused FscGetCacheSize, which really does take no arguments. */
    default:  return -1;  /* DATA exports or truly unknown */
    }
}

static bridge_func_t bridge_for_ordinal(ULONG ordinal)
{
    switch (ordinal) {
    /* Threading */
    case 255: return bridge_PsCreateSystemThreadEx;
    case 258: return bridge_PsTerminateSystemThread;

    /* File/Handle */
    case 187: return bridge_NtClose;
    case 190: return bridge_NtCreateFile;
    case 279: return bridge_RtlEqualString;
    case 289: return bridge_RtlInitAnsiString;
    case 195: return bridge_NtDeleteFile;
    case 196: return bridge_NtDeviceIoControlFile;
    case 198: return bridge_NtFlushBuffersFile;
    case 200: return bridge_NtFsControlFile;
    case 202: return bridge_NtOpenFile;
    case 203: return bridge_NtOpenSymbolicLinkObject;
    case 207: return bridge_NtQueryDirectoryFile;
    case 210: return bridge_NtQueryFullAttributesFile;
    case 211: return bridge_NtQueryInformationFile;
    case 218: return bridge_NtQueryVolumeInformationFile;
    case 219: return bridge_NtReadFile;
    case 312: return bridge_RtlUnwind;
    case 327: return bridge_XeLoadSection;
    case 328: return bridge_XeUnloadSection;
    case 226: return bridge_NtSetInformationFile;
    case 236: return bridge_NtWriteFile;

    /* Memory - contiguous */
    case 165: return bridge_MmAllocateContiguousMemory;
    case 166: return bridge_MmAllocateContiguousMemoryEx;
    case 171: return bridge_MmFreeContiguousMemory;
    case 173: return bridge_MmGetPhysicalAddress;
    case 182: return bridge_MmSetAddressProtect;
    case 181: return bridge_MmQueryStatistics;

    /* Memory - virtual */
    case 184: return bridge_NtAllocateVirtualMemory;
    case 199: return bridge_NtFreeVirtualMemory;
    case 204: return bridge_NtProtectVirtualMemory;
    case 215: return bridge_NtQuerySymbolicLinkObject;
    case 217: return bridge_NtQueryVirtualMemory;

    /* Pool */
    case  14: return bridge_ExAllocatePool;
    case  15: return bridge_ExAllocatePoolWithTag;
    case  23: return bridge_ExQueryPoolBlockSize;
    case 268: return bridge_RtlCompareMemory;
    case 269: return bridge_RtlCompareMemoryUlong;
    case  35: return bridge_FscGetCacheSize;
    case  37: return bridge_FscSetCacheSize;
    case  24: return bridge_ExQueryNonVolatileSetting;

    /* IRQL */
    case 160: return bridge_KfRaiseIrql;
    case 161: return bridge_KfLowerIrql;
    case 129: return bridge_KeRaiseIrqlToDpcLevel;

    /* Critical sections */
    case 291: return bridge_RtlInitializeCriticalSection;
    /* Wreckless asks for the AV pack during D3D device creation; unbridged it
     * read 0, which is "no pack connected". Writes one ULONG through a guest
     * pointer it is given and nothing else, and XBOX_TO_NATIVE turns a guest
     * NULL into a host NULL so xbox_AvSendTVEncoderOption's own !Result guard
     * still fires. */
    case   2: return bridge_AvSendTVEncoderOption;
    /* Reads a LARGE_INTEGER and fills a TIME_FIELDS, both at caller-supplied
     * guest addresses -- the case the NOT ROUTED note below names as fine. */
    case 305: return bridge_RtlTimeToTimeFields;
    case 277: return bridge_RtlEnterCriticalSection;
    case 294: return bridge_RtlLeaveCriticalSection;

    /* Timing */
    case 126: return bridge_KeQueryPerformanceCounter;
    case 127: return bridge_KeQueryPerformanceFrequency;
    case 128: return bridge_KeQuerySystemTime;
    case 149: return bridge_KeSetTimer;
    case 150: return bridge_KeSetTimerEx;

    /* DPC / Timer init */
    case 107: return bridge_KeInitializeDpc;
    case 119: return bridge_KeInsertQueueDpc;
    case 137: return bridge_KeRemoveQueueDpc;
    case 153: return bridge_KeSynchronizeExecution;
    case 113: return bridge_KeInitializeTimerEx;

    /* NV2A interrupt plumbing */
    case  44: return bridge_HalGetInterruptVector;
    case  98: return bridge_KeConnectInterrupt;
    case 109: return bridge_KeInitializeInterrupt;
    case  47: return bridge_HalRegisterShutdownNotification;
    case 168: return bridge_MmClaimGpuInstanceMemory;

    /* Synchronization */
    case 189: return bridge_NtCreateEvent;
    case 145: return bridge_KeSetEvent;
    case 159: return bridge_KeWaitForSingleObject;
    case  99: return bridge_KeDelayExecutionThread;
    case 179: return bridge_MmQueryAddressProtect;
    case 232: return bridge_NtUserIoApcDispatcher;
    case  95: return bridge_KeBugCheck;
    case  96: return bridge_KeBugCheckEx;
    case 186: return bridge_NtClearEvent;
    case 205: return bridge_NtPulseEvent;
    case 225: return bridge_NtSetEvent;
    case 233: return bridge_NtWaitForSingleObject;
    case 234: return bridge_NtWaitForSingleObjectEx;
    case 235: return bridge_NtWaitForMultipleObjectsEx;
    case 238: return bridge_NtYieldExecution;

    /* Hardware */
    case   9: return bridge_HalReadSMCTrayState;
    case  49: return bridge_HalReturnToFirmware;

    /* Display */
    case   3: return bridge_AvSetDisplayMode;

    /* I/O */
    case  66: return bridge_IoCreateFile;
    case  65: return bridge_IoCreateDevice;
    case  67: return bridge_IoCreateSymbolicLink;
    case 188: return bridge_NtCreateDirectoryObject;
    case 246: return bridge_ObReferenceObjectByHandle;

    /* Memory - I/O mapping */
    case 177: return bridge_MmMapIoSpace;
    case 178: return bridge_MmPersistContiguousMemory;

    /* RTL */
    case 301: return bridge_RtlNtStatusToDosError;
    case 302: return bridge_RtlRaiseException;


    /* Routed. The XcRC4 pair was turned OFF mid-bisect and never turned back
     * on. Both pass the memory-model bar: a guest RC4_CONTEXT and a guest data
     * buffer, every access translated through XBOX_TO_NATIVE, no allocation
     * and no host pointer returned. Unrouted, savegame/EEPROM code that used
     * RC4 silently did nothing. */
    case 338: return bridge_XcRC4Key;
    case 339: return bridge_XcRC4Crypt;

    /* Routed. The lesson of the block that used to sit here was that an
     * xbox_* existence does not make a wrapper mechanical: each candidate has
     * to be checked for which side owns the allocation and whether an
     * out-pointer must carry a guest VA. IoCreateDevice was fixed by
     * allocating the device object in guest memory; ExFreePool below answers
     * through the guest heap; MmUnmapIoSpace/IoDeleteDevice do the same.
     *
     * The three beside them were parked, never broken: AvGetSavedDataAddress
     * returns a ULONG value, KeCancelTimer drops a guest KTIMER from
     * kernel_timer.c's table, KeDisconnectInterrupt a guest KINTERRUPT from
     * kernel_interrupt.c's. None of them allocates, frees, or hands back a
     * host pointer. */
    case   1: return bridge_AvGetSavedDataAddress;
    case  17: return bridge_ExFreePool;
    case  97: return bridge_KeCancelTimer;
    case 100: return bridge_KeDisconnectInterrupt;
    /* Routed: thread base priority, queried and set. Neither allocates,
     * frees, nor returns a pointer -- each takes a thread handle and a
     * LONG. Half-Life 2 calls both while starting its worker threads,
     * and unbridged they returned 0, so every thread read its own base
     * priority as 0 and any priority the title set was discarded. */
    case 124: return bridge_KeQueryBasePriorityThread;
    case 143: return bridge_KeSetBasePriorityThread;
    /* Routed beside them: the boost switch takes a thread object and a
     * LOGICAL and returns one, with nothing to marshal. */
    case 144: return bridge_KeSetDisableBoostThread;
    /* Routed. Both clear the memory-model bar above: neither allocates,
     * frees, nor hands back a host pointer. KeStallExecutionProcessor takes a
     * microsecond count and busy-waits -- no pointers at all.
     * MmLockUnlockBufferPages takes (BaseAddress, Length, UnlockPages) and
     * pins physical pages, which is a no-op on the host; XBOX_TO_NATIVE is the
     * correct marshalling for its one address argument, and it writes nothing
     * through it.
     *
     * Half-Life 2 calls both during C++ static initialisation. Unbridged they
     * returned 0 without stalling or locking anything -- harmless in isolation,
     * but they are exactly the kind of silent no-op that makes a later failure
     * unattributable. */
    case 151: return bridge_KeStallExecutionProcessor;
    case 175: return bridge_MmLockUnlockBufferPages;
    /* Routed, both checked against the memory-model bar above.
     *
     * MmQueryAllocationSize now answers from the guest heap's block table
     * instead of the host's VirtualQuery, so nothing crosses the two worlds.
     *
     * NtCreateMutant creates a host mutex and hands it back through
     * bridge_write_handle, which is a guest token -- the same shape as
     * NtCreateEvent, which has been routed all along. It allocates no guest
     * memory and returns no host pointer.
     *
     * The Xbox Dashboard needs the mutant: its audio thread creates one during
     * the first tick, and unbridged the call returned STATUS_SUCCESS without
     * writing a handle, so the main thread waited on five events that nothing
     * would ever signal. */
    case 180: return bridge_MmQueryAllocationSize;
    case 192: return bridge_NtCreateMutant;
    case 221: return bridge_NtReleaseMutant;
    /* Routed. Checked against the memory-model warning above rather than
     * assumed mechanical: NtResumeThread takes a handle token and writes a
     * 4-byte suspend count through an optional out-parameter. Guest ULONG and
     * host ULONG are both 4 bytes, XBOX_TO_NATIVE already maps NULL to NULL,
     * and xbox_NtResumeThread checks the pointer before writing. Nothing
     * allocates, frees, or hands back a host pointer -- which is what
     * disqualified IoCreateDevice and ExFreePool.
     *
     * Halo 2276 calls this immediately before its first camera frustum build;
     * unbridged it returned 0 (STATUS_SUCCESS) without resuming anything, so a
     * thread the title had created suspended never started. */
    case 224: return bridge_NtResumeThread;
    case 231: return bridge_NtSuspendThread;
    /* Routed. ObfDereferenceObject is the fastcall partner of 251 (see its
     * wrapper) and only touches the object's reference count; PhyGetLinkState
     * reports link-up and PhyInitialize is a successful no-op. None of the
     * three allocates, frees, or hands back a host pointer; PhyGetLinkState is
     * what titles poll for Ethernet presence before selecting their network
     * path. */
    case 250: return bridge_ObfDereferenceObject;
    case 252: return bridge_PhyGetLinkState;
    case 253: return bridge_PhyInitialize;
    /* Routed. The memory-model note above already names this group as the
     * safe kind: each one reads or writes bytes at an address the caller
     * supplied, and none allocates, frees, or hands back a host pointer.
     *
     * Unbridged they returned 0 without hashing anything, which is invisible
     * until something checks a digest. The Xbox Dashboard verifies each XIP
     * archive it loads against a 20-byte digest in its own table
     * (sub_00034924) and calls HalReturnToFirmware(4) when the compare fails
     * -- so a no-op SHA does not corrupt anything, it reboots the console. */
    case 335: return bridge_XcSHAInit;
    case 336: return bridge_XcSHAUpdate;
    case 337: return bridge_XcSHAFinal;
    case 340: return bridge_XcHMAC;
    case 346: return bridge_XcDESKeyParity;

    /* Routed. Each of these was checked against the memory-model bar
     * described above before being added: reads or writes only happen at
     * caller-supplied guest addresses, and nothing allocates, frees, or hands
     * back a host pointer. Two of them (MmUnmapIoSpace, IoDeleteDevice) free
     * guest memory, so they deliberately answer through the guest heap rather
     * than calling the xbox_* host-heap version -- see the wrappers. */
    case  29: return bridge_ExSaveNonVolatileSetting;
    case  38: return bridge_HalClearSoftwareInterrupt;
    case  45: return bridge_HalReadSMBusValue;
    case  46: return bridge_HalReadWritePCISpace;
    case  48: return bridge_HalRequestSoftwareInterrupt;
    case  50: return bridge_HalWriteSMBusValue;
    case  68: return bridge_IoDeleteDevice;
    case  93: return bridge_KeAlertThread;
    case 125: return bridge_KeQueryInterruptTime;
    case 139: return bridge_KeRestoreFloatingPointState;
    case 142: return bridge_KeSaveFloatingPointState;
    case 158: return bridge_KeWaitForMultipleObjects;
    case 183: return bridge_MmUnmapIoSpace;
    case 193: return bridge_NtCreateSemaphore;
    case 222: return bridge_NtReleaseSemaphore;
    case 228: return bridge_NtSetSystemTime;
    case 247: return bridge_ObReferenceObjectByName;
    case 251: return bridge_ObfReferenceObject;
    case 290: return bridge_RtlInitUnicodeString;
    case 304: return bridge_RtlTimeFieldsToTime;

    /* Routed. The next batch is every remaining xbox_* implementation that
     * clears the memory-model bar, split by category:
     *
     *  - HAL/AV/port-I/O and the I/O Manager stubs all take or produce value
     *    arguments and caller-supplied guest structures; none of them returns
     *    a pointer the title dereferences. IofCallDriver/IofCompleteRequest
     *    are __fastcall (ns in ecx/edx).
     *  - The Xc* entries are documented stubs (no Xbox Live, no on-console key
     *    derivation); pointers are translated but never dereferenced.
     *  - MmAllocateSystemMemory/MmCreateKernelStack answer through the guest
     *    heap rather than VirtualAlloc so the title sees a 32-bit guest VA;
     *    their frees pair with them.
     *  - NtDuplicateObject dups a real native handle and hands it back as a
     *    fresh guest token; RtlRip logs guest strings; the ANSI<->Unicode
     *    conversion bridges do the whole conversion in guest memory (their
     *    xbox_* versions write host pointers into 4-byte guest slots).
     */
    case   4: return bridge_AvSetSavedDataAddress;
    case   5: return bridge_DbgBreakPoint;
    case  39: return bridge_HalDisableSystemInterrupt;
    case 360: return bridge_HalInitiateShutdown;
    case 358: return bridge_HalIsResetOrShutdownPending;
    case 333: return bridge_WRITE_PORT_BUFFER_USHORT;
    case 334: return bridge_WRITE_PORT_BUFFER_ULONG;

    case  61: return bridge_IoBuildDeviceIoControlRequest;
    case  62: return bridge_IoBuildSynchronousFsdRequest;
    case  69: return bridge_IoDeleteSymbolicLink;
    case  73: return bridge_IoInitializeIrp;
    case  74: return bridge_IoInvalidDeviceRequest;
    case  79: return bridge_IoSetIoCompletion;
    case  81: return bridge_IoStartNextPacket;
    case  82: return bridge_IoStartNextPacketByKey;
    case  83: return bridge_IoStartPacket;
    case  84: return bridge_IoSynchronousDeviceIoControlRequest;
    case  85: return bridge_IoSynchronousFsdRequest;
    case  86: return bridge_IofCallDriver;
    case  87: return bridge_IofCompleteRequest;
    case 359: return bridge_IoMarkIrpMustComplete;

    case 176: return bridge_MmLockUnlockPhysicalPage;
    /* Allocator and free together: both answer from the guest heap, and the
     * allocator page-aligns and zeroes because that is what the console's
     * page allocator returns and callers assume it. */
    case 167: return bridge_MmAllocateSystemMemory;
    case 172: return bridge_MmFreeSystemMemory;
    case 169: return bridge_MmCreateKernelStack;
    case 170: return bridge_MmDeleteKernelStack;

    case 341: return bridge_XcPKEncPublic;
    case 342: return bridge_XcPKDecPrivate;
    case 343: return bridge_XcPKGetKeyLen;
    case 344: return bridge_XcVerifyPKCS1Signature;
    case 345: return bridge_XcModExp;
    case 347: return bridge_XcKeyTable;
    case 348: return bridge_XcBlockCrypt;
    case 349: return bridge_XcBlockCryptCBC;
    case 350: return bridge_XcCryptService;
    case 351: return bridge_XcUpdateCrypto;

    case 352: return bridge_RtlRip;
    case 260: return bridge_RtlAnsiStringToUnicodeString;
    case 308: return bridge_RtlUnicodeStringToAnsiString;
    case 197: return bridge_NtDuplicateObject;

    default:  return NULL;
    }
}

/* ── Per-slot bridge functions (resolved at init) ────────── */

static bridge_func_t g_slot_bridges[XBOX_KERNEL_THUNK_TABLE_SIZE];
static int g_slot_arg_bytes[XBOX_KERNEL_THUNK_TABLE_SIZE];
static uint8_t g_slot_arg_unknown[XBOX_KERNEL_THUNK_TABLE_SIZE];

/* Xbox VA to sample around each bridge call; 0 = off. See dispatch. */
uint32_t g_kernel_watch_va = 0;

/* Arm the watch from the environment.
 *
 * The facility existed but nothing set it, so it was unreachable.
 * RECOMP_KERNEL_WATCH=<guest addr> samples that dword either side of every
 * bridge call and names the ordinal that changed it -- which is the one fact
 * a hardware watchpoint cannot give, because a bridge corrupting Xbox memory
 * faults inside ntdll with no recompiled frame to blame.
 *
 * A change seen between the previous call's "after" and this call's "before"
 * is guest code, not a bridge, which is just as useful to know. */
static void kernel_watch_arm_once(void)
{
    static int done;
    const char *env;
    if (done)
        return;
    done = 1;
    env = sw_text(SW_RECOMP_KERNEL_WATCH);
    if (env)
        g_kernel_watch_va = (uint32_t)strtoul(env, NULL, 0);
}

/* Current dispatching slot.
 *
 * Per thread. recomp_lookup_kernel() stores the slot and the caller then
 * calls kernel_thunk_dispatch(), which reads it back; a guest thread that
 * runs outside the guest lock (an idle-priority one) doing its own lookup in
 * between made another thread's call run as the wrong ordinal, with the wrong
 * argument count popped. JSRF showed it as ObfDereferenceObject from XAPI's
 * SetThreadPriority arriving as NtSuspendThread(NULL), and GetThreadPriority
 * returning with esp 4 high and esi zeroed -- which took CRI's file handle
 * out of its register and stopped the music stream. */
static RECOMP_TLS int g_kernel_dispatch_slot = -1;

static void kernel_thunk_dispatch(void)
{
    int slot = g_kernel_dispatch_slot;
    bridge_func_t bridge;
    ULONG ordinal;

    if (slot < 0 || slot >= XBOX_KERNEL_THUNK_TABLE_SIZE) {
        recomp_log("  [KERNEL] bad slot %d\n", slot);
        g_eax = 0;
        g_esp += 4;  /* pop dummy return address */
        return;
    }

    ordinal = g_slot_ordinals[slot];
    bridge = g_slot_bridges[slot];

    g_kernel_call_count++;
    if (ordinal < XBOX_KERNEL_THUNK_TABLE_SIZE) {
        g_ordinal_calls[ordinal]++;
        /* A line for each ordinal's first call, always on: at most one an
         * ordinal the title imports, and it answers "does the game ever call
         * this" in every log, a killed run's too, as a count printed at exit
         * can't. By number: the names come with row 10's one table. */
        if (!__atomic_load_n(&g_ordinal_seen[ordinal], __ATOMIC_RELAXED)
         && !__atomic_exchange_n(&g_ordinal_seen[ordinal], 1, __ATOMIC_RELAXED)) {
            recomp_log("  [KERNEL] first call of ordinal %lu (slot %d), from guest "
                            "0x%08X, at t=%.1fs\n", (unsigned long)ordinal, slot,
                    g_esp ? BRIDGE_MEM32(g_esp) : 0u, host_info_seconds());
        }
    }
    {
        KThreadState *k = kthread_slot();
        k->ordinal = (uint32_t)ordinal;
        k->caller = g_esp ? BRIDGE_MEM32(g_esp) : 0;
        k->entered_ms = (long long)GetTickCount64();
        k->left_ms = 0;
        k->calls++;
        kthread_note_stack(k);
        if (!t_in_callback && lock_watch())
            kernel_sched_note_guest_thread();
        if (guest_lock_on() && !xbox_guest_lock_held())
            kernel_call_unlocked(ordinal, k->caller);
    }

    if (KERNEL_LOG_ON()) {
        /* The guest return address sits at the top of the guest stack: the
         * caller pushed it before dispatching here. Logging it turns "some
         * function is calling this" into "this call site is", which is the
         * difference between guessing and knowing when a title recurses. */
        recomp_log(
                "  [KERNEL] #%d: ordinal %u (slot %d) esp=0x%08X ret=0x%08X\n",
                g_kernel_call_count, ordinal, slot, g_esp,
                g_esp ? BRIDGE_MEM32(g_esp) : 0);
    }

    {
        static DWORD last_summary_tick = 0;
        DWORD now = GetTickCount();
        if (last_summary_tick == 0) last_summary_tick = now;
        if (now - last_summary_tick >= 2000 && g_kernel_call_count > 200) {
            recomp_log("  [KERNEL] summary: %d total calls, latest ordinal %u (slot %d) esp=0x%08X\n",
                    g_kernel_call_count, ordinal, slot, g_esp);
            /* And which ones, ranked. "Latest" names whatever the sample
             * happened to land on; the question behind this line is what a
             * title sitting still is actually asking the kernel for, and
             * that wants counting rather than sampling. */
            {
                static unsigned char shown_ord[XBOX_KERNEL_THUNK_TABLE_SIZE];
                int r, shown;

                memset(shown_ord, 0, sizeof shown_ord);
                for (shown = 0; shown < 6; shown++) {
                    int best = -1;
                    for (r = 0; r < XBOX_KERNEL_THUNK_TABLE_SIZE; r++)
                        if (g_ordinal_calls[r] && !shown_ord[r]
                            && (best < 0 || g_ordinal_calls[r] > g_ordinal_calls[best]))
                            best = r;
                    if (best < 0)
                        break;
                    shown_ord[best] = 1;
                    recomp_log("  [KERNEL]   ordinal %3d x%llu\n", best,
                            (unsigned long long)g_ordinal_calls[best]);
                }
            }
            /* RECOMP_KERNEL_IO=1 names the calls a bring-up actually wants to
             * see -- the file and wait ordinals -- whether or not they make
             * the top six. A loader that is not loading and a loader that is
             * loading slowly look identical in a ranking dominated by
             * critical sections. */
            if (kernel_io_on()) {
                /* Bytes as well as calls. The loading screen advances thirty
                 * times faster with the frame cap off, which says the loader
                 * is being driven by the frame loop -- but whether each step
                 * is reading from the disc, or waiting, or computing, is a
                 * different question, and the call count alone cannot answer
                 * it. */
                extern unsigned long long g_read_bytes, g_read_calls;
                recomp_log("  [KERNEL-IO] file reads: %llu calls, "
                        "%llu KB\n", g_read_calls, g_read_bytes / 1024);
            }
            if (kernel_io_on()) {
                static const struct { int ord; const char *nm; } io[] = {
                    { 158, "KeWaitForMultipleObjects" },
                    { 159, "KeWaitForSingleObject" },
                    { 190, "NtCreateFile" }, { 196, "NtDeviceIoControlFile" },
                    { 202, "NtOpenFile" },   { 211, "NtQueryInformationFile" },
                    { 219, "NtReadFile" },   { 226, "NtSetInformationFile" },
                    { 233, "NtWaitForSingleObject" },
                    { 234, "NtWaitForSingleObjectEx" },
                    {  99, "KeDelayExecutionThread" },
                    { 126, "KeQueryPerformanceCounter" },
                    { 0, 0 } };
                int q;
                for (q = 0; io[q].nm; q++)
                    if (g_ordinal_calls[io[q].ord])
                        recomp_log("  [KERNEL-IO] %-26s x%llu\n", io[q].nm,
                                (unsigned long long)g_ordinal_calls[io[q].ord]);
            }
            kthread_report();
            /* A stall, named as one.
             *
             * The kernel summary already says what each guest thread is doing.
             * What it cannot say is why a parked thread was never resumed, and
             * that answer is in the suspend/resume history the platform layer
             * keeps. Print it when this looks like the stall rather than
             * ordinary work: every guest thread either blocked or spinning on
             * a critical section, for two seconds together. */
            {
                extern void w32_handoff_report(void) __attribute__((weak));
                static int said;
                int stuck = kthread_all_stuck_ms();
                if (stuck >= 2000 && said < 3) {
                    said++;
                    recomp_log("  [STALL] every guest thread has been "
                            "blocked or spinning for %d ms -- this is the "
                            "loading-screen hang, not slow loading\n", stuck);
                    if (w32_handoff_report) w32_handoff_report();
                }
                if (stuck < 2000) said = 0;
            }
            last_summary_tick = now;
        }
    }

    /* Pop the dummy return address that PUSH32(esp, 0) pushed before RECOMP_ICALL.
     * On real x86, "call [thunk]" pushes a real return address and "ret" pops it.
     * In our model, the bridge is called directly (not via the simulated stack),
     * so we must manually consume the dummy return address. */
    /* Keep the caller before popping it. A bridge that blocks -- a critical
     * section above all -- can then say which guest call site is holding the
     * lock, which is the one fact a deadlock report otherwise lacks. */
    g_xbox_kernel_caller = g_esp ? BRIDGE_MEM32(g_esp) : 0;
    g_esp += 4;

    /* Name the bridge that corrupts a watched dword.
     *
     * A bridge hands Xbox pointers to real Win32 calls, so a bad one has
     * Windows write into Xbox memory -- the resulting wild write has a stack
     * inside ntdll with no recompiled frame to blame, and a watchpoint just
     * says "something changed". Sampling either side of the call names the
     * ordinal directly, which is the one fact those tools cannot give.
     *
     * Set g_kernel_watch_va to arm; zero (the default) costs one compare. */
    uint32_t _watch_before = 0;
    kernel_watch_arm_once();
    if (g_kernel_watch_va) {
        _watch_before = BRIDGE_MEM32(g_kernel_watch_va);
        /* Reporting only on change misses the case that matters most: a value
         * that was already wrong before the first call sampled it. Printing
         * every sample under RECOMP_KERNEL_WATCH_ALL shows when it changed
         * even if no single bridge did it. */
        if (sw_given(SW_RECOMP_KERNEL_WATCH_ALL)) {
            static uint32_t seen = 0xDEADBEEFu;
            if (_watch_before != seen) {
                seen = _watch_before;
                recomp_log("  [KWATCH] 0x%08X = %08X before ordinal %u"
                                " (call #%d)\n",
                        g_kernel_watch_va, _watch_before, ordinal,
                        g_kernel_call_count);
            }
        }
    }

    if (bridge) {
        int blocks = kernel_call_blocks(ordinal);
        int wl = waitlog_on();
        long long wl_t0 = 0, wl_asked = -1;
        uint32_t wl_obj = 0, wl_caller = 0, wl_caller2 = 0;
        if (wl && (waitlog_is_wait(ordinal) || waitlog_is_signal(ordinal))) {
            wl_obj = (ordinal == 99) ? 0u : STACK_ARG(0);
            wl_caller = g_xbox_kernel_caller;
            wl_caller2 = waitlog_grandparent(ordinal);
            if (waitlog_is_wait(ordinal)) {
                wl_asked = waitlog_timeout_ms(ordinal);
                wl_t0 = (long long)GetTickCount64();
            }
        } else {
            wl = 0;
        }
        KernelCallGiveUp up;
        int counted = blocks && kernel_call_give_up(&up);
        if (blocks) xbox_guest_lock_release();
        bridge();
        if (blocks) xbox_guest_lock_acquire();
        if (counted) kernel_call_back(ordinal, &up);
        if (wl) {
            if (waitlog_is_wait(ordinal))
                waitlog_record(ordinal, wl_obj, wl_caller, wl_caller2,
                               (long long)GetTickCount64() - wl_t0,
                               wl_asked, g_eax);
            else
                waitlog_signal_record(ordinal, wl_obj, wl_caller);
        }
        if (waitlog_on()) {
            static long long wl_last;
            long long wl_now = (long long)GetTickCount64();
            if (wl_now - wl_last >= 1000) { wl_last = wl_now; xbox_waitlog_report(); }
        }
        { KThreadState *k = kthread_current();
          if (k) k->left_ms = (long long)GetTickCount64(); }
    } else {
        /* No specific bridge - return 0. Warn once per ordinal rather than
         * gating on g_kernel_call_count: a missing bridge is rare and is
         * usually the reason a game misbehaves, so it must not be swallowed
         * by the general call-trace throttle. Bounded to one line per slot. */
        static uint8_t warned[XBOX_KERNEL_THUNK_TABLE_SIZE];
        if (!warned[slot]) {
            warned[slot] = 1;
            recomp_log("  [KERNEL] WARNING: no bridge for ordinal %u (slot %d), returning 0\n",
                    ordinal, slot);
            /* "Returning 0" is the harmless half. The damaging half is the
             * stack: the Xbox kernel is stdcall, so the callee owes the caller
             * its arguments back, and an ordinal missing from
             * stdcall_args_for_ordinal() returns 0 bytes and leaves them
             * there. The caller's own `pop`s then run low by that much and it
             * returns with its callee-saved registers rotated -- silently,
             * frames away from here. Say so, because a title that dies of this
             * looks nothing like a title that is missing a kernel function. */
            if (g_slot_arg_unknown[slot])
                recomp_log("  [KERNEL]   ordinal %u has no entry in "
                        "stdcall_args_for_ordinal(). If it takes arguments, "
                        "this call is corrupting the caller's stack -- add its "
                        "argument size there before anything else.\n", ordinal);
        }
        g_eax = 0;
    }

    /* Clean stdcall args from the simulated stack.
     * On real x86, stdcall callee does "ret N" to pop the return address
     * and N bytes of arguments. We already popped the dummy return address
     * above; now pop the args. */
    g_esp += g_slot_arg_bytes[slot];

    if (g_kernel_watch_va) {
        uint32_t _after = BRIDGE_MEM32(g_kernel_watch_va);
        if (_after != _watch_before) {
            recomp_log(
                    "  [KWATCH] ordinal %u changed Xbox VA 0x%08X: "
                    "%08X -> %08X\n",
                    ordinal, g_kernel_watch_va, _watch_before, _after);
        }
    }

    if (KERNEL_LOG_ON()) {
        recomp_log("  [KERNEL] → returned 0x%08X\n", g_eax);
    }
}

/* ── Dispatch lookup ────────────────────────────────────── */

/**
 * Look up a kernel thunk by synthetic VA.
 * Called as a fallback when recomp_lookup() returns NULL.
 */
recomp_func_t recomp_lookup_kernel(uint32_t xbox_va)
{
    if (xbox_va >= KERNEL_VA_BASE && xbox_va < KERNEL_VA_END) {
        int slot = (xbox_va - KERNEL_VA_BASE) / 4;
        if (slot >= 0 && slot < XBOX_KERNEL_THUNK_TABLE_SIZE) {
            g_kernel_dispatch_slot = slot;
            return kernel_thunk_dispatch;
        }
    }
    return NULL;
}

/* ── Initialization ─────────────────────────────────────── */

/*
 * Where this title's kernel thunk table lives. Defaults to the compile-time
 * constant, but every XBE puts it somewhere different (it comes from the
 * header's KernelImageThunkAddress), so xbox_MemoryLayoutInit() parses the
 * real address out of the binary and overrides it here.
 *
 * Halo build 2276 puts it at 0x00253090 against the default's 0x0036B7C0 --
 * without the override the bridge patches ordinals into whatever happens to
 * live at the wrong address and every kernel call goes somewhere arbitrary.
 */
static uint32_t g_thunk_table_base  = XBOX_KERNEL_THUNK_TABLE_BASE;
static uint32_t g_thunk_table_count = XBOX_KERNEL_THUNK_TABLE_SIZE;

void xbox_kernel_set_thunk_address(uint32_t xbox_va, uint32_t count)
{
    if (!xbox_va) {
        return;
    }

    g_thunk_table_base = xbox_va;

    /* count indexes g_slot_* arrays, which are sized by the macro. A title
     * importing more slots than the real kernel exports would run off them. */
    if (count && count <= XBOX_KERNEL_THUNK_TABLE_SIZE) {
        g_thunk_table_count = count;
    } else if (count > XBOX_KERNEL_THUNK_TABLE_SIZE) {
        recomp_log(
                "  Kernel thunk bridge: XBE declares %u thunk slots, clamping to %d\n",
                count, XBOX_KERNEL_THUNK_TABLE_SIZE);
        g_thunk_table_count = XBOX_KERNEL_THUNK_TABLE_SIZE;
    }
}

/**
 * Resolve the kernel thunk table in Xbox memory.
 *
 * Must be called AFTER xbox_MemoryLayoutInit() so Xbox memory is mapped.
 *
 * Reads the actual ordinals from the XBE memory thunk table (0x80000000|ordinal),
 * resolves each to a per-ordinal bridge function, and replaces the entry
 * with a synthetic VA for dispatch.
 */
/* Per-title ordinal remap; NULL = identity (the kernel's own XDK). Set by
 * xbox_kernel_set_ordinal_remap before init. See kernel.h. */
static const unsigned short *g_ordinal_remap = NULL;
static int g_ordinal_remap_count = 0;

void xbox_kernel_set_ordinal_remap(const unsigned short *map, int count)
{
    g_ordinal_remap = map;
    g_ordinal_remap_count = count;
}

void xbox_kernel_bridge_init(void)
{
    int i;
    int resolved = 0;
    int bridged = 0;
    int unbridged = 0;
    DWORD old_protect;

    recomp_log("  Kernel thunk bridge: resolving %d entries at 0x%08X\n",
            g_thunk_table_count, g_thunk_table_base);

    /* The thunk table lives in .rdata which is marked PAGE_READONLY.
     * Temporarily make it writable so we can patch the ordinals. */
    VirtualProtect(
        (LPVOID)((uintptr_t)g_thunk_table_base + g_xbox_mem_offset),
        g_thunk_table_count * 4,
        PAGE_READWRITE,
        &old_protect
    );

    /* Initialize kernel data export values first */
    kernel_data_init();

    for (i = 0; i < g_thunk_table_count; i++) {
        uint32_t va = g_thunk_table_base + i * 4;
        uint32_t current = BRIDGE_MEM32(va);

        if (current & 0x80000000) {
            /* Read the actual ordinal from Xbox memory, then translate it into
             * the kernel's canonical ordinal space. Identity unless the title
             * set a remap (a different XDK). Every routing decision below --
             * data export, bridge, arg size -- keys off the canonical ordinal,
             * so one translation here covers all three. */
            ULONG ordinal = current & 0x7FFFFFFF;
            if (g_ordinal_remap && ordinal < (ULONG)g_ordinal_remap_count
                && g_ordinal_remap[ordinal]) {
                ordinal = g_ordinal_remap[ordinal];
            }
            g_slot_ordinals[i] = ordinal;

            /* Check if this is a data export */
            uint32_t data_va = kernel_data_va_for_ordinal(ordinal);
            if (data_va) {
                /* DATA export: point thunk to actual data in mapped memory.
                 * This allows the game to dereference the thunk entry. */
                BRIDGE_MEM32(va) = data_va;
                resolved++;
                bridged++;
                continue;
            }

            /* FUNCTION export: use synthetic VA for dispatch */
            g_slot_bridges[i] = bridge_for_ordinal(ordinal);
            { int _n = stdcall_args_for_ordinal(ordinal);
              g_slot_arg_unknown[i] = (uint8_t)(_n < 0);
              g_slot_arg_bytes[i] = (_n < 0) ? 0 : _n; }
            if (g_slot_bridges[i]) {
                bridged++;
            } else {
                unbridged++;
                recomp_log("  [KERNEL] unbridged function thunk: ordinal %lu"
                        " (slot %u, VA 0x%08X)\n",
                        (unsigned long)ordinal, i, KERNEL_VA_BASE + i * 4);
            }

            /* Replace Xbox memory entry with synthetic VA */
            uint32_t synthetic = KERNEL_VA_BASE + i * 4;
            BRIDGE_MEM32(va) = synthetic;
            resolved++;
        }
    }

    /*
     * Thunk entries below the header-declared base.
     *
     * KernelImageThunkAddress points at the main import run, but the linker can
     * emit further runs just before it, separated by a NULL. Halo has three at
     * base-0x10 (ordinals 52, 51 and 5). Those stay unpatched, so game code
     * doing "mov ebx,[thunk]; call ebx" jumps to the raw 0x8000xxxx marker
     * instead of a kernel function. The indirect call cannot resolve it, yields
     * 0, and a caller looping until it sees an error code never sees one - in
     * Halo that hung main() in a file-enumeration loop before it reached any
     * initialisation.
     *
     * Only entries still carrying the ordinal marker are touched, so scanning
     * back over unrelated .rdata is harmless.
     */
    {
        const int LOOKBEHIND = 16;   /* entries, i.e. 64 bytes */
        DWORD scan_protect;
        uint32_t low = g_thunk_table_base - LOOKBEHIND * 4;

        VirtualProtect((LPVOID)((uintptr_t)low + g_xbox_mem_offset),
                       LOOKBEHIND * 4, PAGE_READWRITE, &scan_protect);

        for (i = 1; i <= LOOKBEHIND; i++) {
            uint32_t va = g_thunk_table_base - i * 4;
            uint32_t current = BRIDGE_MEM32(va);
            int slot;

            if (!(current & 0x80000000)) {
                continue;            /* NULL separator or ordinary data */
            }
            slot = g_thunk_table_count + i;   /* park these above the main run */
            if (slot >= XBOX_KERNEL_THUNK_TABLE_SIZE) {
                break;
            }

            g_slot_ordinals[slot] = current & 0x7FFFFFFF;
            g_slot_bridges[slot] = bridge_for_ordinal(g_slot_ordinals[slot]);
            { int _n = stdcall_args_for_ordinal(g_slot_ordinals[slot]);
              g_slot_arg_unknown[slot] = (uint8_t)(_n < 0);
              g_slot_arg_bytes[slot] = (_n < 0) ? 0 : _n; }
            BRIDGE_MEM32(va) = KERNEL_VA_BASE + slot * 4;
            resolved++;
            if (g_slot_bridges[slot]) bridged++; else unbridged++;

            recomp_log("  [KERNEL] extra thunk at 0x%08X: ordinal %u (slot %d)\n",
                    va, g_slot_ordinals[slot], slot);
        }

        VirtualProtect((LPVOID)((uintptr_t)low + g_xbox_mem_offset),
                       LOOKBEHIND * 4, scan_protect, &scan_protect);
    }

    /* Restore original protection */
    VirtualProtect(
        (LPVOID)((uintptr_t)g_thunk_table_base + g_xbox_mem_offset),
        g_thunk_table_count * 4,
        old_protect,
        &old_protect
    );

    recomp_log("  Kernel thunk bridge: %d/%d resolved (%d bridged, %d stub)\n",
            resolved, g_thunk_table_count, bridged, unbridged);
    recomp_log("  Synthetic VA range: 0x%08X-0x%08X\n",
            KERNEL_VA_BASE, KERNEL_VA_BASE + (resolved - 1) * 4);

    /* Before the title's code runs, so a hang at its first frame is
     * reported too. */
    {   static int started;
        if (!started++)
            CloseHandle(CreateThread(NULL, 0, kernel_report_thread, NULL, 0, NULL));
    }
    /* The kernel's clock, timers and interrupts, from now on, as the
     * console's run from boot: not from the title's first KeSetTimer. */
    kernel_timer_start();
}

/* ---- store watch: who writes a given piece of guest memory ------------------
 *
 * The other half of RECOMP_WATCH in recomp_types.h. The skeleton that folds
 * the tutorial's characters in half reaches the GPU as matrices copied out of
 * guest RAM, and the recompiled function that fills them is the one to read.
 * Grep cannot find it -- the addresses are computed -- so the store helpers
 * compare every guest write against a window and call here on a hit.
 *
 *   RECOMP_WATCH=0x19C448:0x800    first window, start:length
 *   RECOMP_WATCH2=0x264000:0x2000  optional second window
 *
 * This function is deliberately out of line: its return address then points
 * into the recompiled function whose store was inlined around the call, and
 * that address is what addr2line needs to name it. */
#include <time.h>
#include <pthread.h>
#if defined(_WIN32)
/* The call chain at a watched store: what <execinfo.h>'s backtrace() gives. */
#define backtrace(buf, n) ((int)CaptureStackBackTrace(0, (DWORD)(n), (buf), NULL))
#else
#include <execinfo.h>
#endif

uint32_t g_recomp_watch_lo, g_recomp_watch_span;
uint32_t g_recomp_watch2_lo, g_recomp_watch2_span;

static void watch_parse(const char *v, uint32_t *lo, uint32_t *span)
{
    char *end = NULL;
    unsigned long a, n;
    if (!v || !*v) return;
    a = strtoul(v, &end, 0);
    if (!end || *end != ':') return;
    n = strtoul(end + 1, NULL, 0);
    *lo = (uint32_t)a; *span = (uint32_t)n;
    recomp_log("[WATCH] armed: guest %08lX..%08lX\n", a, a + n);
}

__attribute__((constructor)) static void watch_init(void)
{
    watch_parse(sw_text(SW_RECOMP_WATCH),  &g_recomp_watch_lo,  &g_recomp_watch_span);
    watch_parse(sw_text(SW_RECOMP_WATCH2), &g_recomp_watch2_lo, &g_recomp_watch2_span);
}

__attribute__((noinline, used))
void recomp_watch_hit(uint32_t a, uint32_t n)
{
    /* One record per distinct store site, with the call chain that reached
     * it. The chain matters: if the store is D3D's constant upload, the
     * interesting function is the game code two frames up that called it. */
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    static struct { uintptr_t ra; uint32_t amin, amax; unsigned long hits;
                    void *bt[7]; int nbt; } seen[64];
    static int nseen;
    static unsigned long total;
    static struct timespec last;
    uintptr_t ra = (uintptr_t)__builtin_return_address(0);
    struct timespec now;
    int i;

    pthread_mutex_lock(&mu);
    total++;
    for (i = 0; i < nseen; i++) if (seen[i].ra == ra) break;
    if (i == nseen && nseen < 64) {
        seen[nseen].ra = ra; seen[nseen].amin = a; seen[nseen].amax = a + n;
        seen[nseen].hits = 0;
        seen[nseen].nbt = backtrace(seen[nseen].bt, 7);
        nseen++;
    }
    if (i < nseen) {
        seen[i].hits++;
        if (a < seen[i].amin) seen[i].amin = a;
        if (a + n > seen[i].amax) seen[i].amax = a + n;
    }
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (now.tv_sec - last.tv_sec >= 4) {
        int f;
        last = now;
        recomp_log("[WATCH] %lu stores so far, %d distinct writers:\n",
                total, nseen);
        for (i = 0; i < nseen; i++) {
            recomp_log("[WATCH]   writer 0x%llx x%lu  guest %08X..%08X  chain",
                    (unsigned long long)seen[i].ra, seen[i].hits,
                    seen[i].amin, seen[i].amax);
            for (f = 1; f < seen[i].nbt; f++)
                recomp_log(" 0x%llx",
                        (unsigned long long)(uintptr_t)seen[i].bt[f]);
            recomp_log("\n");
        }
    }
    pthread_mutex_unlock(&mu);
}

/* ---- trig call census ------------------------------------------------------
 *
 * The game's asin/acos/atan2 (sub_0014C770 / 7A0 / 7D0) turn a direction into
 * an integer angle. In a talk scene the speaker turns head and spine towards
 * whoever they address -- a look-at, built from exactly these calls -- and
 * title-screen pedestrians never do that. The skeleton that folds in the
 * tutorial folds above the root, which is what a look-at at a bad target
 * would do. One record per (function, calling site): how often, the input
 * range, the angle range, and how many inputs were out of the valid domain. */
void recomp_trig_log(int kind, float a, float b, int32_t r, uint32_t guest_ret)
{
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    static struct { int kind; uint32_t site; unsigned long n, bad;
                    float amin, amax, bmin, bmax; int32_t rmin, rmax; } rec[48];
    static int nrec;
    static struct timespec last;
    static const char *nm[3] = { "asin ", "acos ", "atan2" };
    struct timespec now;
    int i;
    pthread_mutex_lock(&mu);
    for (i = 0; i < nrec; i++) if (rec[i].kind == kind && rec[i].site == guest_ret) break;
    if (i == nrec && nrec < 48) {
        rec[i].kind = kind; rec[i].site = guest_ret; rec[i].n = rec[i].bad = 0;
        rec[i].amin = rec[i].amax = a; rec[i].bmin = rec[i].bmax = b;
        rec[i].rmin = rec[i].rmax = r; nrec++;
    }
    if (i < nrec) {
        rec[i].n++;
        if (a < rec[i].amin) rec[i].amin = a;
        if (a > rec[i].amax) rec[i].amax = a;
        if (b < rec[i].bmin) rec[i].bmin = b;
        if (b > rec[i].bmax) rec[i].bmax = b;
        if (r < rec[i].rmin) rec[i].rmin = r;
        if (r > rec[i].rmax) rec[i].rmax = r;
        if (a != a || b != b || (kind < 2 && (a > 1.0f || a < -1.0f))) rec[i].bad++;
    }
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (now.tv_sec - last.tv_sec >= 5) {
        last = now;
        recomp_log("[TRIG] %d call sites:\n", nrec);
        for (i = 0; i < nrec; i++)
            recomp_log("[TRIG]   %s from %08X x%-8lu in [%.4f %.4f]%s"
                    " -> angle [%d %d]  out-of-domain %lu\n",
                    nm[rec[i].kind], rec[i].site, rec[i].n, rec[i].amin, rec[i].amax,
                    rec[i].kind == 2 ? "" : "", rec[i].rmin, rec[i].rmax, rec[i].bad);
    }
    pthread_mutex_unlock(&mu);
}

/* ---- rotation census -------------------------------------------------------
 *
 * RotateX/Y/Z (sub_001BB2E0 / 330 / 380) are the only way this title turns a
 * joint, they are lifted correctly, and the sine table they read is intact --
 * so a spine folded a hundred and thirteen degrees must have been handed that
 * angle. Log what they are handed, per calling site: the range, and how many
 * angles are bigger than a quarter turn, which no joint in a talking pose
 * should need. The call site names the code that computed the angle. */
void recomp_rot_log(int axis, int32_t angle, uint32_t guest_ret)
{
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    static struct { int axis; uint32_t site; unsigned long n, big;
                    int32_t amin, amax; } rec[64];
    static int nrec;
    static struct timespec last;
    struct timespec now;
    int i;
    int32_t a16 = (int16_t)(angle & 0xFFFF);   /* as a signed 16-bit BAMS angle */
    pthread_mutex_lock(&mu);
    for (i = 0; i < nrec; i++) if (rec[i].axis == axis && rec[i].site == guest_ret) break;
    if (i == nrec && nrec < 64) {
        rec[i].axis = axis; rec[i].site = guest_ret; rec[i].n = rec[i].big = 0;
        rec[i].amin = rec[i].amax = angle; nrec++;
    }
    if (i < nrec) {
        rec[i].n++;
        if (angle < rec[i].amin) rec[i].amin = angle;
        if (angle > rec[i].amax) rec[i].amax = angle;
        if (a16 > 0x4000 || a16 < -0x4000) rec[i].big++;
    }
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (now.tv_sec - last.tv_sec >= 5) {
        last = now;
        recomp_log("[ROT] %d call sites:\n", nrec);
        for (i = 0; i < nrec; i++)
            recomp_log("[ROT]   Rotate%c from %08X x%-9lu angle [%d %d]"
                    " (%.1f..%.1f deg)  over 90deg: %lu\n", "XYZ"[rec[i].axis],
                    rec[i].site, rec[i].n, rec[i].amin, rec[i].amax,
                    rec[i].amin * 360.0 / 65536.0, rec[i].amax * 360.0 / 65536.0,
                    rec[i].big);
    }
    pthread_mutex_unlock(&mu);
}

/* ---- who hands RotateZYX a corrupt angle ------------------------------------
 *
 * sub_001BAC50 applies RotateZ, RotateY, RotateX from a triple of 32-bit
 * angles at [ecx]. It is correct; the triple is not -- RotateX was handed
 * -8,475,112, about 129 full turns, which indexes the sine table with noise.
 * Record, per calling site, how many triples are out of range, and keep the
 * address and contents of the first bad one: that address, put under the
 * store watch, names the code that wrote the garbage. */
void recomp_zyx_log(uint32_t p, uint32_t guest_ret)
{
    /* RECOMP_ZERO_WHEEL=1: an experiment, not a fix. sub_000AD040 applies the
     * accumulated skate-wheel angle about joints 1, 2, 3... and stores the
     * result into bone slots, one of which is the slot measured folded by
     * about 115 degrees -- the value that wheel angle had wrapped to. Zero
     * the angle for those two calls only; if the characters stand up, this
     * is the cause. */
    { if (sw_given(SW_RECOMP_ZERO_WHEEL) && (guest_ret == 0x000AD10Bu || guest_ret == 0x000AD159u)) {
          int32_t *w = (int32_t *)((uint8_t *)xbox_GetMemoryOffset() + p);
          w[0] = w[1] = w[2] = 0;
      } }
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    static struct { uint32_t site; unsigned long n, bad; uint32_t bad_p;
                    int32_t bx, by, bz; } rec[64];
    static int nrec;
    static struct timespec last;
    struct timespec now;
    const int32_t *a = (const int32_t *)((const uint8_t *)xbox_GetMemoryOffset() + p);
    int i, bad = 0;
    for (i = 0; i < 3; i++) if (a[i] > 0x20000 || a[i] < -0x20000) bad = 1;
    pthread_mutex_lock(&mu);
    for (i = 0; i < nrec; i++) if (rec[i].site == guest_ret) break;
    if (i == nrec && nrec < 64) {
        rec[i].site = guest_ret; rec[i].n = rec[i].bad = 0; rec[i].bad_p = 0; nrec++;
    }
    if (i < nrec) {
        rec[i].n++;
        if (bad) {
            if (!rec[i].bad) { rec[i].bad_p = p; rec[i].bx = a[0]; rec[i].by = a[1]; rec[i].bz = a[2]; }
            rec[i].bad++;
        }
    }
    /* RECOMP_WATCH_LEAN=1: the first time the lean routine (sub_000AD040) is
     * handed an out-of-range triple, point the second store-watch window at
     * that triple. Whatever writes it from then on is the runaway. */
    { static int armed;
      if (!armed && sw_given(SW_RECOMP_WATCH_LEAN) && bad
          && (guest_ret == 0x000AD10Bu || guest_ret == 0x000AD159u)) {
          /* +0x68 is only a per-frame copy of +0x204 (sub_000AD7C0 copies it
           * across); the value is computed into +0x204, so watch that. */
          g_recomp_watch2_lo = p - 0x68 + 0x204; g_recomp_watch2_span = 12; armed = 1;
          recomp_log("[ZYX] lean triple at %08X = (%d %d %d): store watch armed on"
                  " its source %08X\n", p, a[0], a[1], a[2], p - 0x68 + 0x204);
      } }
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (now.tv_sec - last.tv_sec >= 5) {
        last = now;
        recomp_log("[ZYX] %d call sites:\n", nrec);
        for (i = 0; i < nrec; i++) {
            if (!rec[i].bad) continue;
            recomp_log("[ZYX]   from %08X x%-8lu BAD %lu  first bad triple at %08X ="
                    " (%d %d %d)\n", rec[i].site, rec[i].n, rec[i].bad, rec[i].bad_p,
                    rec[i].bx, rec[i].by, rec[i].bz);
        }
    }
    pthread_mutex_unlock(&mu);
}
