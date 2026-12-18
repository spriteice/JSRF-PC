/**
 * kernel_sched.c - The guest lock, and the scheduling around it
 *
 * The console has one CPU, and one guest thread runs at a time here: the
 * guest lock with its hand-overs, idle takes and reports; the guest's
 * critical sections (RtlInitializeCriticalSection, RtlEnterCriticalSection,
 * RtlLeaveCriticalSection); the wait log (RECOMP_WAITLOG); what each guest
 * thread is doing, and the freeze watch; and the take-overs at the kernel
 * calls that give the lock up, which kernel_thunk_dispatch in
 * kernel_bridge.c goes through.
 *
 * Moved out of kernel_bridge.c as it was, so that it can be linked and tested
 * on its own.
 */

#include "kernel.h"
#include "platform/switches.h"
#include <string.h>
#include "xbox_memory_layout.h"
#include "guest_callers.h"
#include "kernel_bridge.h"
#include "kernel_exports.h"
#include "recomp_icall_feedback.h"
#include "platform/host_info.h"
#include <stdio.h>
#include <stdlib.h>
#include <float.h>
#include <unistd.h>   /* usleep */
#include "platform/host_clock.h"
#include "platform/recomp_log.h"

/* ── RtlInitializeCriticalSection / Enter / Leave (ordinals 291, 277, 294) ─ */
void bridge_RtlInitializeCriticalSection(void)
{
    uint32_t cs_va = STACK_ARG(0);
    xbox_RtlInitializeCriticalSection(XBOX_TO_NATIVE(cs_va));
    g_eax = 0;
}

/*
 * Who owns which of the title's own critical sections.
 *
 * A freeze on the Sega logo left the main guest thread inside
 * RtlEnterCriticalSection for the rest of the run while a worker cycled in
 * and out of a self-suspend. The per-thread report says a thread is stuck in
 * a critical section; it does not say WHICH section or WHO is holding it,
 * and without those two the deadlock is a guess. The console's own thread
 * ids and the guest address of the section are both to hand right here, so
 * record them.
 *
 * Two stores on a path that already costs a bridge call and a mutex. Small
 * fixed table, no allocation, no lock of its own: a torn read makes one line
 * of a diagnostic wrong, which is a better trade than a lock inside the
 * thing being diagnosed.
 */
/* The guest call site of whoever is asking, from the per-thread kernel-call
 * record. Declared here and defined far below, where that record exists --
 * these bridges are written long before it. */
uint32_t gcs_caller(void);

#define GCS_SLOTS 64
static struct {
    volatile uint32_t cs;          /* guest address of the section */
    volatile unsigned long owner;  /* thread id holding it, 0 if free */
    volatile long long since;      /* when it was taken */
    volatile uint32_t site;        /* guest return address of the taker */
} g_gcs[GCS_SLOTS];
static struct {
    volatile uint32_t cs;
    volatile unsigned long tid;
    volatile long long since;
    volatile uint32_t site;
} g_gcs_wait[GCS_SLOTS];

static int gcs_find(uint32_t cs)
{
    int i, free_slot = -1;
    for (i = 0; i < GCS_SLOTS; i++) {
        if (g_gcs[i].cs == cs) return i;
        if (!g_gcs[i].cs && free_slot < 0) free_slot = i;
    }
    if (free_slot >= 0) g_gcs[free_slot].cs = cs;
    return free_slot;
}

void xbox_guest_cs_report(void)
{
    static long long said;
    long long now = (long long)GetTickCount64();
    int i, printed = 0;

    if (said && now - said < 5000) return;
    for (i = 0; i < GCS_SLOTS; i++) {
        long long waited;
        int h;
        if (!g_gcs_wait[i].tid) continue;
        waited = now - g_gcs_wait[i].since;
        if (waited < 2000) continue;
        if (!printed) {
            printed = 1;
            said = now;
            recomp_log_i(RL_INFO, CS, " a guest critical section has been held "
                            "against a waiting thread:\n");
        }
        recomp_log_text(RL_INFO, CS, "       thread %lu has waited %lld ms for section "
                        "0x%08X (from 0x%08X)\n",
                g_gcs_wait[i].tid, waited, g_gcs_wait[i].cs,
                g_gcs_wait[i].site);
        h = gcs_find(g_gcs_wait[i].cs);
        if (h >= 0 && g_gcs[h].owner)
            recomp_log_text(RL_INFO, CS, "       it is held by thread %lu, taken %lld ms "
                            "ago from 0x%08X\n",
                    g_gcs[h].owner, now - g_gcs[h].since, g_gcs[h].site);
        else
            recomp_log_text(RL_INFO, CS, "       nothing here owns it -- the section is "
                            "free and the wait is inside the host mutex\n");
    }
}

void bridge_RtlEnterCriticalSection(void)
{
    uint32_t cs_va = STACK_ARG(0);
    unsigned long me = (unsigned long)GetCurrentThreadId();
    int w = -1, h;
    { int i;
      for (i = 0; i < GCS_SLOTS; i++)
          if (!g_gcs_wait[i].tid) { w = i; break; }
      if (w >= 0) {
          g_gcs_wait[w].cs = cs_va;
          g_gcs_wait[w].site = gcs_caller();
          g_gcs_wait[w].since = (long long)GetTickCount64();
          g_gcs_wait[w].tid = me;      /* published last: it is the flag */
      } }
    xbox_RtlEnterCriticalSection(XBOX_TO_NATIVE(cs_va));
    if (w >= 0) g_gcs_wait[w].tid = 0;
    h = gcs_find(cs_va);
    if (h >= 0) {
        g_gcs[h].owner = me;
        g_gcs[h].since = (long long)GetTickCount64();
        g_gcs[h].site  = gcs_caller();
    }
    g_eax = 0;
}

/* How often the fair-handoff path actually fires. A fix that is not running
 * and a fix that does not work look identical from the outside. */
static unsigned long g_cs_handoffs, g_cs_free_releases;

void bridge_RtlLeaveCriticalSection(void)
{
    uint32_t cs_va = STACK_ARG(0);
    int h = gcs_find(cs_va);
    if (h >= 0 && g_gcs[h].owner == (unsigned long)GetCurrentThreadId())
        g_gcs[h].owner = 0;
    xbox_RtlLeaveCriticalSection(XBOX_TO_NATIVE(cs_va));

    /* Let a waiter actually have it.
     *
     * A guest critical section here is a pthread mutex, and a pthread mutex
     * is not fair: a thread that releases and immediately re-acquires in a
     * tight loop will win every time, because it never has to be woken. The
     * title does exactly that -- one thread took and released the same
     * section 1,452,163 times in a run -- while the thread that wanted it sat
     * in RtlEnterCriticalSection for FIFTY-SEVEN SECONDS and never got a
     * turn. On the console this cannot happen: the kernel hands a contended
     * section to the waiter it woke.
     *
     * The consequences were three different-looking bugs. The starved thread
     * is DirectSound's, so its queue never drains: that is the bugged sound
     * in every session, the New Game freeze, and -- when the collision lands
     * during start-up -- the game stuck on the first loading screen about one
     * launch in three.
     *
     * Yielding once, and only when somebody is actually queued for THIS
     * section, is enough to break the convoy: the spinner goes to the back of
     * the run queue and the waiter is scheduled. The scan is sixteen slots of
     * a table that already exists for the lock watchdog; it costs nothing on
     * the uncontended path, which is nearly all of them. */
    { int i, waiting = 0;
      for (i = 0; i < GCS_SLOTS; i++)
          if (g_gcs_wait[i].tid && g_gcs_wait[i].cs == cs_va) { waiting = 1; break; }
      /* A yield was not enough: measured over three runs it left one still
       * stuck for 58 seconds. sched_yield only offers the CPU up -- the
       * releasing thread stays runnable and on a machine with spare cores it
       * simply carries on and takes the section back before the woken waiter
       * has been scheduled at all. Sleeping takes the spinner off the run
       * queue outright, which is the only thing that guarantees the waiter
       * gets its turn.
       *
       * Twenty microseconds, and only when somebody is queued for this exact
       * section: on the uncontended path -- almost every release -- nothing
       * happens at all. When it does fire it is throttling a thread that was
       * spinning through a million acquisitions a run and starving the audio
       * thread, so the time is bought back many times over. */
      if (waiting) { g_cs_handoffs++; usleep(20); }
      else g_cs_free_releases++; }

    g_eax = 0;
}

/* ── Guest scheduler lock: one guest thread runs at a time ──────────────
 *
 * The console has one CPU. Titles lean on that: a loader thread at a lower
 * priority never runs while the main thread is busy, so shared structures
 * are touched "atomically" from the main thread's point of view, and
 * SuspendThread/ResumeThread hand-offs are pairs rather than races. With
 * guest threads on real cores those assumptions break in ways that show up
 * as corrupted pointers minutes later (JSRF's cache builder).
 *
 * This lock serialises guest execution: a thread holds it while running
 * guest code and gives it up around every blocking kernel call. Time
 * slicing comes from loop back edges (xbox_GuestCpuPreempt), which yield the
 * lock after a few milliseconds so a busy thread cannot starve the rest. A thread
 * at idle priority (JSRF's `while (!exit) counter++`) never takes the lock:
 * it touches nothing shared and would otherwise hold it forever.
 *
 * RECOMP_GUEST_LOCK=0 disables it. */
static CRITICAL_SECTION g_guest_lock;
static volatile unsigned long g_lock_owner;   /* see xbox_guest_lock_report */
/* How many guest threads are queueing for the lock right now. Used by the
 * yield to decide whether standing back is worth anything, and read by every
 * loop back edge in lifted code (RECOMP_BACK_EDGE, under the toolkit's name):
 * while it is zero a back edge costs a load and a branch. */
int32_t g_xbox_guest_cpu_preempt;
/* The holder's latest loop back edge and its IRQL there, for the [LOCK]
 * report. */
static volatile uint32_t g_lock_owner_edge;
static volatile unsigned g_lock_owner_irql;
/* Interrupts delivered from inside a spin rather than on the timer thread. */
static unsigned long g_spin_isrs;
/* A kernel call inside an ISR masks the interrupted call site in a
 * freeze report. Keep the last APU interruption across guest yields. */
