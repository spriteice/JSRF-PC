/*
 * recomp_log.h - the log, written by a thread of its own.
 *
 * Everything the engine writes to its log, what the launchers keep as
 * last-run.log, goes through one call:
 *
 *     recomp_log("[LOAD] mission %08X stage %08X\n", mission, stage);
 *
 * as fprintf(stderr, ...) wrote it: the same text, a piece of a line or a
 * whole one, each call one piece, and the pieces in the order they were
 * logged.
 *
 * What a thread logs isn't written by that thread. It is formatted on the
 * thread's own stack and copied into a ring of the thread's own, and the
 * call returns: no system call, no lock, and nothing shared with another
 * thread but the counter that numbers the pieces. A thread of the log's
 * own drains every ring each 5 ms, puts the pieces back in their order, and
 * writes them in as few writes as it can. So a line logged with the guest
 * lock held, or from the renderer's thread, costs that thread a format and a
 * copy, never a wait for the file. The rings are 256 KB a thread; a piece
 * that finds its thread's ring full is dropped, never waited for, and the
 * log says how many and on which thread.
 *
 * Before recomp_log_start(), and in a program that never calls it (the
 * engine's command-line checks, the tests), each piece is written at once,
 * as fprintf(stderr, ...) writes it. So it is again after recomp_log_end(),
 * and with RECOMP_LOG_DIRECT (a Developer > Logging row), the old way, kept
 * for comparing the two while b3 is tested.
 *
 * Every ten seconds the log's own [LOG] line says what it cost: the pieces
 * and bytes, the longest a piece took on the thread that logged it, any
 * dropped, and the logger's longest write, the wait no game thread has now.
 */
#ifndef RECOMP_LOG_H
#define RECOMP_LOG_H

#include <stdarg.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A piece of the log, formatted as printf formats it. Safe on any thread. */
void recomp_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void recomp_logv(const char *fmt, va_list ap) __attribute__((format(printf, 1, 0)));

/* A file of its own, written the same way, in its own order: the kernel's
 * xbox_kernel.log. The number recomp_log_to writes to, or -1 if the file
 * can't be made. Made new each run, as fopen's "w" makes it. */
int recomp_log_file(const char *path);
void recomp_log_to(int file, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

/* The logger's thread starts, and the rings with it: once, from the main
 * thread, after the Developer menu's switches are in place. direct: each
 * line written at once by the thread that logs it, timed, with no logger
 * (host_main gives RECOMP_LOG_DIRECT's). */
void recomp_log_start(int direct);

/* Returns once everything logged before it, on any thread, is written: for
 * Developer > Log to file, before it swaps the log for the null device and
 * back. Not from a signal or crash handler: recomp_log_end is for those. */
void recomp_log_sync(void);

/* Writes out what the rings hold, then every piece is written at once, as
 * before recomp_log_start. For the ways the process ends: a crash, a signal,
 * the game's exit (it is an atexit handler too), File > Restart, and the
 * _exit(), abort() and ExitProcess() calls. Safe in a signal or crash
 * handler: it uses only write() and a short sleep, never a lock or malloc. */
void recomp_log_end(void);

/* At most n lines from this place in the code, then none. */
#define RECOMP_LOG_FIRST(n, ...) do {                                           \
    static int recomp_log_said_;                                                \
    if (__atomic_load_n(&recomp_log_said_, __ATOMIC_RELAXED) < (n)              \
        && __atomic_fetch_add(&recomp_log_said_, 1, __ATOMIC_RELAXED) < (n))    \
        recomp_log(__VA_ARGS__);                                                \
} while (0)

/* At most one line from this place each ms milliseconds. The next one
 * written after some were held back is led by a line saying how many. */
#define RECOMP_LOG_EVERY(ms, ...) do {                                          \
    static long long recomp_log_next_;                                          \
    static unsigned recomp_log_held_;                                           \
    if (recomp_log_due(&recomp_log_next_, &recomp_log_held_, (ms)))             \
        recomp_log(__VA_ARGS__);                                                \
} while (0)

/* RECOMP_LOG_EVERY's clock: 1 when a line from its place may go now. */
int recomp_log_due(long long *next, unsigned *held, int ms);

/* A function the log's own thread calls every ten seconds, just before its
 * [LOG] line, on that thread: for a log that holds lines back, xbox_log's
 * limit (src/kernel/kernel_init.c), to say what it held from a place that
 * has gone quiet. At most four; 0 when they are taken. Not called before
 * recomp_log_start(), nor in a program that never calls it. */
int recomp_log_on_report(void (*fn)(void));

/* For the tests (tests/recomp_log): hold stops the logger draining, so a
 * ring can be filled; the counts are the pieces dropped from full rings and
 * the rings made, all run. */
void recomp_log_hold(int on);
unsigned long long recomp_log_dropped(void);
int recomp_log_rings(void);
/* For the tests too: what the log's own thread does every ten seconds, at
 * once, on the calling thread: the recomp_log_on_report functions, then the
 * [LOG] line. */
void recomp_log_report_now(void);

#ifdef __cplusplus
}
#endif

#endif /* RECOMP_LOG_H */
