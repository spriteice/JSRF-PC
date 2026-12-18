/* Run with: python tests/kernel_clock/run.py
 *
 * The kernel's millisecond clock, KeTickCount, moved by the kernel's timer
 * thread alone (b1.4 row 10).
 *
 * src/kernel/kernel_timer.c's thread is started as xbox_kernel_bridge_init
 * starts it, with no GPU thread and no timer set, and KeTickCount must keep
 * up with the host's millisecond clock: it must move, and never fall far
 * behind. It was written at the bottom of the GPU thread's loop, so here,
 * with no GPU thread, it never moves at all. Then a timer set with KeSetTimer
 * must fire its DPC once its due time has passed, as before the clock moved.
 * And the thread's guest stack and TIB must be taken by kernel_timer_start,
 * on the thread that starts it, before it runs: taken by the thread itself,
 * their lines in the log came out mixed with the starting thread's on
 * Windows, at every start. Last, KeCancelTimer must stop a timer that is set
 * and say so, and leave the game's 40 bytes of KTIMER as they were: a host
 * function took them for a host timer of its own, and on Linux read through
 * whatever its handle's bytes held (code/pass2's F). And KeInitializeTimerEx
 * given a timer at guest address 0 says so once ([CHECK]) and writes
 * nothing: memset was handed NULL, and the test stopped there. The timer's
 * DPC must run on the thread's worker slice, with the kernel told the thread
 * is on it (xbox_thread_on_worker_stack), for the [MEM] stacks line: untold,
 * the line measured the timer thread from the main stack's top (b3 row 22).
 *
 * kernel_timer_start runs once, so the timer thread that can't start is
 * run.py's second and third runs, `no-stack` and `no-tib`: with no worker
 * stack for it, or no TIB, kernel_timer_start must say so, once, and start
 * nothing, so that the clock stands still and a timer set never fires.
 *
 * The thread's per-pass device work (the display and APU interrupts, the
 * GPU's software methods, the watches) and the DPCs are kernel_bridge.c's and
 * kernel_interrupt.c's, and stand-ins here: only the timer thread is tested.
 * It is started with CreateThread, src/platform/win32_compat.c's on Linux and
 * the system's on Windows.
 */
#include "kernel.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <unistd.h>   /* _exit */
#endif
#ifdef TEST_COVERAGE
/* GCC's, from libgcov: writes the line counts now. tests/run_all.py
 * --coverage defines TEST_COVERAGE, and links libgcov. */
void __gcov_dump(void);
#endif
#include "xbox_memory_layout.h"
#include "kernel_bridge.h"

#define ENOUGH_MOVES   200           /* of the clock, to test anything */
#define MAX_MS         30000         /* however busy the machine */
#define POLL_MS        1
#define MAX_BEHIND_MS  250           /* what a busy machine may delay a pass */
#define GUEST_BYTES    (16u << 20)   /* past the worker stacks' end */

/* The game's side, in guest memory. */
#define TIMER          0x00001000u   /* a KTIMER, 40 bytes */
#define DPC            0x00001040u   /* its KDPC, 28 bytes */
#define TIMER_DUE_MS   20
#define TIMER2         0x00001080u   /* the KTIMER KeCancelTimer is given */
#define DPC2           0x000010C0u   /* its KDPC, which must never run */
#define TIMER2_DUE_MS  50
#define TIB            0x00003000u

/* What the runtime gives a recompiled function: its registers, per thread,
 * and guest memory. */
RECOMP_TLS uint32_t g_eax, g_ecx, g_edx, g_esp, g_ebx, g_esi, g_edi, g_fs_base;
ptrdiff_t g_xbox_mem_offset;
static uint8_t *s_guest;

ptrdiff_t xbox_GetMemoryOffset(void) { return g_xbox_mem_offset; }
size_t xbox_GetMappedSize(void) { return GUEST_BYTES; }
/* Which thread took the timer thread's guest stack and TIB:
 * kernel_timer_start must, before the thread runs, so that what they write
 * to the log comes in order. */
