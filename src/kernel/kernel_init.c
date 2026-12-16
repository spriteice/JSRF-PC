/*
 * kernel_init.c - The kernel layer's start and end, and its log
 *
 * This file provides:
 *   - xbox_kernel_init() - makes the log, before any game code runs
 *   - xbox_kernel_shutdown() - says the layer is going
 *   - xbox_log() - the log itself (xbox_kernel.log, or stderr), written
 *     as the engine's other log is, by the log's own thread
 *     (src/platform/recomp_log.h): a line is a piece of its own, so no
 *     lock keeps threads' lines apart, and no thread waits for the file;
 *     and a place in the code that logs more than ten lines a second has
 *     the rest held back and counted
 *
 * The game's kernel imports are routed by kernel_bridge.c:
 * xbox_kernel_bridge_init() routes each slot of the game's thunk table to its
 * bridge_* function, in the kernel file of its subsystem.
 */

#include "kernel.h"
#include "platform/hash.h"
#include "platform/recomp_log.h"
#include "platform/switches.h"
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <time.h>

/* ============================================================================
 * Logging Implementation
 * ============================================================================ */

static int   g_log_file = -1;        /* recomp_log_file's number, or -1: stderr */
static int   g_log_level = XBOX_LOG_INFO;

static const char* xbox_log_level_str(int level)
{
    switch (level) {
        case XBOX_LOG_ERROR: return "ERROR";
        case XBOX_LOG_WARN:  return "WARN ";
        case XBOX_LOG_INFO:  return "INFO ";
        case XBOX_LOG_DEBUG: return "DEBUG";
        case XBOX_LOG_TRACE: return "TRACE";
        default:             return "?????";
    }
}

/* ---- Each place's limit ---------------------------------------------------
 *
 * A line at ERROR, WARN or INFO is written at most XBOX_LOG_PER_SECOND
 * times in a second of the clock from the place in the code that logs it,
 * and the rest are held back and counted. A place is its format string,
 * which every caller gives as a literal. The next line written from a place
 * is led by one saying how many were held back from it; and every ten
 * seconds, so is a place gone quiet: the log's own thread asks
 * (recomp_log_on_report). DEBUG and TRACE lines are not limited: they are
 * written only when XBOX_LOG_LEVEL asks for them, to see every call.
 *
 * Why: a guest loop around a call that fails can log thousands of lines a
 * second. In two of b3's Ally X plays the C runtime's thread wrapper tried
 * NtSuspendThread on handle 0 again and again, with an error line each time,
 * about 8,900 of them in under a second: more than the thread's ring holds,
 * so the log dropped 6,134 (src/platform/recomp_log.h). A run writes about
 * ten lines here, and none of them is held. */
#define XBOX_LOG_PER_SECOND 10
#define XBOX_LOG_PLACES     512    /* places counted; a line from one past them isn't limited */

struct xbox_log_place {
    const char *fmt;               /* the place, or NULL while this entry is free */
    const char *subsystem;         /* its first line's, for the line saying what it held */
    int level;
    unsigned long long window;     /* the second of the clock it counts, above
                                    * XBOX_LOG_COUNT_BITS, and the lines written in it
                                    * below: one word, changed whole */
    unsigned held;                 /* held back since it last said so */
};
#define XBOX_LOG_COUNT_BITS 8      /* holds XBOX_LOG_PER_SECOND */
_Static_assert(XBOX_LOG_PER_SECOND < (1 << XBOX_LOG_COUNT_BITS), "the count fits below the second");
static struct xbox_log_place g_places[XBOX_LOG_PLACES];

