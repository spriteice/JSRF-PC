/*
 * kernel_thread.c - Xbox Threading Subsystem
 *
 * Implements Xbox thread creation, termination, delays, and priority
 * management using Win32 threading APIs.
 *
 * Xbox threading model:
 *   - PsCreateSystemThreadEx creates kernel-mode threads (→ CreateThread)
 *   - Thread start routines are __stdcall with a single PVOID context
 *   - Time intervals use NT 100-nanosecond units (negative = relative)
 *   - Thread priorities use NT KPRIORITY increments
 *
 * The exports' bridges are here too, each beside the function it calls:
 * kernel_bridge.c routes the game's kernel calls to them, and
 * kernel_bridge.h declares them under this file.
 */

#include "kernel.h"
#include "xbox_memory_layout.h"   /* XBOX_WORKER_STACK_* + worker-stack decls */
#include <stdio.h>
#include "platform/recomp_log.h"
#include "platform/switches.h"
#include <stdlib.h>
#include "kernel_bridge.h"

/* ============================================================================
 * KeDelayExecutionThread
 *
 * Delays the current thread. The interval uses NT 100-nanosecond units:
 *   - Negative values = relative delay (most common)
 *   - Positive values = absolute time (rare)
 *   - Zero = yield
 *
 * Maps to: SleepEx (for alertable waits) or Sleep
 * ============================================================================ */

NTSTATUS __stdcall xbox_KeDelayExecutionThread(
    KPROCESSOR_MODE WaitMode,
    BOOLEAN Alertable,
    PLARGE_INTEGER Interval)
{
    DWORD ms;

    (void)WaitMode;

    if (!Interval)
        return STATUS_INVALID_PARAMETER;

    if (Interval->QuadPart == 0) {
        /* Zero interval = yield the thread's time slice */
        xbox_kernel_call_waited(0);
        SwitchToThread();
        return STATUS_SUCCESS;
    }

    if (Interval->QuadPart < 0) {
        /* Negative = relative time in 100ns units. Convert to milliseconds. */
        LONGLONG relative_100ns = -Interval->QuadPart;
        ms = (DWORD)(relative_100ns / 10000);
        /* Ensure at least 1ms for very short intervals */
        if (ms == 0 && relative_100ns > 0)
            ms = 1;
    } else {
        /* Positive = absolute time. Calculate relative delay from now. */
        LARGE_INTEGER now;
        GetSystemTimeAsFileTime((LPFILETIME)&now);
        LONGLONG diff = Interval->QuadPart - now.QuadPart;
        if (diff <= 0) {
            xbox_kernel_call_waited(0);
            return STATUS_SUCCESS; /* Already past */
        }
        ms = (DWORD)(diff / 10000);
    }
    xbox_kernel_call_waited(1);

    if (Alertable) {
        DWORD result = SleepEx(ms, TRUE);
        if (result == WAIT_IO_COMPLETION)
            return STATUS_ALERTED;
    } else {
        Sleep(ms);
    }

    return STATUS_SUCCESS;
}

/* ============================================================================
 * Thread Priority
 *
 * Xbox uses NT KPRIORITY base priority increments relative to the process.
 * We map these to Win32 thread priority levels.
 * ============================================================================ */

/*
 * Map Xbox priority increment to Win32 priority level.
 * Xbox base priorities typically range from -2 to +2 for game threads.
 */
static int xbox_priority_to_win32(LONG increment)
{
    if (increment <= -15)       return THREAD_PRIORITY_IDLE;
    else if (increment <= -2)   return THREAD_PRIORITY_LOWEST;
    else if (increment == -1)   return THREAD_PRIORITY_BELOW_NORMAL;
    else if (increment == 0)    return THREAD_PRIORITY_NORMAL;
    else if (increment == 1)    return THREAD_PRIORITY_ABOVE_NORMAL;
    else if (increment <= 2)    return THREAD_PRIORITY_HIGHEST;
    else                        return THREAD_PRIORITY_TIME_CRITICAL;
}

static LONG win32_priority_to_xbox(int priority)
{
    switch (priority) {
        case THREAD_PRIORITY_IDLE:          return -15;
        case THREAD_PRIORITY_LOWEST:        return -2;
        case THREAD_PRIORITY_BELOW_NORMAL:  return -1;
        case THREAD_PRIORITY_NORMAL:        return 0;
        case THREAD_PRIORITY_ABOVE_NORMAL:  return 1;
        case THREAD_PRIORITY_HIGHEST:       return 2;
        case THREAD_PRIORITY_TIME_CRITICAL: return 15;
        default:                            return 0;
    }
}

/*
 * On Windows the priorities the title asks for are kept, not applied.
 *
 * They were applied, and Windows is the only host where that did anything:
 * elsewhere SetThreadPriority is win32_compat's, which only remembers the
 * number. JSRF gives CRI's ADX worker THREAD_PRIORITY_IDLE, and that thread
 * reads and decodes the music stream. On the console an idle thread runs
 * whenever the others wait -- which is half of every frame. On a Windows PC
 * it runs only when no normal-priority thread anywhere wants the core it is
 * on (the game's own threads, the browser, the overlay), so under load it
 * was starved and the music ran dry: audio stutter on Windows alone. The
 * title's other requests were real there as well: HIGHEST and ABOVE_NORMAL
 * for three of its threads, and one thread raising itself to TIME_CRITICAL
 * and back some fifty times a second.
 *
 * So Windows now does what the Mac and Linux builds always did: every guest
 * thread runs at normal priority, and the title reads back what it set.
 */
#if defined(_WIN32)
#define GUEST_PRIO_SLOTS 256
static struct { DWORD tid; int prio; } g_guest_prio[GUEST_PRIO_SLOTS];
static SRWLOCK g_guest_prio_lock = SRWLOCK_INIT;

