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
#include "kernel_exports.h"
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
 * Initialize kernel data export values at the kernel data area.
 * Called during bridge init, after Xbox memory is mapped.
 */
static void kernel_data_init(void)
{
    const uint32_t hardware = XBOX_KERNEL_DATA_BASE + KDATA_HARDWARE_INFO;
    const uint32_t version = XBOX_KERNEL_DATA_BASE + KDATA_KRNL_VERSION;

    /* XboxHardwareInfo (ordinal 322) */
    BRIDGE_FIELD32(hardware, XBOX_HARDWARE_INFO, Flags) = 0;   /* Retail */
    BRIDGE_FIELD8(hardware, XBOX_HARDWARE_INFO, GpuRevision) = 0xA1; /* NV2A A1 */
    BRIDGE_FIELD8(hardware, XBOX_HARDWARE_INFO, McpRevision) = 0xB1; /* MCPX B1 */

    /* XboxKrnlVersion (ordinal 324), shared with the log in kernel_xbox.c. */
    BRIDGE_FIELD16(version, XBOX_KRNL_VERSION, Major) = xbox_KrnlVersion.Major;
    BRIDGE_FIELD16(version, XBOX_KRNL_VERSION, Minor) = xbox_KrnlVersion.Minor;
    BRIDGE_FIELD16(version, XBOX_KRNL_VERSION, Build) = xbox_KrnlVersion.Build;
    BRIDGE_FIELD16(version, XBOX_KRNL_VERSION, Qfe) = xbox_KrnlVersion.Qfe;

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
            /* Preserve the extra payload-sized reservation in the guest heap. */
            const uint32_t capacity = sizeof(((XBOX_LAUNCH_DATA_PAGE *)0)->LaunchData);
            uint32_t page = xbox_HeapAlloc((uint32_t)sizeof(XBOX_LAUNCH_DATA_PAGE) + capacity,
                                           4096, XBOX_HEAP_RUNTIME);
            if (page) {
                size_t n = strlen(cmdline);
                size_t i;

                if (n >= capacity)
                    n = capacity - 1;
                BRIDGE_FIELD32(page, XBOX_LAUNCH_DATA_PAGE, LaunchDataType) = 3;
                BRIDGE_FIELD32(page, XBOX_LAUNCH_DATA_PAGE, TitleId) = 0x45410091;
                for (i = 0; i < n; i++)
                    BRIDGE_MEM8(page + GUEST_OFFSET(XBOX_LAUNCH_DATA_PAGE, LaunchData) + (uint32_t)i) =
                        (uint8_t)cmdline[i];
                BRIDGE_MEM8(page + GUEST_OFFSET(XBOX_LAUNCH_DATA_PAGE, LaunchData) + (uint32_t)n) = 0;

                BRIDGE_MEM32(XBOX_KERNEL_DATA_BASE + KDATA_LAUNCH_DATA_PAGE) =
                    page;
                recomp_log_text(RL_INFO, KERNEL, "  Launch data: type 3 at 0x%08X, "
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

    /* IoDeviceObjectType (ordinal 70) - type object (stub: 0) */
    BRIDGE_MEM32(XBOX_KERNEL_DATA_BASE + KDATA_IO_DEVICE_TYPE) = 0;

    /* XboxHDKey (ordinal 323) - 16 bytes of zeros (no key) */
    memset((void*)((uintptr_t)(XBOX_KERNEL_DATA_BASE + KDATA_HD_KEY) + g_xbox_mem_offset), 0, 16);

    /* XboxSignatureKey (ordinal 325) - 16 bytes of zeros */
    memset((void*)((uintptr_t)(XBOX_KERNEL_DATA_BASE + KDATA_SIGNATURE_KEY) + g_xbox_mem_offset), 0, 16);

    /* XboxLANKey (ordinal 353) - 16 bytes of zeros */
    memset((void*)((uintptr_t)(XBOX_KERNEL_DATA_BASE + KDATA_LAN_KEY) + g_xbox_mem_offset), 0, 16);

    /* XboxAlternateSignatureKeys (ordinal 354) - 256 bytes of zeros */
    memset((void*)((uintptr_t)(XBOX_KERNEL_DATA_BASE + KDATA_ALT_SIGNATURE_KEYS) + g_xbox_mem_offset), 0, 256);

    /* XePublicKeyData (ordinal 355) - 284 bytes of zeros */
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
            BRIDGE_FIELD16(str_va, XBOX_ANSI_STRING32, Length) = (uint16_t)len;
            BRIDGE_FIELD16(str_va, XBOX_ANSI_STRING32, MaximumLength) = (uint16_t)(len + 1);
            BRIDGE_FIELD32(str_va, XBOX_ANSI_STRING32, Buffer) = buf_va;
        }
    }

    recomp_log_text(RL_INFO, KERNEL, "  Kernel data exports: initialized at Xbox VA 0x%08X\n",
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
 * Xbox fastcall: up to two register arguments, callee cleans the rest.
 * kernel_thunk_dispatch consumes the return address before the bridge
 * runs and pops the cached number of stack bytes afterward.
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
    { static struct report_window audio = REPORT_WINDOW(REPORT_NORMAL_MS, REPORT_UPTIME);
      extern void mcpx_apu_debug_print(const char *, const char *) __attribute__((weak));
      long long tick = recomp_report_tick();
      if (!tick) tick = (long long)GetTickCount64();
      if (mcpx_apu_debug_print && recomp_report_due(&audio, tick)) {
          mcpx_apu_debug_print("audio", "  [" RL_TAG_APU "] ");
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
        recomp_log_i(RL_INFO, APU, " interrupt #%u -> ISR %s\n", raised,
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
        recomp_log_i(RL_INFO, CVFS, " h%02d %08X state=%u pos=%u/%u issue=%u "
                        "pending=%u off=%u len=%u%s\n",
                n, h, state, pos, total, issue, pending,
                BRIDGE_MEM32(h + 0x140), BRIDGE_MEM32(h + 0x144),
                (state == 2 && pos == last_pos[n] && state == last_state[n])
                    ? "   <-- STUCK" : "");
        last_state[n] = state;
        last_pos[n]   = pos;
    }
    if (live) {
        recomp_log_i(RL_INFO, CVFS, " server guard @%08X = %u%s\n",
                CVFS_GUARD, BRIDGE_MEM32(CVFS_GUARD),
                BRIDGE_MEM32(CVFS_GUARD) ? "   <-- HELD: the server is dead" : "");
    }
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

#include "kernel_routes.h"

/* ── Per-slot bridge functions (resolved at init) ────────── */

static KernelFunctionSlot g_slot_functions[XBOX_KERNEL_THUNK_TABLE_SIZE];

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
        recomp_log_i(RL_ERROR, KERNEL, " bad slot %d\n", slot);
        g_eax = 0;
        g_esp += 4;  /* pop dummy return address */
        return;
    }

    ordinal = g_slot_ordinals[slot];
    bridge = g_slot_functions[slot].bridge;

    g_kernel_call_count++;
    if (ordinal < XBOX_KERNEL_THUNK_TABLE_SIZE) {
        g_ordinal_calls[ordinal]++;
        /* A line for each ordinal's first call, always on: at most one an
         * ordinal the title imports, and it answers "does the game ever call
         * this" in every log, a killed run's too, as a count printed at exit
         * can't. */
        if (!__atomic_load_n(&g_ordinal_seen[ordinal], __ATOMIC_RELAXED)
         && !__atomic_exchange_n(&g_ordinal_seen[ordinal], 1, __ATOMIC_RELAXED)) {
            recomp_log_i(RL_INFO, KERNEL, " first call of ordinal %lu (slot %d), from guest "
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
        recomp_log_i(RL_INFO, KERNEL,
                " #%d: ordinal %u (slot %d) esp=0x%08X ret=0x%08X\n",
                g_kernel_call_count, ordinal, slot, g_esp,
                g_esp ? BRIDGE_MEM32(g_esp) : 0);
    }

    {
        static DWORD last_summary_tick = 0;
        DWORD now = GetTickCount();
        if (last_summary_tick == 0) last_summary_tick = now;
        if (now - last_summary_tick >= 2000 && g_kernel_call_count > 200) {
            recomp_log_i(RL_INFO, KERNEL, " summary: %d total calls, latest ordinal %u (slot %d) esp=0x%08X\n",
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
                    recomp_log_i(RL_INFO, KERNEL, "   ordinal %3d x%llu\n", best,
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
                recomp_log_i(RL_INFO, KERNEL_IO, " file reads: %llu calls, "
                        "%llu KB\n", g_read_calls, g_read_bytes / 1024);
            }
            if (kernel_io_on()) {
                static const struct { int ord; const char *nm; } io[] = {
#define IO_CALL(name) { KORD_##name, #name }
                    IO_CALL(KeWaitForMultipleObjects),
                    IO_CALL(KeWaitForSingleObject),
                    IO_CALL(NtCreateFile),
                    IO_CALL(NtDeviceIoControlFile),
                    IO_CALL(NtOpenFile),
                    IO_CALL(NtQueryInformationFile),
                    IO_CALL(NtReadFile),
                    IO_CALL(NtSetInformationFile),
                    IO_CALL(NtWaitForSingleObject),
                    IO_CALL(NtWaitForSingleObjectEx),
                    IO_CALL(KeDelayExecutionThread),
                    IO_CALL(KeQueryPerformanceCounter),
#undef IO_CALL
                    { 0, 0 } };
                int q;
                for (q = 0; io[q].nm; q++)
                    if (g_ordinal_calls[io[q].ord])
                        recomp_log_i(RL_INFO, KERNEL_IO, " %-26s x%llu\n", io[q].nm,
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
                    recomp_log_i(RL_ERROR, STALL, " every guest thread has been "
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
                recomp_log_i(RL_INFO, KWATCH, " 0x%08X = %08X before ordinal %u"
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
            wl_obj = (ordinal == KORD_KeDelayExecutionThread) ? 0u : STACK_ARG(0);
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
            recomp_log_i(RL_WARN, KERNEL, " WARNING: no bridge for ordinal %u (slot %d), returning 0\n",
                    ordinal, slot);
            /* An unknown size leaves any callee-cleaned arguments on the
             * stack. The caller can then restore registers from the wrong
             * slots and crash several frames away. */
            if (g_slot_functions[slot].unknown)
                recomp_log_i(RL_ERROR, KERNEL, "   ordinal %u has no entry in "
                        "stdcall_args_for_ordinal(). If it takes arguments, "
                        "this call is corrupting the caller's stack -- add its "
                        "entry in kernel_exports.inc before anything else.\n", ordinal);
        }
        g_eax = 0;
    }

    /* The dummy return address was already consumed above. */
    g_esp += g_slot_functions[slot].pop_bytes;

    if (g_kernel_watch_va) {
        uint32_t _after = BRIDGE_MEM32(g_kernel_watch_va);
        if (_after != _watch_before) {
            recomp_log_i(RL_INFO, KWATCH,
                    " ordinal %u changed Xbox VA 0x%08X: "
                    "%08X -> %08X\n",
                    ordinal, g_kernel_watch_va, _watch_before, _after);
        }
    }

    if (KERNEL_LOG_ON()) {
        recomp_log_i(RL_INFO, KERNEL, " → returned 0x%08X\n", g_eax);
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
        recomp_log_text(RL_INFO, KERNEL,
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

    recomp_log_text(RL_INFO, KERNEL, "  Kernel thunk bridge: resolving %d entries at 0x%08X\n",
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
            g_slot_functions[i] = resolve_function_slot(ordinal);
            if (g_slot_functions[i].bridge) {
                bridged++;
            } else {
                unbridged++;
                recomp_log_i(RL_INFO, KERNEL, " unbridged function thunk: ordinal %lu"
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
            g_slot_functions[slot] = resolve_function_slot(g_slot_ordinals[slot]);
            BRIDGE_MEM32(va) = KERNEL_VA_BASE + slot * 4;
            resolved++;
            if (g_slot_functions[slot].bridge) bridged++; else unbridged++;

            recomp_log_i(RL_INFO, KERNEL, " extra thunk at 0x%08X: ordinal %u (slot %d)\n",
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

    recomp_log_text(RL_INFO, KERNEL, "  Kernel thunk bridge: %d/%d resolved (%d bridged, %d stub)\n",
            resolved, g_thunk_table_count, bridged, unbridged);
    recomp_log_text(RL_INFO, KERNEL, "  Synthetic VA range: 0x%08X-0x%08X\n",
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
    recomp_log(RL_INFO, WATCH, " armed: guest %08lX..%08lX\n", a, a + n);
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
        recomp_log(RL_INFO, WATCH, " %lu stores so far, %d distinct writers:\n",
                total, nseen);
        for (i = 0; i < nseen; i++) {
            recomp_log(RL_INFO, WATCH, "   writer 0x%llx x%lu  guest %08X..%08X  chain",
                    (unsigned long long)seen[i].ra, seen[i].hits,
                    seen[i].amin, seen[i].amax);
            for (f = 1; f < seen[i].nbt; f++)
                recomp_log_more(" 0x%llx",
                        (unsigned long long)(uintptr_t)seen[i].bt[f]);
            recomp_log_more("\n");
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
        recomp_log(RL_INFO, TRIG, " %d call sites:\n", nrec);
        for (i = 0; i < nrec; i++)
            recomp_log(RL_INFO, TRIG, "   %s from %08X x%-8lu in [%.4f %.4f]%s"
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
        recomp_log(RL_INFO, ROT, " %d call sites:\n", nrec);
        for (i = 0; i < nrec; i++)
            recomp_log(RL_INFO, ROT, "   Rotate%c from %08X x%-9lu angle [%d %d]"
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
          recomp_log(RL_INFO, ZYX, " lean triple at %08X = (%d %d %d): store watch armed on"
                  " its source %08X\n", p, a[0], a[1], a[2], p - 0x68 + 0x204);
      } }
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (now.tv_sec - last.tv_sec >= 5) {
        last = now;
        recomp_log(RL_INFO, ZYX, " %d call sites:\n", nrec);
        for (i = 0; i < nrec; i++) {
            if (!rec[i].bad) continue;
            recomp_log(RL_ERROR, ZYX, "   from %08X x%-8lu BAD %lu  first bad triple at %08X ="
                    " (%d %d %d)\n", rec[i].site, rec[i].n, rec[i].bad, rec[i].bad_p,
                    rec[i].bx, rec[i].by, rec[i].bz);
        }
    }
    pthread_mutex_unlock(&mu);
}