static DWORD s_main_thread;
static volatile LONG s_tibs, s_taken_elsewhere;
/* `no-stack` and `no-tib`: what kernel_timer_start is refused. */
static int s_no_stack, s_no_tib;
static void taken_here(void)
{
    if (GetCurrentThreadId() != s_main_thread)
        __atomic_store_n(&s_taken_elsewhere, 1, __ATOMIC_RELAXED);
}
uint32_t xbox_AllocThreadTib(void)
{
    taken_here();
    __atomic_add_fetch(&s_tibs, 1, __ATOMIC_RELAXED);
    return s_no_tib ? 0 : TIB;
}
void xbox_FreeThreadTib(uint32_t tib)
{
    (void)tib;
    fprintf(stderr, "kernel_clock: timer thread creation failed\n");
    _exit(1);
}

/* The worker stack slices, as xbox_runtime.c hands them out. */
static volatile LONG s_slots;
int xbox_worker_stack_alloc(void)
{
    int i;
    taken_here();
    if (s_no_stack)
        return -1;
    for (i = 0; i < XBOX_WORKER_STACK_COUNT; i++) {
        LONG bit = 1L << i;
        if (!(__atomic_fetch_or(&s_slots, bit, __ATOMIC_ACQ_REL) & bit))
            return i;
    }
    return -1;
}

void xbox_worker_stack_free(int slot)
{
    __atomic_fetch_and(&s_slots, ~(1L << slot), __ATOMIC_ACQ_REL);
}

/* The slice the calling thread tells the kernel it runs on (kernel_thread.c's,
 * for the [MEM] stacks line), checked by the timer's DPC. */
static RECOMP_TLS uint32_t s_on_worker_stack;
void xbox_thread_on_worker_stack(uint32_t top) { s_on_worker_stack = top; }

/* The timer thread's other work, each pass. */
static volatile LONG s_passes;
void kernel_vblank_tick(void) { __atomic_add_fetch(&s_passes, 1, __ATOMIC_RELAXED); }
void kernel_pgraph_tick(void) { }
void kernel_apu_tick(void) { }
void kernel_cvfs_watch(void) { }
void kernel_drain_dpcs(void) { }
void xbox_kernel_thread_report(void) { }

/* What a timer that fires does: its object signalled, its DPC run. */
static volatile LONG s_signalled, s_dpc_runs, s_dpc2_runs, s_dpc_on_its_stack;
static volatile uint32_t s_dpc_va;
uint32_t xbox_dispatcher_signal(uint32_t va)
{
    if (va == TIMER)
        __atomic_add_fetch(&s_signalled, 1, __ATOMIC_RELAXED);
    return 0;
}
int kernel_run_dpc(uint32_t dpc_va, uint32_t arg1, uint32_t arg2)
{
    (void)arg1; (void)arg2;
    if (dpc_va == DPC2) {
        __atomic_add_fetch(&s_dpc2_runs, 1, __ATOMIC_RELEASE);
        return 1;
    }
    __atomic_store_n(&s_dpc_va, dpc_va, __ATOMIC_RELAXED);
    __atomic_store_n(&s_dpc_on_its_stack, s_on_worker_stack && s_on_worker_stack == g_esp,
                     __ATOMIC_RELAXED);
    __atomic_add_fetch(&s_dpc_runs, 1, __ATOMIC_RELEASE);
    return 1;
}

static int s_failures;

static void fail(const char *what)
{
    if (s_failures++ < 5)
        printf("kernel_clock: %s\n", what);
    fflush(stdout);
}

static uint32_t tick_count(void)
{
    return __atomic_load_n(&BRIDGE_MEM32(XBOX_KERNEL_DATA_BASE + KDATA_TICK_COUNT),
                           __ATOMIC_RELAXED);
}