static int guest_priority_get(HANDLE h)
{
    DWORD tid = GetThreadId(h);
    int i, p = THREAD_PRIORITY_NORMAL;
    AcquireSRWLockShared(&g_guest_prio_lock);
    for (i = 0; i < GUEST_PRIO_SLOTS; i++)
        if (g_guest_prio[i].tid == tid) { p = g_guest_prio[i].prio; break; }
    ReleaseSRWLockShared(&g_guest_prio_lock);
    return p;
}

static void guest_priority_set(HANDLE h, int prio)
{
    DWORD tid = GetThreadId(h);
    int i, free_slot = -1;
    if (!tid) return;
    AcquireSRWLockExclusive(&g_guest_prio_lock);
    for (i = 0; i < GUEST_PRIO_SLOTS; i++) {
        if (g_guest_prio[i].tid == tid) { g_guest_prio[i].prio = prio; free_slot = -2; break; }
        if (!g_guest_prio[i].tid && free_slot == -1) free_slot = i;
    }
    if (free_slot >= 0) { g_guest_prio[free_slot].tid = tid; g_guest_prio[free_slot].prio = prio; }
    ReleaseSRWLockExclusive(&g_guest_prio_lock);
}
#else
static int  guest_priority_get(HANDLE h)           { return GetThreadPriority(h); }
static void guest_priority_set(HANDLE h, int prio) { SetThreadPriority(h, prio); }
#endif

/* The priority the title gave a thread (the guest lock asks it). */
int xbox_thread_guest_priority(HANDLE h) { return guest_priority_get(h); }

/* Whether h is the calling thread: by the pseudo-handle, the handle the thread
 * was created with, or a duplicate. A suspend of the calling thread blocks it
 * and any other suspend does not, so this decides whether NtSuspendThread
 * gives the guest lock up (bridge_NtSuspendThread). CRI's idle worker suspends itself
 * through its own handle, not the pseudo-handle, so the handle's value cannot
 * decide it.
 *
 * Windows: by thread id, as guest_priority_get does. Elsewhere every handle to
 * a thread is that thread's one object in win32_compat.c (DuplicateHandle hands
 * back the same one), and GetCurrentThread returns it. */
int xbox_thread_is_current(HANDLE h)
{
    if (!h) return 0;
#if defined(_WIN32)
    return GetThreadId(h) == GetCurrentThreadId();
#else
    return h == GetCurrentThread();
#endif
}

LONG __stdcall xbox_KeSetBasePriorityThread(PVOID Thread, LONG Increment)
{
    HANDLE hThread = (HANDLE)Thread;
    LONG previous;

    /* Get previous priority before setting new one */
    int prev_win32 = guest_priority_get(hThread);
    previous = win32_priority_to_xbox(prev_win32);

    int new_win32 = xbox_priority_to_win32(Increment);
    guest_priority_set(hThread, new_win32);

    xbox_log(XBOX_LOG_DEBUG, XBOX_LOG_THREAD,
        "KeSetBasePriorityThread: thread=%p, increment=%d (win32=%d), prev=%d",
        Thread, Increment, new_win32, previous);

    return previous;
}

LONG __stdcall xbox_KeQueryBasePriorityThread(PVOID Thread)
{
    HANDLE hThread = (HANDLE)Thread;
    int win32_priority = guest_priority_get(hThread);
    return win32_priority_to_xbox(win32_priority);
}

/* ============================================================================
 * KeAlertThread
 *
 * Sends an alert to a thread, which can wake it from an alertable wait.
 * On Xbox, this sets the alerted flag on the thread object.
 * We approximate this with QueueUserAPC using a no-op APC routine.
 * ============================================================================ */

static VOID CALLBACK xbox_alert_apc(ULONG_PTR dwParam)
{
    (void)dwParam;
    /* No-op - the purpose is just to wake the thread from alertable wait */
}

NTSTATUS __stdcall xbox_KeAlertThread(PVOID Thread, KPROCESSOR_MODE AlertMode)
{
    HANDLE hThread = (HANDLE)Thread;

    (void)AlertMode;

    if (!QueueUserAPC(xbox_alert_apc, hThread, 0)) {
        xbox_log(XBOX_LOG_WARN, XBOX_LOG_THREAD,
            "KeAlertThread: QueueUserAPC failed (error %u)", GetLastError());
        return STATUS_UNSUCCESSFUL;
    }

    return STATUS_SUCCESS;
}

/* ============================================================================
 * NtYieldExecution
 *
 * Yields the current thread's remaining time slice.
 * Maps directly to SwitchToThread.
 * ============================================================================ */

NTSTATUS __stdcall xbox_NtYieldExecution(void)
{
    SwitchToThread();
    return STATUS_SUCCESS;
}

/* ============================================================================
 * NtSuspendThread / NtResumeThread
 *
 * A suspend aimed at another thread is counted, and the thread carries on.
 * It stops at its next checkpoint instead (xbox_thread_suspend_checkpoint,
 * which the guest lock's time-slice check calls on entry to recompiled
 * functions), with the guest lock given up and nothing of ours held. A
 * thread that suspends itself stops for real, as it always did: that blocks
 * only the caller, and CRI's idle worker parks that way. Linux has always
 * done this (SuspendThread in src/platform/win32_compat.c), and since this
 * change Windows does too.
 *
 * Windows' own SuspendThread stops a thread wherever it is, and a guest
 * thread runs host code of ours that holds host locks: the guest heap's, the
 * C runtime's, and Windows' own while a thread starts. CRI's unlock suspends
 * its spinner thread thousands of times a run. On a PC busy installing
 * another game, the spinner hadn't finished starting when CRI's first unlock
 * came, and the suspend caught it allocating its TIB, holding the guest
 * heap's lock. The main thread's next allocation waited for that lock while
 * holding the guest lock, and only CRI's next lock, which needs the guest
 * lock, would have resumed the spinner: a black screen before the Sega logo
 * that never ended (known bug 49, GitHub issue 2).
 *
 * CRI's spinner runs natively and reaches no checkpoint, so it carries on
 * through CRI's holds, sleeping 2 ms a turn and counting a counter nothing
 * reads (port/overrides/runtime.c). It did that on Linux all along. On Linux
 * RECOMP_SUSPEND_REAL=1 stops the thread where it is, by a signal
 * (src/platform/win32_compat.c); Windows has no way back to its own
 * SuspendThread for another thread.
 * ============================================================================ */