static struct xbox_log_place *xbox_log_place_of(const char *fmt, int level, const char *subsystem)
{
    size_t h = hash_mul_ptr((uintptr_t)fmt >> 3);
    unsigned i;
    for (i = 0; i < XBOX_LOG_PLACES; i++) {
        struct xbox_log_place *p = &g_places[(h + i) % XBOX_LOG_PLACES];
        const char *was = __atomic_load_n(&p->fmt, __ATOMIC_ACQUIRE);
        if (!was && __atomic_compare_exchange_n(&p->fmt, &was, fmt, 0,
                                                __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            p->level = level;
            __atomic_store_n(&p->subsystem, subsystem, __ATOMIC_RELEASE);
            return p;
        }
        if (was == fmt)
            return p;
    }
    return NULL;
}

/* -1 when this line is held back; else how many were held before it.
 *
 * The second and its count are one word, changed by a compare-exchange, so a
 * line is written only when the count it saw is still the place's: a line
 * from another thread can't land between the second's turn and its count's
 * start again. And the second only goes forward: a thread that read the
 * clock just before it turned, and gets here after another thread has begun
 * the next second, counts its line in that next second. Before (b3 row 11's
 * follow-up, f1ca0b6), such a thread moved the second back and started its
 * count again, and the next thread moved it forward and started it again,
 * so a second could write more than ten: GitHub's run 176 caught it under
 * the thread sanitizer, 22 lines in 2 seconds. */
static long long xbox_log_place_due(struct xbox_log_place *p)
{
    const unsigned long long one = 1, count = (one << XBOX_LOG_COUNT_BITS) - 1;
    unsigned long long second = GetTickCount64() / 1000u;
    unsigned long long was = __atomic_load_n(&p->window, __ATOMIC_RELAXED), now;
    do {
        if ((was >> XBOX_LOG_COUNT_BITS) < second)
            now = (second << XBOX_LOG_COUNT_BITS) | 1;      /* a new second, and its first line */
        else if ((was & count) < XBOX_LOG_PER_SECOND)
            now = was + 1;                                  /* one more in the place's second */
        else {
            __atomic_add_fetch(&p->held, 1, __ATOMIC_RELAXED);
            return -1;
        }
    } while (!__atomic_compare_exchange_n(&p->window, &was, now, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED));
    return __atomic_exchange_n(&p->held, 0, __ATOMIC_RELAXED);
}

/* One whole line, as one piece. */
static void xbox_log_line(int level, const char *subsystem, const char *text)
{
    char timestamp[32];
    SYSTEMTIME st;

    GetLocalTime(&st);
    snprintf(timestamp, sizeof(timestamp), "%02d:%02d:%02d.%03d",
        st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    if (g_log_file >= 0)
        recomp_log_to(g_log_file, "[%s] %s [%-6s] %s\n", timestamp, xbox_log_level_str(level), subsystem, text);
    else {
        enum recomp_level severity = level == XBOX_LOG_ERROR ? RL_ERROR
                                   : level == XBOX_LOG_WARN ? RL_WARN : RL_INFO;
        recomp_log_text(severity, KERNEL, "[%s] %s [%-6s] %s\n",
                        timestamp, xbox_log_level_str(level), subsystem, text);
    }
}

/* What each place has held back since it last said so: on the log's own
 * thread every ten seconds, and at the process's end. */
static void xbox_log_held(void)
{
    unsigned i;
    for (i = 0; i < XBOX_LOG_PLACES; i++) {
        struct xbox_log_place *p = &g_places[i];
        const char *fmt = __atomic_load_n(&p->fmt, __ATOMIC_ACQUIRE);
        const char *subsystem = __atomic_load_n(&p->subsystem, __ATOMIC_ACQUIRE);
        char text[300];
        unsigned held;
        if (!fmt || !subsystem || !__atomic_load_n(&p->held, __ATOMIC_RELAXED))
            continue;
        held = __atomic_exchange_n(&p->held, 0, __ATOMIC_RELAXED);
        if (!held)
            continue;
        snprintf(text, sizeof text, "%u more held back, at most %d a second, of: %.200s",
                 held, XBOX_LOG_PER_SECOND, fmt);
        xbox_log_line(p->level, subsystem, text);
    }
}

void xbox_log(int level, const char* subsystem, const char* fmt, ...)
{
    va_list args, again;
    char stack[1024], *text = stack;
    long long held = 0;
    int n;

    if (level > g_log_level)
        return;
    if (level <= XBOX_LOG_INFO) {
        struct xbox_log_place *p = xbox_log_place_of(fmt, level, subsystem);
        if (p && (held = xbox_log_place_due(p)) < 0)
            return;
    }

    /* The message, then the whole line as one piece. */
    va_start(args, fmt);
    va_copy(again, args);
    n = vsnprintf(stack, sizeof stack, fmt, args);
    if (n >= (int)sizeof stack) {
        char *heap = (char *)malloc((size_t)n + 1);
        if (heap) {
            vsnprintf(heap, (size_t)n + 1, fmt, again);
            text = heap;
        }
    }
    va_end(again);
    va_end(args);

    if (held > 0) {
        char lead[80];
        snprintf(lead, sizeof lead, "%lld more like the next held back, at most %d a second",
                 held, XBOX_LOG_PER_SECOND);
        xbox_log_line(level, subsystem, lead);
    }
    xbox_log_line(level, subsystem, text);
    if (text != stack)
        free(text);
}

/* ============================================================================
 * xbox_kernel_init - Initialize the kernel replacement layer
 *
 * Must be called before any game code runs. Opens the log (xbox_kernel.log,
 * at the level XBOX_LOG_LEVEL names) and says the layer is ready.
 * ============================================================================ */

void xbox_kernel_init(void)
{
    static int once;

    /* Make the log file, or fall back to stderr */
    g_log_file = recomp_log_file("xbox_kernel.log");
    if (!once++) {
        recomp_log_on_report(xbox_log_held);
        atexit(xbox_log_held);
    }

    /* Set log level from environment variable if present */
    const char* log_env = sw_text(SW_XBOX_LOG_LEVEL);
    if (log_env) {
        g_log_level = atoi(log_env);
        if (g_log_level < XBOX_LOG_ERROR) g_log_level = XBOX_LOG_ERROR;
        if (g_log_level > XBOX_LOG_TRACE) g_log_level = XBOX_LOG_TRACE;
    }

    xbox_log(XBOX_LOG_INFO, XBOX_LOG_THUNK,
        "=== Xbox Kernel Replacement Layer initializing ===");
    xbox_log(XBOX_LOG_INFO, XBOX_LOG_THUNK,
        "Kernel version: %u.%u.%u.%u (emulated)",
        xbox_KrnlVersion.Major, xbox_KrnlVersion.Minor,
        xbox_KrnlVersion.Build, xbox_KrnlVersion.Qfe);

    xbox_log(XBOX_LOG_INFO, XBOX_LOG_THUNK,
        "=== Xbox Kernel Replacement Layer ready ===");
}

/* ============================================================================
 * xbox_kernel_shutdown - Clean up the kernel replacement layer
 * ============================================================================ */

void xbox_kernel_shutdown(void)
{
    /* The file stays the log's: the log's own thread may still have lines
     * for it, and writes them out at the process's end. */
    xbox_log(XBOX_LOG_INFO, XBOX_LOG_THUNK,
        "=== Xbox Kernel Replacement Layer shutting down ===");
}