static uint64_t last_apu_interrupt;
static volatile long long     g_lock_since;
/* Whose time slice is running, and since when. Unlike g_lock_since it does
 * not restart when the same thread takes the lock back after a kernel call,
 * only when the lock changes hands or xbox_guest_lock_yield_now has offered
 * it. Written and read only under the lock. */
static unsigned long g_slice_owner;
static long long     g_slice_since;
/* For the [LOCK] report: slices that ended in a hand-over, and slice ends
 * put off because the holder was at DISPATCH_LEVEL or above or inside an
 * interrupt, DPC or synchronize routine. */
static unsigned long g_slice_handoffs;
static unsigned long g_slice_handoff_timeouts;
static unsigned long g_slice_held_raised;
/* And resumes that handed the lock to a thread above the caller's priority
 * (bridge_NtResumeThread), with the ones nobody took. */
static unsigned long g_resume_handoffs;
static unsigned long g_resume_handoff_timeouts;
/* Every take of the lock, by any thread: a hand-over waits for it to move. */
static unsigned long g_lock_acquires;
/* Told of each take by a thread other than the last to hold it, on that
 * thread, with the lock held: its id and guest priority. For a diagnostic
 * that asks who ran while one thread was inside something (port/adx_err.c). */
static void (*g_lock_handover_fn)(unsigned long tid, int prio);
void xbox_guest_lock_on_handover(void (*fn)(unsigned long tid, int prio));
void xbox_guest_lock_on_handover(void (*fn)(unsigned long tid, int prio))
{
    g_lock_handover_fn = fn;
}
/* The [LOCK] report's take-overs at the calls that give the lock up, kept
 * with the dispatcher (below the thread table they use): told of each change
 * of hands, and printed with the rest of the report. */
static void kernel_call_take_over(void);
static void kernel_call_lock_report(void);

/* Per-thread queueing statistics, kept in a small fixed table so that
 * reporting them needs no allocation and no lock of its own. */
#define LOCK_SLOTS 16
static long long     g_lock_wait_ms[LOCK_SLOTS];
static long long     g_lock_hold_ms[LOCK_SLOTS];
static unsigned long g_lock_takes[LOCK_SLOTS];
static unsigned long g_lock_tid[LOCK_SLOTS];
static RECOMP_TLS int t_lock_slot = -1;
/* For the [LOCK] report, under RECOMP_LOCK_WATCH: time queued while nobody
 * held the lock, from its last release to the take of a thread that was
 * already queueing then (the wake's cost, which the console's scheduler
 * hasn't); and the changes of hands by priority, the last holder's against
 * the taker's (row 18's step 0). */
static long long     g_lock_freed_us;
static long long     g_lock_idle_us, g_lock_idle_max_us;
static unsigned long g_lock_idle_takes;
static int           g_lock_last_prio;
#define LOCK_PAIRS 16
static struct { int from, to; unsigned long takes; } g_lock_pairs[LOCK_PAIRS];
static unsigned long g_lock_pairs_other;
/* Under the lock: a change of hands from a thread at priority from to one at
 * priority to. */
static void lock_pair_note(int from, int to)
{
    int i;
    for (i = 0; i < LOCK_PAIRS; i++) {
        if (g_lock_pairs[i].takes && (g_lock_pairs[i].from != from || g_lock_pairs[i].to != to))
            continue;
        g_lock_pairs[i].from = from;
        g_lock_pairs[i].to = to;
        g_lock_pairs[i].takes++;
        return;
    }
    g_lock_pairs_other++;
}
int lock_watch(void)
{
    return sw_given(SW_RECOMP_LOCK_WATCH);
}
static unsigned lock_slot(void)
{
    if (t_lock_slot < 0) {
        static int next;
        t_lock_slot = next < LOCK_SLOTS ? next++ : LOCK_SLOTS - 1;
    }
    return (unsigned)t_lock_slot;
}
static int g_guest_lock_enabled = -1;
/* Idle-priority threads take the guest lock like any other, unless
 * RECOMP_LOCK_IDLE=0. JSRF needs it: CRI's ADXM idle thread (start
 * 0x0013B2A0, created at THREAD_PRIORITY_IDLE by ADXM_SetupThrd) does real
 * file and decode work, and outside the lock it ran concurrently with the
 * threads CRI assumes it cannot preempt. The one thread the exemption was
 * made for, the `while (!exit) counter++` spinner at 0x0013B180, now runs
 * natively and marks itself idle explicitly (port/overrides/runtime.c), so
 * it no longer depends on this. */
int xbox_guest_lock_idle_takes_lock(void)
{
    return sw_int(SW_RECOMP_LOCK_IDLE) != 0;   /* on unless =0 */
}
static RECOMP_TLS int t_guest_holds;
static RECOMP_TLS int t_guest_idle;
static RECOMP_TLS long long t_guest_since;