#if defined(_WIN32)
/* Each thread with a counted suspend outstanding: its id, how many, and
 * whether it is stopped at a checkpoint. A slot is free when tid is 0, and is
 * freed when the count comes back to 0 or the thread ends. */
#define SUSPEND_SLOTS 64
static struct { DWORD tid; LONG count; int parked; } g_suspended[SUSPEND_SLOTS];
static SRWLOCK g_suspended_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE g_suspended_resumed = CONDITION_VARIABLE_INIT;
/* The counts' sum, read without the lock: while it is 0 a checkpoint costs a
 * load. */
static volatile LONG g_suspended_total;

/* The slot of thread tid (0: a free slot), or -1. With the lock held. */
static int suspended_slot(DWORD tid)
{
    int i;
    for (i = 0; i < SUSPEND_SLOTS; i++)
        if (g_suspended[i].tid == tid) return i;
    return -1;
}

/* Count a suspend of h, with the count before it in *prev. 0 when it is not
 * counted, and SuspendThread takes it: a handle that isn't a thread's (where
 * it fails, as it always did), a thread that has ended (with nothing left to
 * stop, and whose id Windows may give to a new thread), and a full table. */
static int suspend_count_up(HANDLE h, DWORD *prev)
{
    DWORD tid = GetThreadId(h);
    int i;
    if (!tid || WaitForSingleObject(h, 0) == WAIT_OBJECT_0) return 0;
    AcquireSRWLockExclusive(&g_suspended_lock);
    i = suspended_slot(tid);
    if (i < 0) i = suspended_slot(0);
    if (i >= 0) {
        g_suspended[i].tid = tid;
        *prev = (DWORD)g_suspended[i].count++;
        InterlockedIncrement(&g_suspended_total);
    }
    ReleaseSRWLockExclusive(&g_suspended_lock);
    if (i < 0) {
        static int said;
        if (!said++)
            recomp_log_i(RL_INFO, THREAD, " %d threads suspended by others at once:"
                            " this one is stopped where it is\n", SUSPEND_SLOTS);
    }
    return i >= 0;
}

/* Take back a counted suspend of h, with the count before it in *prev. 0
 * when h has none, and ResumeThread takes it: a thread that suspended
 * itself. */
static int suspend_count_down(HANDLE h, DWORD *prev)
{
    DWORD tid = GetThreadId(h);
    int i, counted = 0;
    if (!tid) return 0;
    AcquireSRWLockExclusive(&g_suspended_lock);
    i = suspended_slot(tid);
    if (i >= 0 && g_suspended[i].count > 0) {
        counted = 1;
        *prev = (DWORD)g_suspended[i].count--;
        InterlockedDecrement(&g_suspended_total);
        if (g_suspended[i].count == 0) {
            if (!g_suspended[i].parked) g_suspended[i].tid = 0;   /* else it frees it */
            WakeAllConditionVariable(&g_suspended_resumed);
        }
    }
    ReleaseSRWLockExclusive(&g_suspended_lock);
    return counted;
}

static DWORD suspend_thread(HANDLE h)
{
    DWORD prev;
    if (!xbox_thread_is_current(h) && suspend_count_up(h, &prev))
        return prev;
    return SuspendThread(h);
}

static DWORD resume_thread(HANDLE h)
{
    DWORD prev;
    if (suspend_count_down(h, &prev)) return prev;
    return ResumeThread(h);
}

int xbox_thread_suspend_pending(void)
{
    DWORD tid;
    int i, pending;
    if (!g_suspended_total) return 0;
    tid = GetCurrentThreadId();
    AcquireSRWLockShared(&g_suspended_lock);
    i = suspended_slot(tid);
    pending = i >= 0 && g_suspended[i].count > 0 && !g_suspended[i].parked;
    ReleaseSRWLockShared(&g_suspended_lock);
    return pending;
}

void xbox_thread_suspend_checkpoint(void)
{
    DWORD tid = GetCurrentThreadId();
    int i;
    AcquireSRWLockExclusive(&g_suspended_lock);
    i = suspended_slot(tid);
    if (i >= 0 && g_suspended[i].count > 0) {
        static int said;
        if (!said++)
            recomp_log_i(RL_INFO, THREAD, " thread %lu, suspended by another thread, "
                            "has stopped at a checkpoint (said once)\n",
                    (unsigned long)tid);
        g_suspended[i].parked = 1;
        while (g_suspended[i].count > 0)
            SleepConditionVariableSRW(&g_suspended_resumed, &g_suspended_lock,
                                      INFINITE, 0);
        g_suspended[i].parked = 0;
        g_suspended[i].tid = 0;
    }
    ReleaseSRWLockExclusive(&g_suspended_lock);
}

void xbox_thread_suspend_forget(void)
{
    DWORD tid = GetCurrentThreadId();
    int i;
    AcquireSRWLockExclusive(&g_suspended_lock);
    i = suspended_slot(tid);
    if (i >= 0) {
        InterlockedExchangeAdd(&g_suspended_total, -g_suspended[i].count);
        g_suspended[i].count = 0;
        g_suspended[i].tid = 0;
    }
    ReleaseSRWLockExclusive(&g_suspended_lock);
}
#else
/* win32_compat.c's, which count a suspend of another thread themselves.
 * Weak, as a build without them links. */
extern int  w32_suspend_pending(void)    __attribute__((weak));
extern void w32_suspend_checkpoint(void) __attribute__((weak));
static DWORD suspend_thread(HANDLE h) { return SuspendThread(h); }
static DWORD resume_thread(HANDLE h)  { return ResumeThread(h); }
int  xbox_thread_suspend_pending(void)    { return w32_suspend_pending && w32_suspend_pending(); }
void xbox_thread_suspend_checkpoint(void) { if (w32_suspend_checkpoint) w32_suspend_checkpoint(); }
void xbox_thread_suspend_forget(void)     { }
#endif