/* A bridge's arguments on the guest stack, as the dispatcher passes them. */
static void call_bridge(void (*bridge)(void), const uint32_t *args, int n)
{
    int i;
    g_esp -= (uint32_t)n * 4;
    for (i = 0; i < n; i++) BRIDGE_MEM32(g_esp + (uint32_t)i * 4) = args[i];
    bridge();
    g_esp += (uint32_t)n * 4;
}

/* 1: the clock moves on its own. Watched until it has moved often enough to
 * test anything, not for a fixed time: how often the thread comes round
 * depends on the machine and how busy it is. */
static void the_clock_moves(int timing)
{
    uint32_t last = tick_count(), now_tick;
    long long start = (long long)GetTickCount64(), now, behind, most_behind = 0;
    long long last_move = start, step, largest_step = 0;
    int moves = 0;

    kernel_timer_start();
    if (__atomic_load_n(&s_tibs, __ATOMIC_RELAXED) != 1)
        fail("the timer thread's TIB was not taken before the thread started");
    while ((now = (long long)GetTickCount64()) - start < MAX_MS && moves < ENOUGH_MOVES) {
        Sleep(POLL_MS);
        now_tick = tick_count();
        now = (long long)GetTickCount64();
        if (now_tick != last) {
            moves++;
            step = now - last_move;
            if (step > largest_step) largest_step = step;
            last_move = now;
            last = now_tick;
        }
        /* How far the clock is behind the host's, as the guest would see it
         * now. The host clock is read after the guest's, so never behind. */
        behind = (long long)(uint32_t)((uint32_t)now - now_tick);
        if (moves && behind > most_behind) most_behind = behind;
        /* The thread has come round often enough to have moved it. */
        if (!moves && __atomic_load_n(&s_passes, __ATOMIC_RELAXED) >= ENOUGH_MOVES)
            break;
    }
    printf("kernel_clock: KeTickCount moved %d times in %lld ms, its largest step "
           "%lld ms, at most %lld ms behind the host's clock; %ld timer thread passes\n",
           moves, now - start, largest_step, most_behind,
           (long)__atomic_load_n(&s_passes, __ATOMIC_RELAXED));
    if (!moves)
        fail("KeTickCount never moved: nothing on the timer thread moves it");
    else if (moves < ENOUGH_MOVES)
        fail("KeTickCount moved too seldom to test anything");
    if (timing && most_behind > MAX_BEHIND_MS)
        fail("KeTickCount fell behind the host's clock");
    if (timing && largest_step > MAX_BEHIND_MS)
        fail("KeTickCount stood still");
}

/* 2: a timer set with KeSetTimer fires its DPC, once, after its due time. */
static void a_timer_fires(void)
{
    /* KeSetTimer(Timer, DueTime, Dpc): DueTime a LARGE_INTEGER, negative for
     * a time relative to now, in 100 ns units. */
    long long due = -(long long)TIMER_DUE_MS * 10000;
    const uint32_t init[] = { TIMER, 0 };
    const uint32_t set[] = { TIMER, (uint32_t)due, (uint32_t)((unsigned long long)due >> 32), DPC };
    long long t0, fired = -1;
    long runs, signalled;
    uint32_t dpc_va;

    call_bridge(bridge_KeInitializeTimerEx, init, 2);
    t0 = (long long)GetTickCount64();
    call_bridge(bridge_KeSetTimer, set, 4);
    if (g_eax != 0)
        fail("KeSetTimer said a timer never set was already set");
    while ((long long)GetTickCount64() - t0 < MAX_MS) {
        if (__atomic_load_n(&s_dpc_runs, __ATOMIC_ACQUIRE)) {
            fired = (long long)GetTickCount64() - t0;
            break;
        }
        Sleep(POLL_MS);
    }
    Sleep(TIMER_DUE_MS * 5);   /* a one-shot timer fires once */
    /* The timer thread's counts, read as it writes them. */
    runs = __atomic_load_n(&s_dpc_runs, __ATOMIC_ACQUIRE);
    signalled = __atomic_load_n(&s_signalled, __ATOMIC_RELAXED);
    dpc_va = __atomic_load_n(&s_dpc_va, __ATOMIC_RELAXED);
    printf("kernel_clock: the timer's DPC ran %ld times, first after %lld ms "
           "(due after %d); its object signalled %ld times\n",
           runs, fired, TIMER_DUE_MS, signalled);
    if (fired < 0)
        fail("the timer's DPC never ran");
    else if (fired < TIMER_DUE_MS)
        fail("the timer's DPC ran before its due time");
    if (runs > 1)
        fail("a one-shot timer fired more than once");
    if (runs && dpc_va != DPC)
        fail("the timer ran another DPC than its own");
    if (runs && signalled != runs)
        fail("the timer's object was not signalled when it fired");
    if (runs && !__atomic_load_n(&s_dpc_on_its_stack, __ATOMIC_RELAXED))
        fail("the timer thread ran its DPC on a stack the kernel wasn't told of");
}