int guest_lock_on(void)
{
    if (g_guest_lock_enabled < 0) {
        const char *e = sw_text(SW_RECOMP_GUEST_LOCK);
        g_guest_lock_enabled = !(e && !strcmp(e, "0"));
        InitializeCriticalSection(&g_guest_lock);
    }
    return g_guest_lock_enabled;
}
void xbox_guest_lock_acquire(void)
{
    /* The Xbox's float modes, before anything else: every thread that runs
     * the game's code comes through here, with the lock on or off and at any
     * priority (kernel_float.c). */
    xbox_float_modes_enter();
    if (!guest_lock_on() || t_guest_holds) return;
    /* Idle-priority threads run outside the lock (see above). The priority
     * may have been set by another thread through a handle, so ask the
     * thread object rather than relying on a flag set by the thread itself.
     *
     * Asked every time, not latched. A thread that is idle now may not be
     * idle later: a title that spawns a worker at idle priority and raises it
     * once there is work would, under a latched flag, keep that worker
     * running outside the lock for the rest of the run -- racing every other
     * guest thread, which is exactly what the lock exists to prevent. The
     * line below says when that has happened, because a fix that silently
     * changes nothing is indistinguishable from a fix that was not needed. */
    /*
     * Idle-priority threads take the lock too, unless RECOMP_LOCK_IDLE=0.
     *
     * The exemption exists because this title parks a worker in a bare
     * `while (!exit) counter++`, and a loop with no calls in it never reaches
     * the yield hook, so a thread holding the lock there holds it for the rest
     * of the run. That is a real hazard and the exemption is a real fix for it.
     *
     * It is also very likely the cause of the crash that kills about one run
     * in ten. That crash is a scene-graph walk -- node, virtual call, child,
     * sibling -- dereferencing a sibling pointer of 0x8B28246C, which is a
     * list being rewritten underneath the thread reading it. On the console an
     * idle-priority thread cannot preempt a normal-priority one mid-update, so
     * a title is entitled to assume short updates are atomic against it. Here
     * the exempted thread runs at the same time, on another core, and that
     * assumption is false.
     *
     * Switched rather than simply changed, because turning it on trades a rare
     * crash for a possible hang, and which of those is worse is not something
     * to decide without measuring both.
     */
    if (!xbox_guest_lock_idle_takes_lock()
     && xbox_thread_guest_priority(GetCurrentThread()) <= THREAD_PRIORITY_IDLE) {
        t_guest_idle = 1;
        return;
    }
    if (t_guest_idle) {
        static int said;
        t_guest_idle = 0;
        if (!said++)
            recomp_log_i(RL_INFO, LOCK, " a thread left idle priority and is "
                            "taking the guest lock again (it would have run "
                            "unsynchronised for the rest of the run)\n");
    }
    /* How long each thread spends queueing for the guest lock.
     *
     * "The main thread is always found waiting" and "the main thread waits a
     * long time once" are different problems with the same profile, and only
     * the total wait separates them. Two clock reads on a path that is about
     * to take a contended mutex are not the expensive part of it. */
    { long long t0 = 0, t0_us = 0;
      int watch = lock_watch();
      if (watch) { t0 = (long long)GetTickCount64(); t0_us = host_info_us(); }
      __atomic_add_fetch(&g_xbox_guest_cpu_preempt, 1, __ATOMIC_RELAXED);
      EnterCriticalSection(&g_guest_lock);
      __atomic_sub_fetch(&g_xbox_guest_cpu_preempt, 1, __ATOMIC_RELAXED);
      __atomic_add_fetch(&g_lock_acquires, 1, __ATOMIC_RELEASE);
      if (watch) {
          long long w = (long long)GetTickCount64() - t0;
          unsigned slot = lock_slot();
          g_lock_wait_ms[slot] += w;
          g_lock_takes[slot]++;
          g_lock_tid[slot] = GetCurrentThreadId();
          /* Freed after this thread began to queue: it waited from then
           * on with nobody holding the lock. */
          if (g_lock_freed_us > t0_us) {
              long long idle = host_info_us() - g_lock_freed_us;
              long long peak = __atomic_load_n(&g_lock_idle_max_us, __ATOMIC_RELAXED);
              __atomic_fetch_add(&g_lock_idle_us, idle, __ATOMIC_RELAXED);
              while (idle > peak && !__atomic_compare_exchange_n(&g_lock_idle_max_us, &peak,
                         idle, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
              __atomic_fetch_add(&g_lock_idle_takes, 1, __ATOMIC_RELAXED);
          }
      } }
    t_guest_holds = 1;
    t_guest_since = (long long)GetTickCount64();
    g_lock_owner = GetCurrentThreadId();
    g_lock_owner_edge = 0;
    if (g_slice_owner != g_lock_owner) {
        if (lock_watch()) {
            int prio = xbox_thread_guest_priority(GetCurrentThread());
            if (g_slice_owner) lock_pair_note(g_lock_last_prio, prio);
            g_lock_last_prio = prio;
        }
        g_slice_owner = g_lock_owner;
        g_slice_since = t_guest_since;
        if (g_lock_handover_fn)
            g_lock_handover_fn(g_lock_owner, xbox_thread_guest_priority(GetCurrentThread()));
        kernel_call_take_over();
    }
    g_lock_since = t_guest_since;
}

/*
 * Who is holding the thing everyone else is waiting for.
 *
 * A sampling profile of a run that had stopped responding found the game's
 * main thread parked in EnterCriticalSection for twelve seconds without a
 * break, and the kernel timer thread beside it, while every other guest
 * thread sat in a wait that drops this lock before it blocks. Somebody was
 * holding it and none of the stacks said who -- a stack shows where a thread
 * is, not what it owns.
 *
 * So record it. The owner's id and the moment it took the lock cost two
 * stores on a path that already takes a mutex, and the watchdog below turns
 * "the game froze" into a thread id and an age.
 */
/*
 * Always on, not behind a switch -- and the reason is worth writing down.
 *
 * A freeze on the Sega logo reported the main guest thread as "INSIDE
 * ordinal 277 for 19 seconds", which reads as "stuck in the title's own
 * critical section". It is not, or not necessarily: the dispatcher sets a
 * thread's left_ms only AFTER it has taken the guest lock back, so a thread
 * whose kernel call returned instantly and which then cannot get the
 * scheduler lock looks exactly like a thread stuck in the call. Those are
 * completely different bugs and the report could not tell them apart.
 *
 * This one can, and it costs nothing to leave on: it looks at two variables
 * and returns unless a single hold has passed half a second, which never
 * happens in a healthy run.
 */
void xbox_guest_lock_report(void)
{
    static long long said;
    unsigned long owner;
    long long since, now;

    owner = g_lock_owner;
    since = g_lock_since;
    if (!owner) return;
    now = (long long)GetTickCount64();
    if (now - since < 500) return;
    if (now - said < 1000) return;
    said = now;
    recomp_log_i(RL_INFO, LOCK, " thread %lu has held the guest lock for %lld ms"
                    " (critical-section handoffs %lu, free releases %lu)\n",
            owner, now - since, g_cs_handoffs, g_cs_free_releases);
    if (g_lock_owner_edge) {
        extern void mcpx_apu_debug_print(const char *, const char *) __attribute__((weak));
        recomp_log_i(RL_INFO, LOCK, " its latest loop back edge: guest 0x%08X at "
                        "IRQL %u; APU interrupts taken on a spinning thread: "
                        "%lu\n", g_lock_owner_edge, g_lock_owner_irql,
                g_spin_isrs);
        if (mcpx_apu_debug_print)
            mcpx_apu_debug_print("lock_audio", "  [" RL_TAG_LOCK "] APU: ");
    }
    { extern void xbox_kernel_thread_report(void);
      xbox_kernel_thread_report(); }
}

/* The shape of the contention, every few seconds: who takes the lock, how
 * often, how long they hold it and how long they queue for it. */
void xbox_guest_lock_stats(void)
{
    static struct report_window lock = REPORT_WINDOW(REPORT_SHORT_MS, REPORT_DELAY);
    long long elapsed;
    int i;
    if (!lock_watch()) return;
    long long tick = recomp_report_tick();
    if (!tick) tick = (long long)GetTickCount64();
    elapsed = tick - lock.last;
    if (!recomp_report_due(&lock, tick)) return;
    /* Take each interval count once, before formatting any of its lines. */
    long long lock_idle_us = RC_TAKE(g_lock_idle_us);
    long long lock_idle_max_us = RC_TAKE(g_lock_idle_max_us);
    unsigned long lock_idle_takes = RC_TAKE(g_lock_idle_takes);
    unsigned long slice_handoffs = RC_TAKE(g_slice_handoffs);
    unsigned long slice_handoff_timeouts = RC_TAKE(g_slice_handoff_timeouts);
    unsigned long slice_held_raised = RC_TAKE(g_slice_held_raised);
    unsigned long resume_handoffs = RC_TAKE(g_resume_handoffs);
    unsigned long resume_handoff_timeouts = RC_TAKE(g_resume_handoff_timeouts);
    recomp_report_i(RC_FIELDS(lock, RC(ms, elapsed), RC(idle_us, lock_idle_us),
                              RC(idle_takes, lock_idle_takes), RC(max_idle_us, lock_idle_max_us),
                              RC(slices, slice_handoffs), RC(timeouts, slice_handoff_timeouts),
                              RC(deferred, slice_held_raised), RC(resumes, resume_handoffs),
                              RC(resume_timeouts, resume_handoff_timeouts)),
                    LOCK, " t=%.1fs, in the last %lld ms:\n", host_info_seconds(), elapsed);
    for (i = 0; i < LOCK_SLOTS; i++) {
        if (!g_lock_takes[i]) continue;
        recomp_log_text(RL_INFO, LOCK, "        thread %-6lu %8lu takes, held %6lld ms, "
                        "queued %6lld ms\n",
                g_lock_tid[i], g_lock_takes[i], g_lock_hold_ms[i],
                g_lock_wait_ms[i]);
        g_lock_takes[i] = 0; g_lock_hold_ms[i] = 0; g_lock_wait_ms[i] = 0;
    }
    recomp_log_text(RL_INFO, LOCK, "        %lu time slices ended in a hand-over (%lu taken over by "
                    "nobody within RECOMP_HANDOFF_US), %lu slice ends put off at "
                    "raised IRQL or in an interrupt or DPC\n",
            slice_handoffs, slice_handoff_timeouts, slice_held_raised);
    recomp_log_text(RL_INFO, LOCK, "        %lu resumes of a thread above the caller's priority handed "
                    "it the lock (%lu taken over by nobody within RECOMP_HANDOFF_US)\n",
            resume_handoffs, resume_handoff_timeouts);
    kernel_call_lock_report();
    /* The baseline's figures (b3's row 22): what rows 13, 15, 18 and 9d are
     * held to. Each since the last report, but for the counts said to be
     * since the start. */
    recomp_log_text(RL_INFO, LOCK, "        queued while nobody held it: %lld us in %lu takes (the "
                    "longest %lld us)\n",
            lock_idle_us, lock_idle_takes, lock_idle_max_us);
    {   char line[640];
        int len = snprintf(line, sizeof line, "        changes of hands by priority "
                           "(the last holder's to the taker's):");
        for (i = 0; i < LOCK_PAIRS && len < (int)sizeof line; i++) {
            if (!g_lock_pairs[i].takes) continue;
            len += snprintf(line + len, sizeof line - len, " %d>%d %lu", g_lock_pairs[i].from,
                            g_lock_pairs[i].to, g_lock_pairs[i].takes);
            g_lock_pairs[i].takes = 0;
        }
        if (g_lock_pairs_other && len < (int)sizeof line)
            snprintf(line + len, sizeof line - len, ", %lu more", g_lock_pairs_other);
        g_lock_pairs_other = 0;
        recomp_log_text(RL_INFO, LOCK, "%s\n", line);
    }
    {   unsigned long raises, late, dpcs, passes, vraised, vclaimed, vdeclined, queued, run;
        long long longest, dpc_longest, gap, timer_late;
        long waiting;
        unsigned araised, aclaimed;
        uint32_t enabled;
        unsigned long display_raises, display_late;
        long long display_longest;
        kernel_interrupt_latency(kernel_vblank_vector(), &display_raises, &display_late, &display_longest);
        kernel_interrupt_latency(APU_VECTOR, &raises, &late, &longest);
        recomp_report_text(RC_FIELDS(irq_wait, RC(display, display_raises), RC(display_late, display_late),
                                      RC(display_max_us, display_longest), RC(apu, raises),
                                      RC(apu_late, late), RC(apu_max_us, longest)),
                LOCK, "        interrupts: the display's %lu raised, %lu over 1 ms for the "
                "lock (the longest %lld us); the APU's %lu, %lu over 1 ms (the longest %lld us)\n",
                display_raises, display_late, display_longest, raises, late, longest);
        kernel_vblank_counts(&vraised, &vclaimed, &vdeclined, &enabled);
        kernel_dpc_counts(&queued, &run, &waiting);
        kernel_apu_counts(&araised, &aclaimed);
        unsigned long spin_isrs = g_spin_isrs;
        recomp_report_text(RC_FIELDS(irq_total, RC(display, vraised), RC(display_claimed, vclaimed),
                                      RC(apu, araised), RC(apu_claimed, aclaimed), RC(spin, spin_isrs),
                                      RC(queued, queued), RC(run, run)),
                LOCK, "        since the start: the display's %lu raised, %lu claimed; the "
                        "APU's %u raised, %u claimed, %lu taken on a spinning thread; DPCs "
                        "%lu queued, %lu run\n",
                vraised, vclaimed, araised, aclaimed, spin_isrs, queued, run);
        kernel_dpc_waits(&dpcs, &dpc_longest);
        kernel_timer_lateness(&passes, &gap, &timer_late);
        long long vblank_late = kernel_vblank_lateness();
        recomp_report_text(RC_FIELDS(timer, RC(dpcs, dpcs), RC(max_wait_us, dpc_longest),
                                      RC(passes, passes), RC(max_gap_us, gap), RC(late_ms, timer_late),
                                      RC(vblank_late_ms, vblank_late)),
                LOCK, "        DPCs: %lu run, the longest wait from queued to run %lld us; "
                        "the timer thread: %lu passes, the longest gap %lld us, a timer at most "
                        "%lld ms late, the vblank at most %lld ms late\n",
                dpcs, dpc_longest, passes, gap, timer_late, vblank_late);
    }
    unsigned long handoffs = g_cs_handoffs, free_releases = g_cs_free_releases;
    recomp_report_text(RC_FIELDS(cs, RC(handoffs, handoffs), RC(free_releases, free_releases)),
            LOCK, "        since the start: %lu critical section releases slept 20 us for a "
                    "waiter (%lu with none)", handoffs, free_releases);
#if !defined(_WIN32)
    recomp_log_more("; the polling wait's 1 ms laps %lu", win32_compat_wait_laps());
#endif
    recomp_log_more("%c", '\n');
}

/* The guest lock's reports, and the freeze watch, on a thread of their own.
 *
 * They have to tick steadily and never wait for the guest lock: a watchdog
 * that can be blocked by the thing it is watching reports nothing at exactly
 * the moment it matters. The x87 census comes too, as it has to reach stderr
 * on a run that is killed, which is every run. The guest lock's four rode
 * the USB controller's loop until its interrupt took the guest lock like
 * every other (ohci_call_isr in src/usb/ohci.c), at the same 20 ms. The
 * freeze watch rode the kernel timer thread until a hang where that thread
 * was itself waiting for the guest lock to deliver a vertical blank, and so
 * never said the picture had stopped (known bug 49). */
#define KERNEL_REPORT_MS 20
void recomp_fp_report(void);
static void kernel_freeze_watch(void);
static void kernel_memory_minute(void);
DWORD WINAPI kernel_report_thread(LPVOID unused)
{
    (void)unused;
    for (;;) {
        Sleep(KERNEL_REPORT_MS);
        kernel_memory_minute();
        xbox_guest_lock_report();
        xbox_guest_lock_stats();
        xbox_guest_cs_report();
        recomp_fp_report();
        kernel_freeze_watch();   /* has the picture stopped? */
    }
    return 0;
}
void xbox_guest_lock_release(void)
{
    if (!guest_lock_on() || !t_guest_holds) return;
    if (lock_watch()) {
        g_lock_hold_ms[lock_slot()] +=
            (long long)GetTickCount64() - t_guest_since;
        g_lock_freed_us = host_info_us();
    }
    t_guest_holds = 0;
    g_lock_owner = 0;
    LeaveCriticalSection(&g_guest_lock);
}
/* Run a device's interrupt handler on this thread, between two instructions
 * of whatever it is running, as the console's interrupt preempts the running
 * thread. DirectSound spins for a voice's stop to retire while holding its own
 * critical section, and the APU handler that retires it enters that section
 * too: recursive on the spinning thread, a deadlock on any other. The lifted
 * registers are ordinary variables, so they are saved around the handler, or
 * the interrupted loop would resume with the handler's and poll the wrong
 * address forever. ebp is a function local in generated code and needs no
 * saving; g_seh_ebp does. */
static int kernel_raise_interrupt_here(uint32_t vector)
{
    uint32_t s_eax = g_eax, s_ecx = g_ecx, s_edx = g_edx;
    uint32_t s_ebx = g_ebx, s_esi = g_esi, s_edi = g_edi;
    uint32_t s_esp = g_esp, s_seh = g_seh_ebp;
    int r = kernel_raise_interrupt_locked(vector);
    g_eax = s_eax; g_ecx = s_ecx; g_edx = s_edx;
    g_ebx = s_ebx; g_esi = s_esi; g_edi = s_edi;
    g_esp = s_esp; g_seh_ebp = s_seh;
    g_spin_isrs++;
    return r;
}

/* Hand the guest lock over, rather than merely offering it: give it up, stand
 * back until another guest thread has taken it, and take it back.
 *
 * Used where the console would switch threads: at the end of a time slice
 * while someone is queueing (xbox_guest_lock_yield_now), and after a resume
 * lets go a thread above the caller's priority
 * (guest_lock_hand_over_to_resumed). That one waits even when nobody is
 * queueing yet, because the resumed thread may not have got there: on
 * Windows it has still to be scheduled, and on Linux it has only just left
 * its park. Each caller counts its hand-overs, and the ones nobody took, for
 * the [LOCK] report.
 *
 * The guest lock is not FIFO: releasing it wakes a waiter, but waking is
 * not instant and this thread is already running, so it wins the race for
 * the lock it just dropped almost every time. SwitchToThread does not
 * help, because the waiters are blocked on the lock rather than merely
 * runnable. The result is that one thread keeps the lock and the others
 * get whatever is left.
 *
 * Measured on the title screen: the title's ADX server thread, which has
 * to refill the music ring 38 times a second, ran between 4 and 20 times
 * a second, and the music played as correct fragments in the wrong order
 * because the voice read the ring faster than the thread could fill it.
 *
 * So when anyone is queueing, stand back until one of them has the lock
 * instead of re-entering.
 *
 * Until a take is seen, not for a fixed time. It was a fixed time, 60 us
 * by RECOMP_HANDOFF_US, but the shortest sleep this shim promises leaves
 * the CPU is Sleep(1), so every hand-over cost a millisecond or more (up
 * to 15.6 on Windows at the default timer resolution), and for much of
 * it no guest thread ran at all: in a 5,014 ms sample of the lock, 330
 * hand-overs left it without a holder for 234 ms. Watching the take
 * count ends the wait as soon as the woken thread is in.
 * RECOMP_HANDOFF_US is now the longest it waits (1000), because a queued
 * thread that cannot run -- one suspended inside its wait -- must not
 * hold up the rest.
 */
static void guest_lock_hand_over(int even_if_none_queued,
                                 unsigned long *handoffs, unsigned long *timeouts)
{
    unsigned long taken = __atomic_load_n(&g_lock_acquires, __ATOMIC_RELAXED);
    xbox_guest_lock_release();
    { const char *e = sw_text(SW_RECOMP_HANDOFF_US);
      long handoff = e ? atol(e) : 0;
      if (handoff <= 0) handoff = 1000;
      if (handoff > 1000000) handoff = 1000000;
      if (even_if_none_queued
          || __atomic_load_n(&g_xbox_guest_cpu_preempt, __ATOMIC_RELAXED) > 0) {
          int64_t hz, t0, t, limit;
          __atomic_add_fetch(handoffs, 1, __ATOMIC_RELAXED);
          hz = host_clock_hz();
          t0 = host_clock_ticks();
          limit = hz * handoff / 1000000;
          do {
              SwitchToThread();
              t = host_clock_ticks();
          } while (__atomic_load_n(&g_lock_acquires, __ATOMIC_ACQUIRE) == taken
                   && t - t0 < limit);
          if (__atomic_load_n(&g_lock_acquires, __ATOMIC_RELAXED) == taken)
              __atomic_add_fetch(timeouts, 1, __ATOMIC_RELAXED);
      } else {
          SwitchToThread();
      } }
    xbox_guest_lock_acquire();
    g_slice_since = t_guest_since;   /* offered: a new slice, taken over or not */
}

/* After a resume that let go a thread above the caller's priority
 * (bridge_NtResumeThread): the console switches to that thread at once, so
 * the lock goes to it. Not at DISPATCH_LEVEL or above, and not inside an
 * interrupt, DPC or synchronize routine, where the console switches no
 * threads, as at the end of a time slice; there the resumed thread waits for
 * the caller to come out. */
void guest_lock_hand_over_to_resumed(void)
{
    extern unsigned char xbox_KeCurrentIrql(void);
    if (!t_guest_holds || t_in_callback || xbox_KeCurrentIrql() >= DISPATCH_LEVEL)
        return;
    guest_lock_hand_over(1, &g_resume_handoffs, &g_resume_handoff_timeouts);
}

/* Called from the function-entry trace hook: hand the CPU over after a
 * slice, the way the console's scheduler would on a timer tick. */
/*
 * Called when a recompiled function entry is due a look at the scheduler.
 *
 * "Due" is one entry in two hundred and fifty-six, and the counter that
 * decides it now lives in the macro in the generated code -- see
 * RECOMP_TRACE_ENTER. That matters more than it sounds: this used to be a
 * call, from another translation unit, on every guest function entry, whose
 * first act was a thread-local read that is itself a call on Darwin. Two
 * hundred and fifty-five times out of two hundred and fifty-six it then
 * returned without doing anything. Now those two hundred and fifty-five
 * cost a load, a test and a branch, and this is reached only when there is
 * something to decide.
 *
 * Two hundred and fifty-six entries is a few microseconds of guest
 * execution, which is far finer than the four-millisecond time slice this is
 * deciding about and far finer than a suspend needs to be noticed.
 */
void xbox_guest_lock_yield_now(void)
{
    /* Stop here if another guest thread has suspended this one: a suspend of
     * another thread is counted, and this is where it takes effect
     * (kernel_thread.c says why).
     *
     * Checked before the time slice and outside the guest lock, both
     * deliberately: a suspend should take effect at once rather than at the
     * next slice boundary, and a thread that parked while holding the lock
     * that serialises guest execution would stop every other guest thread
     * with it. */
    if (xbox_thread_suspend_pending()) {
        int held = t_guest_holds;
        if (held) xbox_guest_lock_release();
        xbox_thread_suspend_checkpoint();
        if (held) xbox_guest_lock_acquire();
    }
    if (!t_guest_holds) return;
    /* The slice runs from when this thread took the lock over from another,
     * or last offered it -- not from its latest retake. A thread that drops
     * the lock around a kernel call which returns at once takes it straight
     * back, before any waiter has woken, and a slice restarted there never
     * runs out. In game JSRF's main thread enters DirectSound's critical
     * section thousands of times a second, so it held the lock most of the
     * time and almost never handed it over, and the timer thread, which
     * delivers the vertical blank and the APU interrupt, queued for it most
     * of the time. RECOMP_SLICE_FROM_RETAKE=1 measures it the old way.
     *
     * Not at DISPATCH_LEVEL or above, and not inside an interrupt, DPC or
     * synchronize routine: the console switches no threads there, and a
     * driver raises IRQL to keep its own deferred routine out of what it is
     * rewriting -- which the timer thread would run as soon as it had the
     * lock. Measured from the same start, so a holder that only leaves raised
     * IRQL late hands over at once; and past RECOMP_SLICE_RAISED_MS (50) it
     * hands over anyway, for a spin at raised IRQL that waits on an
     * interrupt only the timer thread can deliver. */
    { const char *e = sw_text(SW_RECOMP_SLICE_MS);
      long long slice = e ? atoll(e) : 4, raised;
      const int from_retake = sw_given(SW_RECOMP_SLICE_FROM_RETAKE);
      long long ran;
      if (slice < 0) slice = 0;
      ran = (long long)GetTickCount64() - (from_retake ? t_guest_since : g_slice_since);
      if (ran < slice) return;
      if (!from_retake) {
          extern unsigned char xbox_KeCurrentIrql(void);
          e = sw_text(SW_RECOMP_SLICE_RAISED_MS);
          raised = e ? atoll(e) : 50;
          if (ran < raised && (t_in_callback || xbox_KeCurrentIrql() >= DISPATCH_LEVEL)) {
              __atomic_fetch_add(&g_slice_held_raised, 1, __ATOMIC_RELAXED);
              return;
          }
      } }
    guest_lock_hand_over(0, &g_slice_handoffs, &g_slice_handoff_timeouts);
}
/* The same offer at a loop back edge, in code lifted with --back-edge-yield,
 * while some guest thread queues for the lock.
 *
 * Nothing else in lifted code makes it. The function-entry hook that was
 * meant to (RECOMP_TRACE_ENTER) is emitted only for traced functions, so a
 * busy thread kept the lock until its next blocking kernel call -- forever,
 * in a loop that makes none. JSRF does that after a save is picked: the main
 * thread held the lock for over twenty seconds with no kernel call, and the
 * timer thread, which needs it to deliver the vblank and APU interrupts,
 * stopped with it. Counted like the entry hook, so a hot loop pays a call and
 * an increment while someone waits.
 *
 * At DISPATCH_LEVEL, or inside an interrupt or DPC, the console switches no
 * threads, and DirectSound counts on that. But DISPATCH_LEVEL does not mask a
 * device interrupt, and DirectSound counts on that too: its stop wait
 * (0x001A308E, the load-game hang) spins at raised IRQL until the APU's
 * handler retires the voice. So a pending APU interrupt is taken here, on
 * this thread, at any IRQL (kernel_raise_interrupt_here); only the thread
 * switch waits for IRQL to drop.
 *
 * The slice check's own raised-IRQL rule (hand over anyway after
 * RECOMP_SLICE_RAISED_MS) never sees a back edge, deliberately: every
 * raised-IRQL loop has back edges, and a hand-over there lets the timer
 * thread run a DPC partway through what the holder raised IRQL to protect. */
void xbox_GuestCpuPreempt(uint32_t va)
{
    extern unsigned g_recomp_tick;
    extern unsigned char xbox_KeCurrentIrql(void);
    extern int mcpx_apu_irq_pending_global(void) __attribute__((weak));
    if (!t_guest_holds || t_in_callback) return;
    g_lock_owner_edge = va;
    if ((++g_recomp_tick & 0xFFu) != 0u) return;
    g_lock_owner_irql = xbox_KeCurrentIrql();
    if (mcpx_apu_irq_pending_global && xbox_GetConnectedInterrupt(APU_VECTOR)
        && mcpx_apu_irq_pending_global())
    {
        uint64_t site = ((uint64_t)GetCurrentThreadId() << 32) | va;
        __atomic_store_n(&last_apu_interrupt, site, __ATOMIC_RELAXED);
        kernel_raise_interrupt_here(APU_VECTOR);
    }
    if (g_lock_owner_irql < DISPATCH_LEVEL)
        xbox_guest_lock_yield_now();
    else
        __atomic_fetch_add(&g_slice_held_raised, 1, __ATOMIC_RELAXED);
}
/* Give the guest lock up across a wait that is not a kernel call.
 *
 * Frame pacing sleeps in the renderer, and the renderer is guest code holding
 * the guest lock -- so a wait for the next frame was a wait in which no other
 * guest thread could run at all. The console spends that time the same way,
 * blocked in Present until vblank, but there the loader, the streaming thread
 * and the sound thread keep going. Measured on JSRF, capping the frame rate
 * stretched the boot sequence roughly in proportion to the cap, which is the
 * signature of the whole guest being asleep rather than one thread of it: at
 * 150 fps the logos took 51 seconds instead of the 22 they take uncapped.
 *
 * Paired, and reporting whether it actually dropped anything, because the
 * thread doing the waiting does not always hold the lock -- an idle-priority
 * thread never takes it -- and retaking a lock this thread never held would
 * be worse than not dropping it.
 */
int xbox_guest_lock_drop(void)
{
    if (!t_guest_holds) return 0;
    xbox_guest_lock_release();
    return 1;
}
void xbox_guest_lock_retake(int held)
{
    if (held) xbox_guest_lock_acquire();
}
/* The other way round: take the guest lock for the title's code run from
 * inside a kernel call that gave it up -- a file APC, delivered in an
 * alertable wait (kernel_apc.c). Reports whether it took it, as the thread
 * may hold it already, and giving back a lock it held before would leave it
 * running the title's code without one. */
int xbox_guest_lock_take(void)
{
    if (t_guest_holds) return 0;
    xbox_guest_lock_acquire();
    return t_guest_holds;
}
int xbox_guest_lock_held(void)
{
    return t_guest_holds;
}
void xbox_guest_lock_mark_idle(void)
{
    xbox_guest_lock_release();
    t_guest_idle = 1;
}

/* ---- RECOMP_WAITLOG: who waits on what, and whether it is ever signalled --
 *
 * The audio fault is a starved producer: the title's ADX server thread runs
 * eight to twenty times a second where it needs thirty-eight, and the shape of
 * that -- a rate set by a round number of milliseconds rather than by work --
 * says it is waking on a timeout rather than on a signal. Proving it needs
 * three facts per blocking call that no existing counter carries: which object
 * the thread asked for, how long it actually spent there, and whether it came
 * back signalled or timed out. Paired with a count of signals per object, a
 * row reading "1000 waits, 1000 timeouts, object never signalled" names the
 * missing wakeup outright.
 *
 * Keyed on (thread, ordinal, object) so the same event waited on by two
 * threads stays two rows: the question is which thread is starved.
 */
#define WAITLOG_SLOTS 64
typedef struct {
    unsigned long long tid;
    uint32_t ordinal, object, caller, caller2;
    unsigned long long waits, timeouts;
    long long total_ms, max_ms;
    long long last_timeout_ms;   /* the timeout the caller asked for, ms */
} WaitRow;
static WaitRow g_waitlog[WAITLOG_SLOTS];
static volatile long g_waitlog_n;
#define WAITSIG_SLOTS 64
typedef struct { uint32_t object; uint32_t ordinal; uint32_t caller;
                 unsigned long long signals; } SigRow;
/* Deferred routines, counted where they actually run. A vblank interrupt
 * that queues a DPC sixty times a second and an event signalled twice a
 * second cannot both be right, and the DPC is the only step between them. */
#define WAITDPC_SLOTS 32
typedef struct { uint32_t routine; unsigned long long runs; } DpcRow;
static DpcRow g_waitdpc[WAITDPC_SLOTS];
static volatile long g_waitdpc_n;
static SigRow g_waitsig[WAITSIG_SLOTS];
static volatile long g_waitsig_n;
static CRITICAL_SECTION g_waitlog_cs;
static int g_waitlog_on = -1;

int waitlog_on(void)
{
    if (g_waitlog_on < 0) {
        const char *e = sw_text(SW_RECOMP_WAITLOG);
        g_waitlog_on = (e && *e && *e != '0') ? 1 : 0;
        if (g_waitlog_on) InitializeCriticalSection(&g_waitlog_cs);
    }
    return g_waitlog_on;
}

int waitlog_is_wait(ULONG o)
{
    /* 277 (RtlEnterCriticalSection) is in the list because a starved thread
     * and a thread queued behind a lock look identical from outside, and the
     * two are cured by opposite changes. */
    return (kernel_call_flags(o) & K_LOG_WAIT) != 0;
}

int waitlog_is_signal(ULONG o)
{
    return (kernel_call_flags(o) & K_LOG_SIGNAL) != 0;
}

/* The timeout the caller asked for, in ms; -1 means "wait forever". The
 * argument is a pointer to a signed 64-bit 100ns interval, negative for
 * relative -- the same convention NT uses. */
long long waitlog_timeout_ms(ULONG ordinal)
{
    int arg = kernel_timeout_arg(ordinal);
    uint32_t p;
    if (arg < 0) return -1;
    p = STACK_ARG(arg);
    if (!p) return -1;
    {
        long long t = (long long)((uint64_t)BRIDGE_FIELD32(p, LARGE_INTEGER, LowPart)
                    | ((uint64_t)BRIDGE_FIELD32(p, LARGE_INTEGER, HighPart) << 32));
        return (t < 0) ? (-t) / 10000 : 0;
    }
}

/* One frame further up than `caller`.
 *
 * A lock taken fifty thousand times a second is never interesting at the
 * place that takes it -- that is the C runtime's own two-line helper, and it
 * is the same address every time. The question is who called the helper, and
 * the guest stack still holds it: the helper is a leaf, so its own return
 * address sits directly above the argument the kernel call was given. */
uint32_t waitlog_grandparent(ULONG ordinal)
{
    /* Scanned, not indexed. A fixed offset assumes the helper's frame is the
     * shape it looks like in one listing, and the first attempt at this read
     * back 0x18 and 0x24 -- structure offsets, not code. These are FPO frames
     * with no ebp chain to walk, so the honest thing is what the crash handler
     * already does: look up the stack for the first return address
     * (guest_callers.c), skipping the call site this bridge was reached from.
     */
    uint32_t caller[11];
    int n, i;
    if (!(kernel_call_flags(ordinal) & K_LEAF))
        return 0;
    n = xbox_guest_callers(g_esp, 1, 11, caller, NULL, 11);
    for (i = 0; i < n; i++)
        if (caller[i] != g_xbox_kernel_caller)
            return caller[i];
    return 0;
}

void waitlog_record(ULONG ordinal, uint32_t object, uint32_t caller,
                           uint32_t caller2,
                           long long ms, long long asked_ms, uint32_t status)
{
    long i, n;
    WaitRow *r = NULL;
    unsigned long long tid = (unsigned long long)GetCurrentThreadId();
    EnterCriticalSection(&g_waitlog_cs);
    n = g_waitlog_n;
    for (i = 0; i < n; i++)
        if (g_waitlog[i].tid == tid && g_waitlog[i].ordinal == (uint32_t)ordinal
            && g_waitlog[i].object == object
            && g_waitlog[i].caller2 == caller2) { r = &g_waitlog[i]; break; }
    if (!r && n < WAITLOG_SLOTS) {
        r = &g_waitlog[n];
        r->tid = tid; r->ordinal = (uint32_t)ordinal; r->object = object;
        r->caller = caller; r->caller2 = caller2;
        g_waitlog_n = n + 1;
    }
    if (r) {
        r->waits++;
        r->total_ms += ms;
        if (ms > r->max_ms) r->max_ms = ms;
        r->last_timeout_ms = asked_ms;
        if (status == 0x102u) r->timeouts++;
    }
    LeaveCriticalSection(&g_waitlog_cs);
}

void waitlog_signal_record(ULONG ordinal, uint32_t object, uint32_t caller)
{
    long i, n;
    EnterCriticalSection(&g_waitlog_cs);
    n = g_waitsig_n;
    for (i = 0; i < n; i++)
        if (g_waitsig[i].object == object && g_waitsig[i].ordinal == (uint32_t)ordinal
            && g_waitsig[i].caller == caller) {
            g_waitsig[i].signals++;
            LeaveCriticalSection(&g_waitlog_cs);
            return;
        }
    if (n < WAITSIG_SLOTS) {
        g_waitsig[n].object = object;
        g_waitsig[n].ordinal = (uint32_t)ordinal;
        g_waitsig[n].caller = caller;
        g_waitsig[n].signals = 1;
        g_waitsig_n = n + 1;
    }
    LeaveCriticalSection(&g_waitlog_cs);
}

/* Called from the DPC runner, which is not in the kernel-call path. */
void xbox_waitlog_dpc(uint32_t routine);
void xbox_waitlog_dpc(uint32_t routine)
{
    long i, n;
    if (!waitlog_on()) return;
    EnterCriticalSection(&g_waitlog_cs);
    n = g_waitdpc_n;
    for (i = 0; i < n; i++)
        if (g_waitdpc[i].routine == routine) {
            g_waitdpc[i].runs++;
            LeaveCriticalSection(&g_waitlog_cs);
            return;
        }
    if (n < WAITDPC_SLOTS) {
        g_waitdpc[n].routine = routine;
        g_waitdpc[n].runs = 1;
        g_waitdpc_n = n + 1;
    }
    LeaveCriticalSection(&g_waitlog_cs);
}

void xbox_waitlog_report(void);
void xbox_waitlog_report(void)
{
    long i, n;
    static WaitRow prev[WAITLOG_SLOTS];
    static SigRow  prevs[WAITSIG_SLOTS];
    static long long last_ms;
    long long now = (long long)GetTickCount64();
    double secs;
    if (!waitlog_on()) return;
    if (!last_ms) { last_ms = now; return; }
    secs = (double)(now - last_ms) / 1000.0;
    if (secs < 0.001) return;
    last_ms = now;
    EnterCriticalSection(&g_waitlog_cs);
    n = g_waitlog_n;
    recomp_log_i(RL_INFO, WAITLOG, " %.1f s window\n", secs);
    for (i = 0; i < n; i++) {
        WaitRow *r = &g_waitlog[i];
        unsigned long long dw = r->waits - prev[i].waits;
        unsigned long long dt = r->timeouts - prev[i].timeouts;
        long long dms = r->total_ms - prev[i].total_ms;
        prev[i] = *r;
        if (!dw) continue;
        recomp_log_i(RL_INFO, WAITLOG, " tid %-6llu ord %-3u obj 0x%08X from 0x%08X"
                "%s%08X:"
                " %.1f waits/s (%llu), %llu timeouts (%.0f%%), %.0f ms/s inside,"
                " %.1f ms each, asked %s (%lld), max %lld ms\n",
                r->tid, r->ordinal, r->object, r->caller,
                r->caller2 ? " via 0x" : "", r->caller2,
                (double)dw / secs, (unsigned long long)dw,
                (unsigned long long)dt, dw ? 100.0 * (double)dt / (double)dw : 0.0,
                (double)dms / secs, (double)dms / (double)dw,
                r->last_timeout_ms < 0 ? "forever" : "a timeout",
                r->last_timeout_ms, r->max_ms);
    }
    n = g_waitsig_n;
    for (i = 0; i < n; i++) {
        unsigned long long ds = g_waitsig[i].signals - prevs[i].signals;
        prevs[i] = g_waitsig[i];
        if (!ds) continue;
        recomp_log_i(RL_INFO, WAITLOG, " signal ord %-3u obj 0x%08X from 0x%08X:"
                " %.1f/s (%llu)\n",
                g_waitsig[i].ordinal, g_waitsig[i].object, g_waitsig[i].caller,
                (double)ds / secs, (unsigned long long)ds);
    }
    n = g_waitdpc_n;
    for (i = 0; i < n; i++) {
        static DpcRow prevd[WAITDPC_SLOTS];
        unsigned long long dr = g_waitdpc[i].runs - prevd[i].runs;
        prevd[i] = g_waitdpc[i];
        if (!dr) continue;
        recomp_log_i(RL_INFO, WAITLOG, " dpc routine 0x%08X ran %.1f/s (%llu)\n",
                g_waitdpc[i].routine, (double)dr / secs,
                (unsigned long long)dr);
    }
    LeaveCriticalSection(&g_waitlog_cs);
}

/* Kernel calls that can block: the lock is dropped across them so another
 * guest thread can make the progress this one is waiting for.
 *
 * NtSuspendThread (231) and NtResumeThread (224) are not here: whether they
 * give the lock up depends on the thread they name, so their bridges decide
 * (bridge_NtSuspendThread, bridge_NtResumeThread). Here they gave it up every
 * time, to whichever guest thread was queued, and on the console neither lets
 * a lower-priority thread run. CRI's lock relies on that: it raises its
 * holder to time-critical and resumes a spinner, and its unlock suspends it,
 * so on the console nothing below the holder runs while it is held. Dropping
 * the lock at both calls let the game's main thread in during about one hold
 * in ninety on Linux and one in twenty-five on Windows, and into the ADX
 * watchdog's recovery of a stream while the stream's error code was set,
 * where its check of that code stops the game on its "disc can't be read"
 * path (issue #1).
 *
 * PsCreateSystemThreadEx (255) isn't here either: it gives the lock up around
 * a spawn, and only there (bridge_PsCreateSystemThreadEx). Its first call
 * spawns nothing -- it runs the game's main thread there and then -- and
 * with the lock given up for every call, the game's code ran without it from
 * the main thread's start to its first blocking call. */
int kernel_call_blocks(ULONG ordinal)
{
    return (kernel_call_flags(ordinal) & K_BLOCK) != 0;
}


/* ---- what each guest thread is doing ------------------------------------
 *
 * The per-ordinal counters say what the title is asking the kernel for, and
 * that was enough to see it polling -- lock, unlock, sleep, repeat. It is not
 * enough to see WHY, because the answer is on another thread: something the
 * poller is waiting for is not happening. A count aggregated across every
 * thread cannot show that; it hides the one thread that stopped.
 *
 * So each thread leaves its last call here, with a timestamp. A thread that
 * has been inside NtWaitForSingleObject for forty seconds names both the
 * stuck thread and the object it is stuck on, which is the whole question.
 */
#define KTHREAD_SLOTS 32
static KThreadState g_kthreads[KTHREAD_SLOTS];
static volatile long g_kthread_n;
static RECOMP_TLS KThreadState *t_kthread;

uint32_t gcs_caller(void)
{
    return t_kthread ? t_kthread->caller : 0u;
}
/* The same, for the heap's [MMTRACE] lines (xbox_heap.c). */
uint32_t kernel_guest_caller(void)
{
    return gcs_caller();
}

/* Taken at once, as threads starting take theirs without the guest lock. */
KThreadState *kthread_slot(void)
{
    if (!t_kthread) {
        long i = __atomic_fetch_add(&g_kthread_n, 1, __ATOMIC_ACQ_REL);
        if (i < KTHREAD_SLOTS) {
            g_kthreads[i].tid = (unsigned long long)(uintptr_t)GetCurrentThreadId();
            t_kthread = &g_kthreads[i];
        } else {
            t_kthread = &g_kthreads[KTHREAD_SLOTS - 1];
        }
    }
    return t_kthread;
}
KThreadState *kthread_current(void)
{
    return t_kthread;
}

/* A thread the bridge has spawned, as it starts: in the report as starting
 * (no calls yet), with its routine's guest address where a call's caller
 * goes, and its first context, as PsCreateSystemThreadEx's spawn line gives
 * them. Its first kernel call writes over the time and the caller. */
void kthread_starting(uint32_t routine, uint32_t ctx1)
{
    KThreadState *k = kthread_slot();
    k->caller = routine;
    k->start_ctx = ctx1;
    k->entered_ms = (long long)GetTickCount64();
    k->left_ms = 0;
}

/* The calling thread's esp at a kernel call, for the minute's [MEM] line:
 * the deepest it has been on the stack it is on now (thread_guest_stack). A
 * new stack starts again from this call, as the OHCI controller's thread
 * can take a different slice for its next interrupt. */
void kthread_note_stack(KThreadState *k)
{
    uint32_t size, top = thread_guest_stack(&size);
    if (!g_esp || g_esp > top) return;
    if (k->stack_top != top) {
        k->stack_size = size;
        k->stack_top = top;
        k->low_esp = g_esp;
    } else if (g_esp < k->low_esp) {
        k->low_esp = g_esp;
    }
}

/* Exposed so the crash handler can print it too: a fault is a hang's twin --
 * both are "something went wrong somewhere else", and both are answered by
 * what every other thread was doing at that moment. */
void kthread_report(void);
void xbox_kernel_thread_report(void);
void xbox_kernel_thread_report(void) { kthread_report(); }

/* Say so when the picture stops, and say who stopped it.
 *
 * Every freeze so far has cost a round trip: the game stops, the log says
 * nothing in particular, and finding the stuck thread means another build
 * with another probe in it. The information needed is the same every time --
 * which threads exist, what each last asked the kernel for, and what guest
 * code each is executing right now -- so gather it unconditionally the moment
 * the frame counter stops moving.
 *
 * Four seconds, because the title's own loading pauses are shorter than that
 * and a frozen game is not going to un-freeze at five. Repeats every ten
 * seconds while it lasts, so a log from a player who walked away is bounded.
 *
 * Runs on the report thread (kernel_report_thread), which takes no guest
 * lock to do any of this -- deliberately, since the thread being diagnosed
 * is quite likely the one holding it. */
static void kernel_freeze_watch(void)
{
    extern unsigned long nv2a_gl_progress(void) __attribute__((weak));
    extern uint32_t nv2a_gl_flips(void) __attribute__((weak));
    static unsigned long last_frames;
    static long long since, said;
    long long now = (long long)GetTickCount64();
    unsigned long frames;

    if (!nv2a_gl_progress) return;
    frames = nv2a_gl_progress();
    if (!since || frames != last_frames) {
        last_frames = frames; since = now; said = 0;
        return;
    }
    if (now - since < 4000) return;
    if (said && now - said < 10000) return;
    said = now;

    /* The frame named is the title's own. The count watched has more in it:
     * the frames the start-up shader build showed before the title's first. */
    recomp_log_more("\n");
    recomp_log_i(RL_ERROR, FROZEN, " nothing has been presented for %lld ms "
                    "(still at frame %lu). Every guest thread:\n",
            now - since, nv2a_gl_flips ? (unsigned long)nv2a_gl_flips() : frames);
    {   extern void mcpx_apu_debug_print(const char *, const char *) __attribute__((weak));
        unsigned araised, aclaimed;
        if (mcpx_apu_debug_print)
            mcpx_apu_debug_print("frozen_audio", "  [" RL_TAG_FROZEN "] APU: ");
        uint64_t site = __atomic_load_n(&last_apu_interrupt, __ATOMIC_RELAXED);
        if (site)
            recomp_log_i(RL_ERROR, FROZEN, " last APU interrupt at a back edge: tid %u, 0x%08X\n",
                         (unsigned)(site >> 32), (unsigned)site);
        kernel_apu_counts(&araised, &aclaimed);
        recomp_log_i(RL_ERROR, FROZEN, " APU interrupts: %u raised, %u claimed by "
                        "the title's ISR\n", araised, aclaimed);
    }
    /* In the first-frame freeze (known bug 16) the display interrupt declined
     * for good: masked by its own routine, waiting for a DPC that never ran.
     * Queued minus run is what is waiting, so a masked interrupt with nothing
     * waiting is a DPC that was lost. */
    {   unsigned long queued, run, raised, claimed, declined;
        long waiting;
        uint32_t enabled;
        kernel_dpc_counts(&queued, &run, &waiting);
        kernel_vblank_counts(&raised, &claimed, &declined, &enabled);
        recomp_log_i(RL_ERROR, FROZEN, " display interrupts: %lu raised, %lu claimed, "
                        "%lu declined since the last claim; PMC_INTR_EN_0 = "
                        "0x%08X. DPCs: %lu queued, %lu run, %ld waiting\n",
                raised, claimed, declined, enabled, queued, run, waiting);
    }
    /* A software method in flight is done once the title's handler has
     * cleared PGRAPH_INTR's error bit and turned PGRAPH_FIFO's access bit
     * back on (kernel_pgraph_tick), and D3D sleeps until it is: a freeze in
     * that wait shows here. */
    {   unsigned long raised, waiting;
        int in_flight;
        uint32_t param, intr, fifo;
        char what[48];
        kernel_swm_counts(&raised, &waiting, &in_flight, &param, &intr, &fifo);
        if (in_flight) snprintf(what, sizeof what, "parameter %u in flight", param);
        else snprintf(what, sizeof what, "none in flight");
        recomp_log_i(RL_ERROR, FROZEN, " software methods: %lu raised, %s, %lu waiting; "
                        "PGRAPH_INTR = 0x%08X, PGRAPH_FIFO = 0x%08X\n",
                raised, what, waiting, intr, fifo);
    }
    kthread_report();
}

void kthread_report(void)
{
    long long now = (long long)GetTickCount64();
    long i, n = __atomic_load_n(&g_kthread_n, __ATOMIC_ACQUIRE);
    recomp_log_i(RL_INFO, THREADS, " %ld guest threads have started or called the "
                    "kernel:\n", n);
    for (i = 0; i < n && i < KTHREAD_SLOTS; i++) {
        const KThreadState *k = &g_kthreads[i];
        long long age = now - (k->left_ms ? k->left_ms : k->entered_ms);
        /* Mark the caller's own row. In a crash report the table names six
         * threads and the one that matters is the one that faulted; without
         * this the reader has to guess which, and the last kernel call that
         * thread made is the likeliest source of a pointer it should not
         * have been given. */
        const char *mark = (k == t_kthread) ? "->" : "  ";
        /* A thread spawned and not yet at its first kernel call. One stuck
         * there (known bug 49: stopped inside its TIB's allocation) used to
         * be missing from this list, and only a log of a good start beside
         * it showed that. */
        if (!k->calls)
            recomp_log_text(RL_INFO, KERNEL, "  %s tid %-6llu starting, worker 0x%08X (ctx=0x%08X)  "
                    "for %lld ms\n", mark, k->tid, k->caller, k->start_ctx, age);
        else
            recomp_log_text(RL_INFO, KERNEL, "  %s tid %-6llu ordinal %-4u from 0x%08X  %s %lld ms  "
                    "(%llu calls)\n",
                    mark, k->tid, k->ordinal, k->caller,
                    k->left_ms ? "idle for" : "INSIDE for", age,
                    (unsigned long long)k->calls);
    }
}

/* The minute's third [MEM] line: each thread's deepest at a kernel call
 * (kthread_note_stack), of the size of the stack it was on. */
static void kernel_memory_stacks(void)
{
    char line[2048];
    size_t len = 0;
    long i, n = __atomic_load_n(&g_kthread_n, __ATOMIC_ACQUIRE);

    line[0] = '\0';
    for (i = 0; i < n && i < KTHREAD_SLOTS && len + 1 < sizeof line; i++) {
        const KThreadState *k = &g_kthreads[i];
        uint32_t top = k->stack_top, low = k->low_esp, size = k->stack_size;
        if (!top || !low || low > top) continue;
        len += (size_t)snprintf(line + len, sizeof line - len, "%stid %llu %u of %u KB",
                                len ? ", " : "", k->tid, (top - low) / 1024, size / 1024);
    }
    recomp_log_i(RL_INFO, MEM, " stacks, the deepest at a kernel call: %s\n",
            len ? line : "no calls yet");
}

/* The game's memory, once a minute and always on (row 16's memory manager is
 * sized from these, and a killed run never reaches anything said at exit):
 *
 *   [MEM] t=60.0s: the heap by call: pool 1234 KB (peak 1300) in 210, ...
 *   [MEM] contiguous: 20480 KB live (peak 22528) in 96, 30720 KB of the window reached
 *   [MEM] stacks, the deepest at a kernel call: tid 4242 37 of 8192 KB, ...
 *
 * On the report thread, which takes no lock for them: the figures are read as
 * they stand, a moment apart at worst. */
static void kernel_memory_minute(void)
{
    static struct report_window memory = REPORT_WINDOW(REPORT_MINUTE_MS, REPORT_FIXED);
    long long tick = recomp_report_tick();
    uint32_t live, peak, high, blocks;

    if (!tick) tick = (long long)GetTickCount64();
    if (!recomp_report_due(&memory, tick)) return;

    xbox_heap_report(host_info_seconds());
    if (xbox_mmtrace_on()) {
        XBOX_MM_STATISTICS s;
        xbox_mirror_report();
        if (xbox_MmQueryStatistics(&s) == STATUS_SUCCESS)
            recomp_log_i(RL_INFO, MEM, " guest pages: %u of %u available, %u pool, %u stack,"
                         " %u image, virtual bytes %u committed of %u reserved\n",
                         (unsigned)s.AvailablePages, (unsigned)s.TotalPhysicalPages,
                         (unsigned)s.PoolPagesCommitted, (unsigned)s.StackPagesCommitted,
                         (unsigned)s.ImagePagesCommitted, (unsigned)s.VirtualMemoryBytesCommitted,
                         (unsigned)s.VirtualMemoryBytesReserved);
    }
    xbox_ContiguousUsage(&live, &peak, &high, &blocks);
    recomp_report_i(RC_FIELDS(contiguous, RC(live_bytes, live), RC(peak_bytes, peak),
                              RC(blocks, blocks), RC(high_bytes, high)), MEM, " contiguous: %u KB live (peak %u) in %u, %u KB of the window "
                    "reached\n", live / 1024, peak / 1024, blocks, high / 1024);
    kernel_memory_stacks();
}

/* How long the guest has been stuck, in milliseconds, or 0 if it has not.
 *
 * The shape of the loading-screen hang is several threads sitting inside
 * blocking kernel calls together while one spins on a critical section. A
 * single thread waiting a long time is ordinary -- a worker with nothing to do
 * waits forever and should. Two or more waiting together, with none of them
 * having moved, is the knot. So: the second-largest time-inside among threads
 * currently inside a blocking call. Zero when fewer than two are waiting.
 */
int kthread_all_stuck_ms(void)
{
    long long now = (long long)GetTickCount64();
    long i, n = g_kthread_n;
    long long best = 0, second = 0;

    for (i = 0; i < n && i < KTHREAD_SLOTS; i++) {
        const KThreadState *k = &g_kthreads[i];
        long long age;
        if (k->left_ms) continue;                 /* not inside a call */
        /* NtSuspendThread (231), NtResumeThread (224) and
         * PsCreateSystemThreadEx (255) count as waits here, as they did
         * before their bridges took over the lock decision: a thread parked
         * in its own suspend is waiting like any other. */
        unsigned flags = kernel_call_flags(k->ordinal);
        if (!(flags & (K_BLOCK | K_STALL_ONLY)) || (flags & K_SPIN))
            continue;
        age = now - k->entered_ms;
        if (age > best) { second = best; best = age; }
        else if (age > second) second = age;
    }
    return (int)second;
}

/* A kernel call made without the guest lock, said once for each thread and
 * ordinal.
 *
 * The guest lock is the console's one processor: the title's code, its
 * interrupt routines and its DPCs all run holding it, and the kernel's state
 * here -- the DPC queue, the thread table above, a synchronize routine's
 * exclusion -- is guarded by that alone. A thread that calls in without it
 * is running the title's code beside another. The USB interrupt did, until
 * it took the lock like every other (ohci_call_isr in src/usb/ohci.c), and
 * its DPC overwrote the vblank's. This should never print; if it does, it
 * names the next race of that kind. */
void kernel_call_unlocked(ULONG ordinal, uint32_t caller)
{
    static RECOMP_TLS unsigned char said[(XBOX_KERNEL_THUNK_TABLE_SIZE + 7) / 8];

    if (ordinal >= XBOX_KERNEL_THUNK_TABLE_SIZE) return;
    if (said[ordinal / 8] & (1u << (ordinal % 8))) return;
    said[ordinal / 8] |= (unsigned char)(1u << (ordinal % 8));
    recomp_log_i(RL_INFO, LOCK, " thread %lu made kernel call %u (from guest 0x%08X) "
                    "without the guest lock\n",
            (unsigned long)GetCurrentThreadId(), (unsigned)ordinal, caller);
}

/* ---- Take-overs at the calls that give the guest lock up ----------------
 *
 * The guest lock is given up around every call on kernel_call_blocks' list,
 * whether or not the call then has to wait. The console switches threads only
 * when a call does wait: a wait on an object that is already signalled, or a
 * critical section that is free, returns with the thread still running, and
 * only a thread above it could have taken the processor in the meantime.
 * Here, whichever guest thread is queued for the lock can get in at any call
 * on the list. Issue #1 was that, at NtSuspendThread and NtResumeThread
 * (3a74bfa took those two off the list); the rest of the list still does it.
 *
 * Giving the lock up only when a call has to wait would change every thread's
 * timing (broader-fixes/CODEBASE.md, R6), so this counts first how often it
 * matters, for the [LOCK] report under RECOMP_LOCK_WATCH: at each call on the
 * list, whether another guest thread took the lock before the caller had it
 * back, whether the call had to wait, and the taker's priority against the
 * caller's. With the report off, none of it runs.
 *
 * Whether a call had to wait is said by the code that decides it, through
 * xbox_kernel_call_waited: a critical section that wasn't free
 * (kernel_rtl.c), a wait whose objects weren't ready (kernel_sync.c, and
 * xbox_dispatcher_wait for the title's own events and timers), a delay that
 * isn't a yield (kernel_thread.c), an alertable wait that ran an APC instead
 * (kernel_apc.c). The file calls say nothing: whether the console's thread
 * waits there depends on the drive and on whether the title asked for the
 * request to complete later, neither of which is modelled here (the read is
 * made at once and its completion signalled after). They count as not known.
 *
 * Only the first guest thread to take the lock after a call gave it up takes
 * it over from that call, so each take-over is counted once, at the call
 * that let it happen. A take that delivers an interrupt or a DPC, on the
 * timer, USB or GPU thread, is not one: on the console an interrupt comes
 * between any two instructions, and it isn't a switch of threads. A thread
 * counts as a guest thread once it has made a kernel call outside an
 * interrupt, DPC or synchronize routine, which those three never do. */
#define KERNEL_CALL_WAIT_UNKNOWN (-1)
static RECOMP_TLS int t_call_wait = KERNEL_CALL_WAIT_UNKNOWN;
static RECOMP_TLS int t_guest_thread;
void kernel_sched_note_guest_thread(void)
{
    t_guest_thread = 1;
}
/* The call that last gave the lock up, until a guest thread takes the lock
 * over or the caller has it back. Read and written only under the lock. */
static KThreadState *g_call_given_up;
/* Per ordinal, since the start: calls that gave the lock up, calls at which
 * another guest thread took it over, and of those, the ones that had to wait
 * and the ones that didn't, by the taker's priority against the caller's. */
typedef struct {
    unsigned long gave_up, taken, waited, no_wait, no_wait_below, no_wait_at;
} KernelCallLock;
static KernelCallLock g_call_lock[XBOX_KERNEL_THUNK_TABLE_SIZE];

void xbox_kernel_call_waited(int waited)
{
    t_call_wait = waited ? 1 : 0;
}
int xbox_kernel_call_watched(void)
{
    return lock_watch();
}

/* xbox_guest_lock_acquire, on a change of hands. */
static void kernel_call_take_over(void)
{
    KThreadState *k = g_call_given_up;
    if (!k || !t_guest_thread || k == t_kthread)
        return;
    k->lock_taker_prio = xbox_thread_guest_priority(GetCurrentThread());
    k->lock_taken = 1;
    g_call_given_up = NULL;
}


/* Before a call on the list gives the lock up. 1 if it is counted: the
 * report is on, and the caller is a thread holding the lock, not an
 * interrupt or DPC routine. */
int kernel_call_give_up(KernelCallGiveUp *up)
{
    KThreadState *k = t_kthread;
    if (!k || !t_guest_holds || t_in_callback || !lock_watch())
        return 0;
    up->given_up = g_call_given_up;
    up->wait = t_call_wait;
    up->taken = k->lock_taken;
    up->taker_prio = k->lock_taker_prio;
    k->lock_taken = 0;
    g_call_given_up = k;
    t_call_wait = KERNEL_CALL_WAIT_UNKNOWN;
    return 1;
}

/* After it, with the lock back. A thread that has dropped to idle priority
 * in the call doesn't take the lock back where idle threads run without it
 * (RECOMP_LOCK_IDLE=0), and then touches nothing shared here. */
void kernel_call_back(ULONG ordinal, const KernelCallGiveUp *up)
{
    KThreadState *k = t_kthread;
    int untaken;
    if (!t_guest_holds) {
        t_call_wait = up->wait;
        return;
    }
    untaken = g_call_given_up == k;
    if (ordinal < XBOX_KERNEL_THUNK_TABLE_SIZE) {
        KernelCallLock *c = &g_call_lock[ordinal];
        __atomic_add_fetch(&c->gave_up, 1, __ATOMIC_RELAXED);
        if (k->lock_taken) {
            __atomic_add_fetch(&c->taken, 1, __ATOMIC_RELAXED);
            if (t_call_wait == 1) {
                __atomic_add_fetch(&c->waited, 1, __ATOMIC_RELAXED);
            } else if (t_call_wait == 0) {
                int prio = xbox_thread_guest_priority(GetCurrentThread());
                __atomic_add_fetch(&c->no_wait, 1, __ATOMIC_RELAXED);
                if (k->lock_taker_prio < prio)
                    __atomic_add_fetch(&c->no_wait_below, 1, __ATOMIC_RELAXED);
                else if (k->lock_taker_prio == prio)
                    __atomic_add_fetch(&c->no_wait_at, 1, __ATOMIC_RELAXED);
            }
        }
    }
    /* Nobody took it over: an outer call of this thread's that gave the lock
     * up is still out, and still waits to be taken over. */
    g_call_given_up = untaken ? up->given_up : NULL;
    k->lock_taken = up->taken;
    k->lock_taker_prio = up->taker_prio;
    t_call_wait = up->wait;
}

/* For xbox_guest_lock_stats: the take-overs since its last report, one line
 * for each call with any. A take-over at a call that didn't wait, by a thread
 * below the caller, is a switch the console never makes. By a thread at the
 * caller's priority it makes one only at the end of a time slice, or at a
 * delay of zero, which yields to such a thread. */
static void kernel_call_lock_report(void)
{
    static KernelCallLock seen[XBOX_KERNEL_THUNK_TABLE_SIZE];
    static KernelCallLock d[XBOX_KERNEL_THUNK_TABLE_SIZE];
    unsigned long gave_up = 0, taken = 0;
    int i;
    for (i = 0; i < XBOX_KERNEL_THUNK_TABLE_SIZE; i++) {
        const KernelCallLock *c = &g_call_lock[i];
        KernelCallLock now;
        now.gave_up       = __atomic_load_n(&c->gave_up, __ATOMIC_RELAXED);
        now.taken         = __atomic_load_n(&c->taken, __ATOMIC_RELAXED);
        now.waited        = __atomic_load_n(&c->waited, __ATOMIC_RELAXED);
        now.no_wait       = __atomic_load_n(&c->no_wait, __ATOMIC_RELAXED);
        now.no_wait_below = __atomic_load_n(&c->no_wait_below, __ATOMIC_RELAXED);
        now.no_wait_at    = __atomic_load_n(&c->no_wait_at, __ATOMIC_RELAXED);
        d[i].gave_up       = now.gave_up - seen[i].gave_up;
        d[i].taken         = now.taken - seen[i].taken;
        d[i].waited        = now.waited - seen[i].waited;
        d[i].no_wait       = now.no_wait - seen[i].no_wait;
        d[i].no_wait_below = now.no_wait_below - seen[i].no_wait_below;
        d[i].no_wait_at    = now.no_wait_at - seen[i].no_wait_at;
        seen[i] = now;
        gave_up += d[i].gave_up;
        taken += d[i].taken;
    }
    recomp_report_text(RC_FIELDS(lock_calls, RC(released, gave_up), RC(taken, taken)),
            LOCK, "        %lu calls gave the guest lock up, and another guest thread "
                    "took it over at %lu of them\n", gave_up, taken);
    for (i = 0; i < XBOX_KERNEL_THUNK_TABLE_SIZE; i++) {
        if (!d[i].taken) continue;
        recomp_log_text(RL_INFO, LOCK, "        kernel call %d: another guest thread took the lock at "
                        "%lu of %lu calls: %lu that didn't wait (%lu by a thread below "
                        "the caller's priority, %lu at it), %lu that waited, %lu not "
                        "known\n",
                i, d[i].taken, d[i].gave_up, d[i].no_wait, d[i].no_wait_below,
                d[i].no_wait_at, d[i].waited,
                d[i].taken - d[i].waited - d[i].no_wait);
    }
}