NTSTATUS __stdcall xbox_NtSuspendThread(
    HANDLE ThreadHandle,
    PULONG PreviousSuspendCount)
{
    DWORD prev;

    /*
     * SuspendThread returns the previous suspend count, or (DWORD)-1 on
     * failure. The Xbox call reports that count through an out-parameter, so
     * the two are not interchangeable: -1 must become an error status rather
     * than a suspend count of 0xFFFFFFFF.
     */
    prev = suspend_thread(ThreadHandle);
    if (prev == (DWORD)-1) {
        xbox_log(XBOX_LOG_ERROR, XBOX_LOG_THREAD,
            "NtSuspendThread: SuspendThread failed (error %u)", GetLastError());
        return STATUS_UNSUCCESSFUL;
    }

    if (PreviousSuspendCount)
        *PreviousSuspendCount = (ULONG)prev;

    xbox_log(XBOX_LOG_DEBUG, XBOX_LOG_THREAD,
        "NtSuspendThread: thread=%p previous_count=%u", ThreadHandle, prev);

    return STATUS_SUCCESS;
}

NTSTATUS __stdcall xbox_NtResumeThread(
    HANDLE ThreadHandle,
    PULONG PreviousSuspendCount)
{
    DWORD prev;

    /* Mirror of NtSuspendThread: (DWORD)-1 is failure, not a count. */
    prev = resume_thread(ThreadHandle);
    if (prev == (DWORD)-1) {
        xbox_log(XBOX_LOG_ERROR, XBOX_LOG_THREAD,
            "NtResumeThread: ResumeThread failed (error %u)", GetLastError());
        return STATUS_UNSUCCESSFUL;
    }

    if (PreviousSuspendCount)
        *PreviousSuspendCount = (ULONG)prev;

    xbox_log(XBOX_LOG_DEBUG, XBOX_LOG_THREAD,
        "NtResumeThread: thread=%p previous_count=%u", ThreadHandle, prev);

    return STATUS_SUCCESS;
}


/* ================================================================
 * Worker stack slices + game-thread tracking (host-tick-driven titles)
 * ================================================================
 *
 * Ported from the Burnout 3 fork as the runtimes reunite. A host-driven title
 * returns from its entry after spawning an init thread and expects the host's
 * own thread to drive the per-frame tick; to call recompiled code from there it
 * needs a guest stack, which a worker slice provides. Additive: a default-model
 * title never calls any of this, so it is inert for Halo, Crimson Skies, etc.
 * See docs/technical/burnout3-reunification.md in sp00nznet/xboxrecomp, and
 * XBOX_WORKER_STACK_* in xbox_memory_layout.h.
 */

/* The game's own thread, kept so a wedged boot can be inspected from the host
 * watchdog. Set when a title's game thread is spawned; NULL under the default
 * inline model, where there is no separate thread to sample. */
static HANDLE g_game_thread = NULL;

void  xbox_set_game_thread(void *h) { g_game_thread = (HANDLE)h; }
void *xbox_thread_debug_handle(void) { return (void *)g_game_thread; }

/* One bit per worker stack slice. Interlocked because a host-driven title can
 * allocate a slice from the host thread while recompiled code allocates one for
 * a spawned worker, so the allocator itself must be thread-safe. */
static volatile LONG g_worker_stack_used[XBOX_WORKER_STACK_COUNT];

int xbox_worker_stack_alloc(void)
{
    int i;
    for (i = 0; i < XBOX_WORKER_STACK_COUNT; i++) {
        if (InterlockedCompareExchange(&g_worker_stack_used[i], 1, 0) == 0)
            return i;
    }
    return -1;  /* all slices in use */
}

void xbox_worker_stack_free(int slot)
{
    if (slot >= 0 && slot < XBOX_WORKER_STACK_COUNT)
        InterlockedExchange(&g_worker_stack_used[slot], 0);
}

/* ── PsCreateSystemThreadEx (ordinal 255) ────────────────
 * NTSTATUS PsCreateSystemThreadEx(
 *   PHANDLE ThreadHandle,      // arg0: Xbox VA → pointer
 *   ULONG ThreadExtraSize,     // arg1: value
 *   ULONG KernelStackSize,     // arg2: value
 *   ULONG TlsDataSize,         // arg3: value
 *   PULONG ThreadId,           // arg4: Xbox VA → pointer (can be NULL)
 *   PVOID StartContext1,       // arg5: Xbox VA → opaque
 *   PVOID StartContext2,       // arg6: Xbox VA → opaque
 *   BOOLEAN CreateSuspended,   // arg7: value
 *   BOOLEAN DebugStack,        // arg8: value
 *   PXBOX_SYSTEM_ROUTINE StartRoutine  // arg9: Xbox function pointer
 * )
 *
 * For static recompilation, we don't create a real thread.
 * Instead we call the StartRoutine synchronously via RECOMP_ICALL.
 * This is correct because on Xbox, the entry point creates a system
 * thread and returns, and the thread runs the actual game.
 */
static int g_thread_call_count = 0;

/* Thread entry shim. Sets up the new thread's own simulated stack, pushes the
 * two Xbox start-context arguments plus the dummy return address the callee's
 * `ret` consumes, and runs. */
/* Set on threads this bridge spawned; see PsTerminateSystemThread. */
static RECOMP_TLS int g_is_spawned_thread = 0;

/* This thread's simulated stack, so both exits can give it back. Thread-local
 * for the obvious reason, and needed at all because the common exit is
 * ExitThread from PsTerminateSystemThread -- bridge_thread_main's own return
 * path is the rare one. */
static RECOMP_TLS uint32_t g_thread_stack_top = 0;