/* 3: KeCancelTimer stops a timer that is set, says whether it was, and
 * leaves the game's KTIMER as it was. The bytes past its Type are the game's
 * (on the console, its kernel's list entry is at +24): filled here, so that a
 * cancel that reads them as anything else shows. */
static void a_timer_is_cancelled(void)
{
    long long due = -(long long)TIMER2_DUE_MS * 10000;
    const uint32_t init[] = { TIMER2, 0 };
    const uint32_t set[] = { TIMER2, (uint32_t)due, (uint32_t)((unsigned long long)due >> 32), DPC2 };
    const uint32_t cancel[] = { TIMER2 };
    uint8_t before[40];
    uint32_t first, second;
    int i;

    call_bridge(bridge_KeInitializeTimerEx, init, 2);
    for (i = 4; i < 40; i++)
        BRIDGE_MEM8(TIMER2 + (uint32_t)i) = (uint8_t)(0xA0 + i);
    memcpy(before, XBOX_TO_NATIVE(TIMER2), sizeof before);
    call_bridge(bridge_KeSetTimer, set, 4);
    call_bridge(bridge_KeCancelTimer, cancel, 1);
    first = g_eax;
    call_bridge(bridge_KeCancelTimer, cancel, 1);
    second = g_eax;
    Sleep(TIMER2_DUE_MS * 5);
    printf("kernel_clock: KeCancelTimer said %u for a set timer and %u for it "
           "cancelled; its DPC ran %ld times after\n", first, second,
           (long)__atomic_load_n(&s_dpc2_runs, __ATOMIC_ACQUIRE));
    if (first != 1)
        fail("KeCancelTimer did not say a set timer was set");
    if (second != 0)
        fail("KeCancelTimer said a cancelled timer was still set");
    if (__atomic_load_n(&s_dpc2_runs, __ATOMIC_ACQUIRE))
        fail("a cancelled timer still ran its DPC");
    if (memcmp(before, XBOX_TO_NATIVE(TIMER2), sizeof before))
        fail("KeCancelTimer changed the game's KTIMER");
}

/* 4: a timer at guest address 0, a pointer gone wrong in the game, is
 * turned away, and nothing is written there. run.py looks for the [CHECK]
 * line. */
static void a_null_timer_is_turned_away(void)
{
    const uint32_t init[] = { 0, 0 };
    uint8_t before[40];
    int i;

    for (i = 0; i < 40; i++) s_guest[i] = (uint8_t)(0x50 + i);
    memcpy(before, s_guest, sizeof before);
    call_bridge(bridge_KeInitializeTimerEx, init, 2);
    if (memcmp(before, s_guest, sizeof before))
        fail("KeInitializeTimerEx wrote a timer at guest address 0");
}

