/* Run with: python tests/kernel_log/run.py
 *
 * src/kernel/kernel_init.c's xbox_log, the kernel's log, each place in the
 * code limited to ten lines a second. Each case is a run of this program in
 * a folder of its own, whose xbox_kernel.log run.py reads afterwards.
 *
 *   test flood     10,000 lines from one place, then 3 from another, the
 *                  held ones said at a report, and one more a second later
 *   test threads   4 threads, 2,500 lines each from one place
 *   test levels    with XBOX_LOG_LEVEL 3: 100 DEBUG lines, all written, and
 *                  100 INFO lines, limited
 *   test exit      100 lines from one place, and the process's end says
 *                  what was held
 *   test late      100 lines from one place, each one's clock a second behind
 *                  the one before's, then one in the second after: a line
 *                  late for its second counts in the next one, which never
 *                  goes back
 *
 * stdout says what run.py can't read from the log: the seconds of the clock
 * each flood spanned.
 *
 * kernel_init.c is built in here, so that its clock is this file's: the
 * real one, or in the case late one the case sets.
 */
#include "kernel.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "platform/recomp_log.h"
#include "platform/switches.h"

static ULONGLONG set_ms;               /* the case late's clock, or 0: the real one */
static ULONGLONG test_clock(void) { return set_ms ? set_ms : GetTickCount64(); }
#define GetTickCount64 test_clock
#include "kernel_init.c"
#undef GetTickCount64

/* What xbox_kernel_init's first lines name. */
XBOX_KRNL_VERSION xbox_KrnlVersion = { 1, 0, 5849, 0 };

static long long second_now(void) { return (long long)(GetTickCount64() / 1000u); }

static int flood(void)
{
    long long from, to;
    int i;
    from = second_now();
    for (i = 0; i < 10000; i++)
        xbox_log(XBOX_LOG_ERROR, XBOX_LOG_THREAD, "flood A %d", i);
    to = second_now();
    for (i = 0; i < 3; i++)
        xbox_log(XBOX_LOG_WARN, XBOX_LOG_HAL, "place B %d", i);
    recomp_log_report_now();           /* as the log's own thread does each ten seconds */
    Sleep(1100);
    xbox_log(XBOX_LOG_ERROR, XBOX_LOG_THREAD, "flood A %d", 10000);
    recomp_log_sync();
    printf("seconds %lld\n", to - from + 1);
    return 0;
}

#define THREADS 4

static DWORD WINAPI logs(LPVOID arg)
{
    int i;
    for (i = 0; i < 2500; i++)
        xbox_log(XBOX_LOG_WARN, XBOX_LOG_SYNC, "thread %d line %d", (int)(size_t)arg, i);
    return 0;
}

static int threads(void)
{
    HANDLE h[THREADS];
    long long from, to;
    int i;
    from = second_now();
    for (i = 0; i < THREADS; i++)
        if (!(h[i] = CreateThread(NULL, 0, logs, (LPVOID)(size_t)i, 0, NULL)))
            return 1;
    for (i = 0; i < THREADS; i++) {
        WaitForSingleObject(h[i], INFINITE);
        CloseHandle(h[i]);
    }
    to = second_now();
    recomp_log_report_now();
    recomp_log_sync();
    printf("seconds %lld\n", to - from + 1);
    return 0;
}

static int levels(void)
{
    long long from, to;
    int i;
    from = second_now();
    for (i = 0; i < 100; i++) {
        xbox_log(XBOX_LOG_DEBUG, XBOX_LOG_IO, "debug %d", i);
        xbox_log(XBOX_LOG_INFO, XBOX_LOG_IO, "info %d", i);
    }
    to = second_now();
    recomp_log_report_now();
    recomp_log_sync();
    printf("seconds %lld\n", to - from + 1);
    return 0;
}

static int exit_case(void)
{
    long long from, to;
    int i;
    from = second_now();
    for (i = 0; i < 100; i++)
        xbox_log(XBOX_LOG_INFO, XBOX_LOG_MEM, "at the end %d", i);
    to = second_now();
    printf("seconds %lld\n", to - from + 1);
    return 0;                          /* the held ones are said by the exit handler */
}

/* A thread that reads the clock just before its second turns, and logs after
 * another thread's line in the next second, is late: its line counts in that
 * next second. Here every other line is late, for the same two seconds. */
static int late(void)
{
    int i;
    for (i = 0; i < 100; i++) {
        set_ms = i % 2 ? 5000500 : 5001500;
        xbox_log(XBOX_LOG_WARN, XBOX_LOG_SYNC, "late %d", i);
    }
    set_ms = 5002500;                  /* the second after: written, and says the 90 */
    xbox_log(XBOX_LOG_WARN, XBOX_LOG_SYNC, "late %d", 100);
    set_ms = 0;
    recomp_log_sync();
    printf("seconds 2\n");
    return 0;
}

int main(int argc, char **argv)
{
    const char *c = argc > 1 ? argv[1] : "";
    setvbuf(stdout, NULL, _IONBF, 0);
    recomp_log_start(0);
    xbox_kernel_init();                /* xbox_kernel.log, here, at XBOX_LOG_LEVEL's level */
    if (!strcmp(c, "flood")) return flood();
    if (!strcmp(c, "threads")) return threads();
    if (!strcmp(c, "levels")) return levels();
    if (!strcmp(c, "exit")) return exit_case();
    if (!strcmp(c, "late")) return late();
    fprintf(stderr, "usage: see the comment at the top of test_main.c\n");
    return 2;
}