/* A worker slice's top (XBOX_WORKER_STACK_*), on a host thread that runs the
 * game's code on one: the kernel timer thread, for its life, and the OHCI
 * controller's, for each interrupt it raises. Neither is a thread this bridge
 * spawned, so neither has g_thread_stack_top, and both were taken for the
 * main thread: the [MEM] stacks line measured them from the main stack's top,
 * and gave where their slices sit (7936 and 7680 of 8192 KB) as how deep
 * they had gone. */
static RECOMP_TLS uint32_t t_worker_stack_top;
void xbox_thread_on_worker_stack(uint32_t top) { t_worker_stack_top = top; }

/* 0 for the main thread, and for a host thread that runs none of the game's
 * code. */
uint32_t xbox_current_thread_stack_top(void)
{
    return g_thread_stack_top ? g_thread_stack_top : t_worker_stack_top;
}

/* The guest stack the calling thread runs the game's code on, by its top,
 * and its size: a spawned thread's own, a worker slice, or the main
 * thread's. */
uint32_t thread_guest_stack(uint32_t *size)
{
    if (g_thread_stack_top) {
        *size = xbox_ThreadStackSize();
        return g_thread_stack_top;
    }
    if (t_worker_stack_top) {
        *size = XBOX_WORKER_STACK_SIZE;
        return t_worker_stack_top;
    }
    *size = XBOX_STACK_SIZE;
    return XBOX_STACK_TOP;
}

struct bridge_thread_start {
    recomp_func_t fn;
    uint32_t routine;   /* fn's guest address, for the [THREADS] report */
    uint32_t ctx1, ctx2, stack_top;
    uint32_t tib;       /* zero keeps the default XBOX_TIB_MAIN */
};


static void bridge_run_thread_inline(recomp_func_t fn, uint32_t ctx1,
                                     uint32_t ctx2)
{
    g_esp -= 4; BRIDGE_MEM32(g_esp) = ctx2;
    g_esp -= 4; BRIDGE_MEM32(g_esp) = ctx1;
    g_esp -= 4; BRIDGE_MEM32(g_esp) = 0;
    g_seh_ebp = g_esp;
    fn();
    g_esp += 12;
}


static DWORD WINAPI bridge_thread_main(LPVOID param)
{
    struct bridge_thread_start *s = (struct bridge_thread_start *)param;
    recomp_func_t fn = s->fn;
    uint32_t ctx1 = s->ctx1, ctx2 = s->ctx2;

    /* In the [THREADS] report from now, as starting, not from its first
     * kernel call: a thread stuck before that was missing from it. */
    kthread_starting(s->routine, s->ctx1);

    /* Own register set (RECOMP_TLS), own simulated stack -- and own TIB.
     *
     * The TIB carries the SEH chain head and, through fs:[4], the CRT's
     * per-thread data. Sharing one made "which thread am I" a single answer
     * for every thread, which is how two of them ended up inside _lock() each
     * holding the lock the other wanted. */
    g_is_spawned_thread = 1;
    g_esp = s->stack_top;
    g_thread_stack_top = s->stack_top;
    if (s->tib)
        g_fs_base = s->tib;
    else
        recomp_log_i(RL_WARN, KERNEL, " worker thread has no TIB of its own;"
                   " it shares the main thread's\n");
    free(s);

    xbox_guest_lock_acquire();
    bridge_run_thread_inline(fn, ctx1, ctx2);
    xbox_guest_lock_release();

    recomp_log_i(RL_INFO, KERNEL, " worker thread returned (eax=0x%08X)\n", g_eax);
    /* The routine returned instead of calling PsTerminateSystemThread; the
     * stack is still ours to give back. */
    xbox_FreeThreadStack(g_thread_stack_top);
    g_thread_stack_top = 0;
    xbox_thread_suspend_forget();
    return 0;
}

static HANDLE bridge_spawn_thread(recomp_func_t fn, uint32_t routine,
                                  uint32_t ctx1, uint32_t ctx2,
                                  uint32_t stack_top, uint32_t tib)
{
    struct bridge_thread_start *s = malloc(sizeof(*s));
    HANDLE th;

    if (!s) return NULL;
    s->fn = fn; s->routine = routine;
    s->ctx1 = ctx1; s->ctx2 = ctx2; s->stack_top = stack_top;
    s->tib = tib;

    th = CreateThread(NULL, 0, bridge_thread_main, s, 0, NULL);
    if (!th) free(s);
    /* Record the game thread so a host-tick-driven title's watchdog can sample
     * it via xbox_thread_debug_handle. Harmless for default-model titles: they
     * spawn workers too, but never read it back. See kernel_thread.c. */
    else xbox_set_game_thread(th);
    return th;
}

/* Two ways a title expects its first PsCreateSystemThreadEx to behave.
 *
 * INLINE (default): the first call IS the game starting -- run the routine
 * inline, inheriting register state, and it drives its own main loop forever.
 * This is what Halo and Crimson Skies need and the historical behavior.
 *
 * SPAWN: the title's entry spawns an init thread and RETURNS, expecting the host
 * to drive the per-frame tick afterwards (Burnout 3 is tick-driven). Here the
 * first call must spawn a real thread and return, so control comes back to the
 * host. Opt in with xbox_SetThreadMode before the game starts. See
 * docs/technical/burnout3-reunification.md in sp00nznet/xboxrecomp. */
/* XBOX_THREAD_MODE_* and xbox_SetThreadMode are declared in xbox_memory_layout.h. */
static int g_thread_mode = XBOX_THREAD_MODE_INLINE;
void xbox_SetThreadMode(int mode) { g_thread_mode = mode; }