/* 5, run.py's `no-stack` and `no-tib` runs: a timer thread with no worker
 * stack, or no TIB, doesn't start. kernel_timer_start says so (run.py counts
 * the line), and a second call says nothing more: the clock stands still,
 * and a timer set never fires. */
static void the_timer_thread_cannot_start(void)
{
    /* Main already owns a slice. Failed startup must leave it alone. */
    const LONG before = __atomic_load_n(&s_slots, __ATOMIC_RELAXED);
    long long due = -(long long)TIMER_DUE_MS * 10000;
    const uint32_t init[] = { TIMER, 0 };
    const uint32_t set[] = { TIMER, (uint32_t)due, (uint32_t)((unsigned long long)due >> 32), DPC };
    long passes, runs;
    uint32_t tick;

    kernel_timer_start();
    kernel_timer_start();
    call_bridge(bridge_KeInitializeTimerEx, init, 2);
    call_bridge(bridge_KeSetTimer, set, 4);
    Sleep(TIMER_DUE_MS * 10);
    passes = __atomic_load_n(&s_passes, __ATOMIC_RELAXED);
    runs = __atomic_load_n(&s_dpc_runs, __ATOMIC_ACQUIRE);
    tick = tick_count();
    printf("kernel_clock: with no %s, %ld timer thread passes in %d ms, "
           "KeTickCount %u, a timer's DPC run %ld times\n",
           s_no_stack ? "worker stack" : "TIB", passes, TIMER_DUE_MS * 10,
           tick, runs);
    if (passes)
        fail("the timer thread ran with nothing to run on");
    if (__atomic_load_n(&s_slots, __ATOMIC_RELAXED) != before)
        fail("failed timer startup changed the occupied worker slices");
    if (tick)
        fail("KeTickCount moved with no timer thread");
    if (runs)
        fail("a timer fired with no timer thread");
}

int main(int argc, char **argv)
{
    /* Under the thread sanitizer (tests/run_all.py --tsan) the checks of
     * time are left out, as the sanitizer slows every thread. */
    const char *sanitizer = getenv("TEST_SANITIZER");
    const char *mode = argc > 1 ? argv[1] : NULL;
    int slot;

    if (mode && strcmp(mode, "no-stack") && strcmp(mode, "no-tib")) {
        printf("kernel_clock: no run named %s: give no-stack, no-tib or nothing\n", mode);
        return 2;
    }

    s_main_thread = GetCurrentThreadId();
    s_guest = calloc(1, GUEST_BYTES);
    if (!s_guest) return 2;
    g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)s_guest;
    slot = xbox_worker_stack_alloc();
    g_esp = XBOX_WORKER_STACK_TOP(slot);

    if (mode) {
        /* Refused only now: main's own stack is taken above. */
        s_no_stack = !strcmp(mode, "no-stack");
        s_no_tib = !s_no_stack;
        the_timer_thread_cannot_start();
    } else {
        the_clock_moves(!(sanitizer && *sanitizer));
        a_timer_fires();
        a_timer_is_cancelled();
        a_null_timer_is_turned_away();
    }
    if (__atomic_load_n(&s_taken_elsewhere, __ATOMIC_RELAXED))
        fail("the timer thread took its own stack or TIB: kernel_timer_start "
             "must, before it starts, so its lines in the log come in order");

    /* The timer thread runs on, as it does until the engine exits. */
#ifdef TEST_COVERAGE
    /* _exit() skips the exit handlers, and GCC writes the line counts from
     * one, so they are written first. */
    __gcov_dump();
#endif
    if (s_failures) {
        printf("kernel_clock%s%s: %d failures\n", mode ? " " : "", mode ? mode : "",
               s_failures);
        fflush(stdout);
        _exit(1);
    }
    printf("kernel_clock%s%s: all cases pass\n", mode ? " " : "", mode ? mode : "");
    fflush(stdout);
    _exit(0);
}