void bridge_PsCreateSystemThreadEx(void)
{
    uint32_t xbox_handle_ptr = STACK_ARG(0);
    uint32_t start_context1  = STACK_ARG(5);
    uint32_t start_context2  = STACK_ARG(6);
    uint32_t start_routine   = STACK_ARG(9);
    /* In SPAWN mode there is no privileged "first call": every thread is real,
     * so the entry can return. In INLINE mode the first call runs the game. */
    int is_first_call = (g_thread_mode == XBOX_THREAD_MODE_INLINE)
                        && (g_thread_call_count == 0);
    g_thread_call_count++;

    recomp_log_i(RL_INFO, KERNEL, " PsCreateSystemThreadEx #%d: routine=0x%08X ctx1=0x%08X ctx2=0x%08X\n",
            g_thread_call_count, start_routine, start_context1, start_context2);

    /* Write a fake handle to the output pointer */
    if (xbox_handle_ptr) {
        BRIDGE_MEM32(xbox_handle_ptr) = 0xBEEF0001;  /* fake handle */
    }

    /* Call the start routine synchronously through the recomp dispatch.
     * Xbox thread start routines receive two parameters:
     *   void ThreadRoutine(PVOID StartContext1, PVOID StartContext2)
     * We push both onto the simulated stack (right-to-left).
     *
     * First call: the game's main thread entry point. Must run synchronously
     * and inherit the current register state (this IS the game starting).
     *
     * Subsequent calls: worker threads. Must save/restore ALL global registers
     * because on real Xbox each thread has its own register set. Without this,
     * the worker clobbers the caller's g_esi, g_ebx, etc. */
    if (start_routine) {
        recomp_func_t fn = recomp_lookup(start_routine);
        if (!fn) fn = recomp_lookup_manual(start_routine);
        if (fn) {
            if (is_first_call) {
                /* Main game thread: run directly, inheriting register state */
                g_esp -= 4; BRIDGE_MEM32(g_esp) = start_context2;
                g_esp -= 4; BRIDGE_MEM32(g_esp) = start_context1;
                g_esp -= 4; BRIDGE_MEM32(g_esp) = 0;
                fn();
                g_esp += 12;
                recomp_log_i(RL_INFO, KERNEL, " PsCreateSystemThreadEx: main thread returned (g_eax=0x%08X)\n", g_eax);
            } else {
                /* Worker thread: a real one.
                 *
                 * This used to run the routine synchronously and restore the
                 * caller's registers afterwards, which is fine only for a
                 * worker that finishes. Halo's cache/file worker does not -- it
                 * blocks on an event waiting for requests, so CreateThread
                 * never returned and startup deadlocked before the main loop.
                 *
                 * Now that the register set is thread-local (RECOMP_TLS), a
                 * spawned thread gets its own, and the caller's is untouched by
                 * construction rather than by save/restore. */
                /* RECOMP_WORKERS=inline runs a title's worker routines on
                 * the calling thread instead of spawning one.
                 *
                 * Not a mode to ship a title in -- a worker that blocks
                 * waiting for requests never returns, and the caller never
                 * gets control back. It is a bisecting tool: when something
                 * only goes wrong with two guest threads running, this says so
                 * in one run, and the answer separates a concurrency bug from
                 * everything else it might have been. */
                const char *inline_workers = sw_text(SW_RECOMP_WORKERS);
                uint32_t stack_top;

                if (inline_workers && !strcmp(inline_workers, "inline")) {
                    recomp_log_i(RL_INFO, KERNEL, " RECOMP_WORKERS=inline: running "
                            "worker 0x%08X on this thread\n", start_routine);
                    bridge_run_thread_inline(fn, start_context1, start_context2);
                    return;
                }

                stack_top = xbox_AllocThreadStack();

                if (!stack_top) {
                    recomp_log_i(RL_INFO, KERNEL, " PsCreateSystemThreadEx: out of "
                            "thread stacks, running worker 0x%08X inline\n",
                            start_routine);
                    bridge_run_thread_inline(fn, start_context1, start_context2);
                } else {
                    /* Keep each stack and TIB together under the guest lock.
                     * Allocating on the child raced the next stack and shifted
                     * later guest addresses by a page (known bug 101). */
                    uint32_t tib = xbox_AllocThreadTib();

                    /* The child takes the lock: give it up for the spawn, so
                     * that the child can start. Only here: every other way
                     * through this call runs the routine on this thread. */
                    int held = xbox_guest_lock_drop();
                    HANDLE th = bridge_spawn_thread(fn, start_routine, start_context1,
                                                    start_context2, stack_top, tib);
                    xbox_guest_lock_retake(held);
                    if (!th) {
                        if (tib) xbox_HeapFree(tib, XBOX_HEAP_RUNTIME);
                        xbox_FreeThreadStack(stack_top);
                        recomp_log_i(RL_ERROR, KERNEL, " failed to spawn worker 0x%08X\n",
                                   start_routine);
                    } else {
                        recomp_log_i(RL_INFO, KERNEL, " PsCreateSystemThreadEx: spawned "
                                "worker 0x%08X (ctx=0x%08X, stack top 0x%08X)\n",
                                start_routine, start_context1, stack_top);
                        if (xbox_handle_ptr)
                            bridge_write_handle(xbox_handle_ptr, th);
                    }
                }
            }
        } else {
            recomp_log_i(RL_INFO, KERNEL, " PsCreateSystemThreadEx: start routine 0x%08X not found in dispatch!\n",
                    start_routine);
        }
    }

    g_eax = 0; /* STATUS_SUCCESS */
}

/* ── NtUserIoApcDispatcher (ordinal 232) ─────────────────── */
/*
 * The kernel side of XAPI's ReadFileEx/WriteFileEx. XAPI passes *this* as the
 * ApcRoutine to NtReadFile and puts the title's completion routine in
 * ApcContext, so the dispatcher's only job is to call it with Win32 argument
 * shape:
 *
 *   VOID CALLBACK Completion(DWORD dwErrorCode,
 *                            DWORD dwNumberOfBytesTransfered,
 *                            LPOVERLAPPED lpOverlapped)   // __stdcall, ret 12
 *
 * lpOverlapped is the IO_STATUS_BLOCK pointer: an NT OVERLAPPED begins with
 * Internal/InternalHigh, which is exactly a IO_STATUS_BLOCK, so the title's
 * OVERLAPPED and the block it handed to NtReadFile are the same address.
 * Halo's cache_files_windows completion relies on that -- it reads its own
 * field at lpOverlapped+0x10 and sets the flag the setup loop polls.
 */
void bridge_NtUserIoApcDispatcher(void)
{
    uint32_t apc_context = STACK_ARG(0);
    uint32_t iostatus    = STACK_ARG(1);
    uint32_t status      = iostatus ? BRIDGE_FIELD32(iostatus, XBOX_IO_STATUS_BLOCK32, Status) : 0;
    uint32_t information = iostatus ? BRIDGE_FIELD32(iostatus, XBOX_IO_STATUS_BLOCK32, Information) : 0;
    recomp_func_t fn;

    fn = recomp_lookup(apc_context);
    if (!fn) fn = recomp_lookup_manual(apc_context);
    if (!fn) {
        recomp_log_i(RL_INFO, KERNEL, " NtUserIoApcDispatcher: completion routine "
                "0x%08X not in dispatch\n", apc_context);
        g_eax = 0;
        return;
    }

    /* __stdcall, right-to-left. The callee's `ret 12` consumes the dummy
     * return address and all three arguments, so g_esp needs no fixup here. */
    g_esp -= 4; BRIDGE_MEM32(g_esp) = iostatus;
    g_esp -= 4; BRIDGE_MEM32(g_esp) = information;
    g_esp -= 4; BRIDGE_MEM32(g_esp) = (status == 0) ? 0 : status;
    g_esp -= 4; BRIDGE_MEM32(g_esp) = 0;
    fn();

    g_eax = 0;
}

/* ── KeDelayExecutionThread (ordinal 99) ─────────────────── */
/* Unbridged this returned instantly, turning every "sleep and retry" in the
 * title into a hot spin. Halo's cache-partition setup retries this way. */
void bridge_KeDelayExecutionThread(void)
{
    uint32_t wait_mode    = STACK_ARG(0);
    uint32_t alertable    = STACK_ARG(1);
    uint32_t interval_ptr = STACK_ARG(2);

    if (alertable && bridge_deliver_pending_apcs()) {
        g_eax = STATUS_USER_APC_VALUE;
        return;
    }
    g_eax = (uint32_t)xbox_KeDelayExecutionThread(
        (KPROCESSOR_MODE)wait_mode, (BOOLEAN)alertable,
        XBOX_TO_NATIVE(interval_ptr));
}

/* ── NtYieldExecution (ordinal 238) ──────────────────────── */
void bridge_NtYieldExecution(void)
{
    g_eax = (uint32_t)xbox_NtYieldExecution();
}

/* ── PsTerminateSystemThread (ordinal 258) ───────────────
 * VOID PsTerminateSystemThread(NTSTATUS ExitStatus)
 *
 * On real Xbox, this terminates the calling thread (never returns).
 * In our recompiled version, threads run synchronously, so we just
 * return. The caller (sub_001D1818) handles this gracefully.
 */
void bridge_PsTerminateSystemThread(void)
{
    uint32_t exit_status = STACK_ARG(0);

    recomp_log_i(RL_INFO, KERNEL, " PsTerminateSystemThread: status=0x%08X%s\n",
            exit_status, g_is_spawned_thread ? " (worker)" : " (main)");

    g_eax = exit_status;

    /*
     * This does not return on hardware. Returning was survivable while every
     * thread ran on the host's main thread, but a spawned worker that returns
     * here falls off the end of its start routine and into whatever bytes
     * follow -- Halo's input worker landed on an int 3, and the resulting
     * breakpoint took down the whole process while the main thread was still
     * inside input_initialize.
     *
     * The main thread still returns: it is the host's thread and unwinding
     * back to main() is how the process shuts down cleanly.
     */
    if (g_is_spawned_thread) {
        /* The normal exit for a worker, and therefore the one that has to
         * return the stack -- ExitThread never comes back to bridge_thread_main
         * to do it. */
        xbox_FreeThreadStack(g_thread_stack_top);
        g_thread_stack_top = 0;
        xbox_thread_suspend_forget();   /* a suspend counted against it */
        ExitThread(exit_status);
    }
}

/* ── KeSetBasePriorityThread (ordinal 143, 2 args) */
/* KeQueryBasePriorityThread (ordinal 124, 1 arg). The implementation has
 * existed in kernel_thread.c all along; only the bridge wrapper was
 * missing, so the thunk fell through to the fallback and returned 0. */
static HANDLE bridge_thread_object(uint32_t token)
{
    if (token == 0xFFFFFFFEu || token == 0) return GetCurrentThread();
    return bridge_resolve_handle(token);
}
void bridge_KeQueryBasePriorityThread(void)
{
    g_eax = (uint32_t)xbox_KeQueryBasePriorityThread(
        (PVOID)bridge_thread_object(STACK_ARG(0)));
}

void bridge_KeSetBasePriorityThread(void)
{
    uint32_t tok = STACK_ARG(0);
    LONG inc = (LONG)STACK_ARG(1);
    g_eax = (uint32_t)xbox_KeSetBasePriorityThread(
        (PVOID)bridge_thread_object(tok), inc);
    if (sw_given(SW_JSRF_DBG)) recomp_log_i(RL_INFO, PRIO, " KeSetBasePriorityThread(tok=%08X, inc=%d) from %08X\n", tok, (int)inc, g_xbox_kernel_caller);
    /* THREAD_PRIORITY_IDLE (-15 -> KeSetBasePriorityThread(-16)) on the
     * calling thread: it opts out of the guest scheduler lock. */
    if ((tok == 0xFFFFFFFEu) && inc <= -15) {
        extern void xbox_guest_lock_mark_idle(void);
        extern int xbox_guest_lock_idle_takes_lock(void);
        if (!xbox_guest_lock_idle_takes_lock())
            xbox_guest_lock_mark_idle();
    }
}

/* ── KeSetDisableBoostThread (ordinal 144, 2 args) ─────────
 * LOGICAL KeSetDisableBoostThread(PKTHREAD Thread, LOGICAL Disable)
 *
 * XAPI's SetThreadPriorityBoost, which JSRF calls and which discards the
 * result. Guest threads run as host threads, and the console's priority
 * boost is not modelled, so there is no boost to turn off: the previous
 * setting is reported as FALSE, boosts not disabled. */
void bridge_KeSetDisableBoostThread(void)
{
    g_eax = 0;
}

/* -- NtSuspendThread (ordinal 231, 2 args) --------------------------------
 *
 * NTSTATUS NtSuspendThread(HANDLE ThreadHandle, PULONG PreviousSuspendCount);
 *
 * The implementation was already here and only the dispatch entry was missing,
 * which is worse than an outright stub: the call returned 0, so a thread that
 * parked itself believed it had stopped and carried straight on. Wreckless
 * does that on a worker, and the "suspended" thread spun through 289 million
 * kernel calls while the title thought it was idle.
 *
 * The guest lock is given up only when the thread suspends itself, because
 * only then does the call block the caller. Suspending another thread lets
 * no other thread run on the console, and CRI's unlock relies on that: it
 * suspends its spinner while its holder is still at time-critical, and
 * giving the lock up there let the game's main thread run inside CRI's lock
 * (issue #1; kernel_call_blocks says more). Whether it is the calling thread
 * is asked of the thread, not read off the handle: CRI's idle worker
 * suspends itself through its own handle, not -2, and a thread that parked
 * holding the lock would stop every guest thread with it.
 */
void bridge_NtSuspendThread(void)
{
    uint32_t count_va = STACK_ARG(1);
    uint32_t handle = STACK_ARG(0);
    HANDLE h = bridge_resolve_handle(handle);
    int self = xbox_thread_is_current(h);
    NTSTATUS st;
    if (self) xbox_guest_lock_release();
    st = xbox_NtSuspendThread(
        h, count_va ? (PULONG)XBOX_TO_NATIVE(count_va) : NULL);
    if (self) xbox_guest_lock_acquire();

    /* Say so when this fails, because the title will not.
     *
     * A failing suspend is invisible from the outside and catastrophic in
     * effect: the caller converts the status to a DOS error and tries again,
     * forever. In this title that loop reached THIRTY-ONE MILLION calls in a
     * hundred seconds -- ordinals 231 and 301 alternating, one thread burning
     * a core while the audio it was supposed to be driving never advanced a
     * single buffer segment. The counters said the sound hardware was idle;
     * the reason was here, three layers up.
     *
     * Rate-limited to the first few and then once a second: a message per
     * call would be thirty-one million lines. */
    if (st < 0) {
        static long long said; static unsigned n;
        long long now = (long long)GetTickCount64();
        if (n < 5 || now - said >= 1000) {
            said = now; n++;
            recomp_log_i(RL_ERROR, SUSPEND, " NtSuspendThread(handle 0x%08X -> %p)"
                            " failed: 0x%08X  (call %u from guest 0x%08X)\n",
                    handle, (void *)h, (unsigned)st, n, gcs_caller());
        }

        /* Report success anyway.
         *
         * This is a workaround and worth being honest about. The handle the
         * title passes here does not resolve to a thread object -- often it
         * is zero -- so the suspend cannot be performed, and the caller is
         * the CRT's thread wrapper, which converts the failure with
         * RtlNtStatusToDosError and tries again. Forever. Measured in one
         * stuck launch: 26,956,082 calls to this and 26,956,068 to the error
         * conversion, one thread burning a core, the game never leaving the
         * first loading screen.
         *
         * Failing is therefore strictly worse than lying: on the console this
         * call succeeds, and the thread the title believes it parked is one
         * that is already idle or irrelevant. Returning success with a
         * previous count of zero breaks the livelock and leaves the title's
         * bookkeeping exactly where the console would have left it.
         *
         * What it does NOT do is fix the real defect, which is upstream: that
         * handle should have been a valid thread. Whoever picks this up should
         * find who produced it -- most likely a thread creation that never
         * wrote its handle back -- and then this can go. */
        if (count_va) BRIDGE_MEM32(count_va) = 0;
        g_eax = 0;   /* STATUS_SUCCESS */
        return;
    }
    g_eax = (uint32_t)st;
}

/* ── NtResumeThread (ordinal 224, 2 args)
 *
 * Keeps the guest lock, unless the thread it lets go has a higher guest
 * priority than the caller. On the console a resume switches to the resumed
 * thread only then; at the same or a lower priority the caller carries on
 * until it next waits or its time slice ends. CRI's lock resumes its spinner
 * from a holder it has just raised to time-critical, and giving the lock up
 * there let the game's main thread run inside CRI's lock (issue #1;
 * kernel_call_blocks says more). Its synchronous run (0x0013B110) is the
 * other kind: it raises the idle worker to time-critical, resumes it and
 * waits for it to finish, and there the worker gets the lock.
 *
 * Handed over only when this resume let the thread go (its count was 1), and
 * not at raised IRQL or inside an interrupt, DPC or callback
 * (guest_lock_hand_over_to_resumed). */
void bridge_NtResumeThread(void)
{
    uint32_t count_va = STACK_ARG(1);
    HANDLE h = bridge_resolve_handle(STACK_ARG(0));
    int above = xbox_thread_guest_priority(h)
              > xbox_thread_guest_priority(GetCurrentThread());
    ULONG prev = 0;
    NTSTATUS st = xbox_NtResumeThread(h, &prev);
    if (st >= 0 && count_va) BRIDGE_MEM32(count_va) = (uint32_t)prev;
    g_eax = (uint32_t)st;
    if (st >= 0 && prev == 1 && above) guest_lock_hand_over_to_resumed();
}

/* ── KeAlertThread (ordinal 93, 2 args)
 * Thread passed as an object; resolves through the handle table the way the
 * Nt* thread calls do, degrading to a pass-through for synthetic handles. */
void bridge_KeAlertThread(void)
{
    g_eax = (uint32_t)xbox_KeAlertThread(
        bridge_resolve_handle(STACK_ARG(0)), (KPROCESSOR_MODE)STACK_ARG(1));
}
