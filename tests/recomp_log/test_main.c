/* Run with: python tests/recomp_log/run.py
 *
 * src/platform/recomp_log.c, the log written by a thread of its own: each
 * case a run of this program, its stderr a file run.py reads afterwards.
 *
 *   test order               8 threads' lines, and two threads taking turns
 *   test full                one thread's ring filled while the logger is held
 *   test wake <log>          timeout, half-full crossing and rearming
 *   test destinations <file> mixed drops and ring reuse
 *   test sync <log>          recomp_log_sync, the logger held: the lines in <log> when it returns
 *   test crash               a fault, the logger held: the handler's recomp_log_end
 *   test crash_busy          a fault while 4 threads log
 *   test exit                the game's exit, the logger held: the atexit handler
 *   test exit_now            recomp_log_end then _exit, as the engine's _exit() calls do
 *   test limits              RECOMP_LOG_FIRST and RECOMP_LOG_EVERY
 *   test report              recomp_log_on_report's functions, called before the [LOG] line
 *   test reuse               40 threads one after another: their rings given back
 *   test direct <log>        started direct (RECOMP_LOG_DIRECT's): each line in <log> at once
 *   test bytes start|plain <file>  the same pieces through the rings, or written at once
 *
 * stdout says what run.py can't read from the log: counts, and "ok".
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "platform/recomp_log.h"

#if defined(_WIN32)
#include <windows.h>
typedef HANDLE thread_t;
static void thread_start(thread_t *t, DWORD (WINAPI *fn)(void *), void *arg)
{
    *t = CreateThread(NULL, 0, fn, arg, 0, NULL);
}
static void thread_join(thread_t t) { WaitForSingleObject(t, INFINITE); CloseHandle(t); }
static void sleep_ms(int ms) { Sleep((DWORD)ms); }
/* The time by the clock, in ms: Sleep(1) takes a tick of Windows' timer,
 * about 15.6 ms, not 1 ms. */
static long long clock_ms(void) { return (long long)GetTickCount64(); }
#define THREAD_FN(name) static DWORD WINAPI name(void *arg)
#define THREAD_END return 0
#else
#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
typedef pthread_t thread_t;
static void thread_start(thread_t *t, void *(*fn)(void *), void *arg) { pthread_create(t, NULL, fn, arg); }
static void thread_join(thread_t t) { pthread_join(t, NULL); }
static void sleep_ms(int ms)
{
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}
static long long clock_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
#define THREAD_FN(name) static void *name(void *arg)
#define THREAD_END return NULL
#endif

#define THREADS 8
#define LINES   2000

/* ---- order: every line, each whole, each thread's in its order ---------- */

THREAD_FN(order_thread)
{
    int t = (int)(size_t)arg, i;
    for (i = 0; i < LINES; i++)
        recomp_log_text(RL_INFO, TEST, "[T] %d %d %s\n", t, i, "and some more text, as a log line has");
    THREAD_END;
}

/* Two threads taking turns: a line logged before another, by the clock,
 * comes before it in the log. */
static int s_turn, s_round;
THREAD_FN(turn_thread)
{
    int me = (int)(size_t)arg;
    for (;;) {
        int r;
        while (__atomic_load_n(&s_turn, __ATOMIC_ACQUIRE) != me) {}
        r = s_round++;
        if (r < 1000)
            recomp_log_text(RL_INFO, TEST, "[P] %d %d\n", me, r);
        __atomic_store_n(&s_turn, !me, __ATOMIC_RELEASE);
        if (r >= 999)
            break;
    }
    THREAD_END;
}

static int order(void)
{
    thread_t t[THREADS + 2];
    int i;
    recomp_log_start(0);
    for (i = 0; i < THREADS; i++)
        thread_start(&t[i], order_thread, (void *)(size_t)i);
    thread_start(&t[THREADS], turn_thread, (void *)(size_t)0);
    thread_start(&t[THREADS + 1], turn_thread, (void *)(size_t)1);
    for (i = 0; i < THREADS + 2; i++)
        thread_join(t[i]);
    printf("ok\n");
    return 0;   /* the atexit handler writes what is left */
}

/* ---- full: a ring that fills drops whole pieces, and says so ------------- */

static int full(void)
{
    int n = 0;
    unsigned long long dropped;
    recomp_log_hold(1);
    recomp_log_start(0);
    while (recomp_log_dropped() < 100)
        recomp_log_text(RL_INFO, TEST, "[F] %06d %s\n", n++, "................................................................................");
    dropped = recomp_log_dropped();
    recomp_log_sync();
    recomp_log_sync();   /* the logger's line saying so, logged by the first */
    printf("logged %d dropped %llu\n", n, dropped);
    return 0;
}

/* Park the real logger between waits. hold keeps the ring contents in
 * place while the logger consumes notifications. No elapsed-time checks. */
enum { STEP_OFF, STEP_RUN, STEP_TIMER, STEP_SIGNAL };
static int step;

void recomp_log_test_drained(int woke)
{
    if (__atomic_load_n(&step, __ATOMIC_ACQUIRE) == STEP_OFF)
        return;
    __atomic_store_n(&step, woke ? STEP_SIGNAL : STEP_TIMER, __ATOMIC_RELEASE);
    while (__atomic_load_n(&step, __ATOMIC_ACQUIRE) >= STEP_TIMER) {}
}

static void start_parked(void)
{
    step = STEP_RUN;
    recomp_log_start(0);
    while (__atomic_load_n(&step, __ATOMIC_ACQUIRE) == STEP_RUN) {}
}

static int next_wait(void)
{
    int result;
    __atomic_store_n(&step, STEP_RUN, __ATOMIC_RELEASE);
    while ((result = __atomic_load_n(&step, __ATOMIC_ACQUIRE)) == STEP_RUN) {}
    return result;
}

/* With a 16-byte header, 1001 bytes of text round up to a 1024-byte
 * piece. 128 pieces reach half capacity exactly, 256 fill the ring. */
static void fill(int pieces)
{
    for (int i = 0; i < pieces; i++)
        recomp_log_more("%1000s\n", "");
}

static int kernel_file;
THREAD_FN(overflow_thread)
{
    int mixed = arg != NULL;
#if defined(_WIN32)
    unsigned long tid = GetCurrentThreadId();
#else
    unsigned long tid = (unsigned long)syscall(SYS_gettid);
#endif
    printf("owner %lu\n", tid);
    fill(256);
    for (int i = 0; i < (mixed ? 3 : 4); i++) {
        recomp_log_to(kernel_file, "lost kernel piece\n");
        if (mixed && i < 2)
            recomp_log_text(RL_INFO, TEST, "lost stderr piece\n");
    }
    THREAD_END;
}

static int destinations(const char *path)
{
    thread_t t;
    recomp_log_hold(1);
    start_parked();
    kernel_file = recomp_log_file(path);
    if (kernel_file < 0)
        return 1;
    thread_start(&t, overflow_thread, &kernel_file);
    thread_join(t);
    if (next_wait() != STEP_SIGNAL)
        return 2;
    recomp_log_sync();   /* record both counts and free the worker's ring */
    thread_start(&t, overflow_thread, NULL);
    thread_join(t);
    if (next_wait() != STEP_SIGNAL || recomp_log_rings() != 3)
        return 3;
    recomp_log_sync();
    recomp_log_sync();   /* flush the second report and check for repeats */
    recomp_log_report_now();
    recomp_log_sync();
    printf("dropped %llu\n", recomp_log_dropped());
    __atomic_store_n(&step, STEP_OFF, __ATOMIC_RELEASE);
    return 0;
}

/* ---- sync: once it returns, every line before it is in the file --------- */

THREAD_FN(sync_thread)
{
    int t = (int)(size_t)arg, i;
    for (i = 0; i < 1000; i++)
        recomp_log_text(RL_INFO, TEST, "[S] %d %d\n", t, i);
    THREAD_END;
}

static int count_in(const char *path, const char *tag)
{
    char line[512];
    int n = 0;
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, "@I:TEST ", 8) && !strncmp(line + 8, tag, strlen(tag)))
            n++;
    fclose(f);
    return n;
}

static int wake_case(const char *log)
{
    start_parked();
    recomp_log_text(RL_INFO, TEST, "[QUIET] one line\n");
    if (next_wait() != STEP_TIMER || count_in(log, "[QUIET]") != 1)
        return 1;

    recomp_log_hold(1);
    fill(127);
    if (next_wait() != STEP_TIMER)
        return 2;
    fill(1);
    if (next_wait() != STEP_SIGNAL)
        return 3;
    fill(1);
    if (next_wait() != STEP_TIMER)
        return 4;
    recomp_log_sync();
    recomp_log_hold(0);
    fill(127);   /* wrap past the physical end, then overshoot half */
    recomp_log_text(RL_INFO, TEST, "[AWAKE] %1000s\n", "");
    if (next_wait() != STEP_SIGNAL || count_in(log, "[AWAKE]") != 1 || recomp_log_dropped())
        return 5;
    __atomic_store_n(&step, STEP_OFF, __ATOMIC_RELEASE);
    return 0;
}

static int sync_case(const char *log)
{
    thread_t t[4];
    int i;
    recomp_log_start(0);
    recomp_log_hold(1);   /* so only recomp_log_sync writes them */
    for (i = 0; i < 4; i++)
        thread_start(&t[i], sync_thread, (void *)(size_t)i);
    for (i = 0; i < 4; i++)
        thread_join(t[i]);
    printf("before %d\n", count_in(log, "[S] "));
    recomp_log_sync();
    printf("after %d\n", count_in(log, "[S] "));
    return 0;
}

/* ---- crash: the handler writes out the rings, then its own lines --------- */

#if defined(_WIN32)
static LONG WINAPI crash_filter(EXCEPTION_POINTERS *ep)
{
    (void)ep;
    recomp_log_end();
    recomp_log(RL_ERROR, CRASH, " the handler's line\n");
    ExitProcess(3);
    return EXCEPTION_EXECUTE_HANDLER;
}
static void crash_handler_set(void) { SetUnhandledExceptionFilter(crash_filter); }
#else
static void crash_handler(int sig)
{
    (void)sig;
    recomp_log_end();
    recomp_log(RL_ERROR, CRASH, " the handler's line\n");
    _exit(3);
}
static void crash_handler_set(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = crash_handler;
    sigaction(SIGSEGV, &sa, NULL);
}
#endif

/* A write to a page with no access: a fault as a bad pointer makes one, and
 * not one the undefined-behaviour sanitizer stops at first, as a write
 * through a null pointer is. */
static void crash_now(void)
{
#if defined(_WIN32)
    volatile int *p = (volatile int *)VirtualAlloc(NULL, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_NOACCESS);
#else
    volatile int *p = (volatile int *)mmap(NULL, 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
#endif
    *p = 1;
}

THREAD_FN(crash_thread)
{
    int t = (int)(size_t)arg, i;
    for (i = 0; i < 1000; i++)
        recomp_log_text(RL_INFO, TEST, "[C] %d %d\n", t, i);
    THREAD_END;
}

/* 10 lines a millisecond each, to the fault: busy, and a ring would take
 * most of a second to fill, so none is dropped even on a loaded machine. */
THREAD_FN(busy_thread)
{
    int t = (int)(size_t)arg, i;
    for (i = 0; ; i++) {
        recomp_log_text(RL_INFO, TEST, "[C] %d %d\n", t, i);
        if (i % 10 == 9)
            sleep_ms(1);
    }
    THREAD_END;
}

static int crash(int busy)
{
    thread_t t[4];
    int i;
    crash_handler_set();
    recomp_log_start(0);
    if (!busy)
        recomp_log_hold(1);   /* so the rings still hold them at the fault */
    for (i = 0; i < 4; i++)
        thread_start(&t[i], busy ? busy_thread : crash_thread, (void *)(size_t)i);
    if (busy) {
        sleep_ms(50);
    } else {
        for (i = 0; i < 4; i++)
            thread_join(t[i]);
    }
    recomp_log_text(RL_INFO, TEST, "[C] the last line before the fault\n");
    crash_now();
    return 1;
}

/* ---- the ways out --------------------------------------------------------- */

static int exit_case(int now)
{
    thread_t t[2];
    int i;
    recomp_log_start(0);
    recomp_log_hold(1);
    for (i = 0; i < 2; i++)
        thread_start(&t[i], crash_thread, (void *)(size_t)i);
    for (i = 0; i < 2; i++)
        thread_join(t[i]);
    recomp_log_text(RL_INFO, TEST, "[C] the last line before the exit\n");
    if (now) {
        recomp_log_end();
        recomp_log_text(RL_INFO, TEST, "[C] after recomp_log_end\n");
        fflush(stdout);
        _exit(0);
    }
    return 0;
}

/* ---- the rate limits ------------------------------------------------------ */

static int limits(void)
{
    int i, calls = 0;
    long long from;
    recomp_log_start(0);
    for (i = 0; i < 10; i++)
        RECOMP_LOG_FIRST(3, RL_INFO, FIRST, " %d\n", i);
    /* 450 ms by the clock, a call each ms or so: a sleep can take longer. */
    from = clock_ms();
    for (i = 0; clock_ms() - from < 450; i++) {
        RECOMP_LOG_EVERY(100, RL_INFO, EVERY, " %d\n", i);
        calls++;
        sleep_ms(1);
    }
    recomp_log_sync();
    printf("calls %d\n", calls);
    return 0;
}

/* ---- recomp_log_on_report --------------------------------------------------- */

static void reporter_a(void) { recomp_log_text(RL_INFO, TEST, "[REPORTER] a\n"); }
static void reporter_b(void) { recomp_log_text(RL_INFO, TEST, "[REPORTER] b\n"); }

static int report_case(void)
{
    int i, taken = 0;
    unsigned count = 9;
    struct report_window five = REPORT_WINDOW(REPORT_SHORT_MS, REPORT_DELAY);
    struct report_window ten = REPORT_WINDOW(REPORT_NORMAL_MS, REPORT_UPTIME);
    struct report_window gpu = REPORT_WINDOW(REPORT_NORMAL_MS, REPORT_UPTIME);
    struct report_window minute = REPORT_WINDOW(REPORT_MINUTE_MS, REPORT_FIXED);
    if (recomp_report_due(&five, 0) || recomp_report_due(&five, 4999)
        || !recomp_report_due(&five, 5000) || recomp_report_due(&five, 5000)
        || !recomp_report_due(&ten, 12000) || recomp_report_due(&ten, 21999)
        || recomp_report_due(&five, 0) || recomp_report_due(&five, 9999)
        || !recomp_report_due(&five, 10000)
        || !recomp_report_due(&ten, 22000) || recomp_report_due(&ten, 1)
        || !recomp_report_due(&gpu, recomp_report_at32(&gpu, 0xfffffff0u))
        || recomp_report_due(&gpu, recomp_report_at32(&gpu, 9983))
        || !recomp_report_due(&gpu, recomp_report_at32(&gpu, 9984))
        || recomp_report_due(&minute, 10) || !recomp_report_due(&minute, 60020)
        || !recomp_report_due(&minute, 120010) || !recomp_report_due(&minute, 300100)
        || recomp_report_due(&minute, 300101))
        return 1;
    recomp_log_start(0);
    recomp_report(RC_FIELDS(sample, RC(total, ~0ULL), RC(taken, RC_TAKE(count))), TEST, " one");
    recomp_log_more(" line\n");
    if (count || !recomp_report_tick()) return 2;
    taken += recomp_log_on_report(reporter_a);
    for (i = 0; i < 4; i++)
        taken += recomp_log_on_report(reporter_b);   /* three more fit; the last doesn't */
    recomp_log(RL_INFO, REPORT, " a line, so there is a [LOG] line\n");
    recomp_log_sync();                               /* written, so the [LOG] line counts it */
    recomp_log_report_now();                         /* as the log's own thread does each ten seconds */
    recomp_log_sync();
    printf("taken %d\n", taken);
    return 0;
}

/* ---- a thread that ends gives its ring back -------------------------------- */

THREAD_FN(one_line)
{
    recomp_log_text(RL_INFO, TEST, "[R] %d\n", (int)(size_t)arg);
    THREAD_END;
}

static int reuse(void)
{
    int i;
    recomp_log_start(0);
    for (i = 0; i < 40; i++) {
        thread_t t;
        thread_start(&t, one_line, (void *)(size_t)i);
        thread_join(t);
        recomp_log_sync();   /* written, so the ring is free for the next */
    }
    printf("rings %d\n", recomp_log_rings());
    return 0;
}

/* ---- RECOMP_LOG_DIRECT: at once --------------------------------------------- */

static int direct_case(const char *log)
{
    recomp_log_start(1);
    recomp_log_text(RL_INFO, TEST, "[D] one\n");
    recomp_log(RL_WARN, TEST, " split");
    recomp_log_more(" %d\n", 42);
    recomp_log_text(RL_ERROR, TEST, "plain\n");
    printf("seen %d\n", count_in(log, "[D] "));
    return 0;
}

/* ---- the same bytes either way --------------------------------------------- */

static int bytes(int start, const char *path)
{
    static char big[100 * 1024 + 1];
    int f, i;
    if (start)
        recomp_log_start(0);
    f = recomp_log_file(path);
    for (i = 0; i < (int)sizeof big - 1; i++)
        big[i] = i % 64 == 63 ? '\n' : (char)('a' + i % 26);
    recomp_log_more("[B] a line in pieces: ");
    recomp_log_more("%d, ", 1);
    recomp_log_more("%s\n", "two");
    recomp_log_more("[B] %s\n", big + sizeof big - 1 - 3000);   /* longer than the stack's buffer */
    recomp_log_more("%s", big);                                 /* longer than a piece goes in as */
    recomp_log_more("\n[B] no newline at the end");
    recomp_log_more("\n[B] %c%c %5.2f %-6s| %x\n", 'o', 'k', 3.14159, "pad", 0xBEEFu);
    for (i = 0; i < 100; i++) {
        recomp_log_more("[B] %d\n", i);
        recomp_log_to(f, "[K] kernel line %d\n", i);
    }
    printf("file %d\n", f);
    return 0;
}

int main(int argc, char **argv)
{
    const char *c = argc > 1 ? argv[1] : "";
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);   /* as port/main.c has it */
    if (!strcmp(c, "order")) return order();
    if (!strcmp(c, "full")) return full();
    if (!strcmp(c, "wake") && argc == 3) return wake_case(argv[2]);
    if (!strcmp(c, "destinations") && argc == 3) return destinations(argv[2]);
    if (!strcmp(c, "sync") && argc == 3) return sync_case(argv[2]);
    if (!strcmp(c, "crash")) return crash(0);
    if (!strcmp(c, "crash_busy")) return crash(1);
    if (!strcmp(c, "exit")) return exit_case(0);
    if (!strcmp(c, "exit_now")) return exit_case(1);
    if (!strcmp(c, "limits")) return limits();
    if (!strcmp(c, "report")) return report_case();
    if (!strcmp(c, "reuse")) return reuse();
    if (!strcmp(c, "direct") && argc == 3) return direct_case(argv[2]);
    if (!strcmp(c, "bytes") && argc == 4) return bytes(!strcmp(argv[2], "start"), argv[3]);
    fprintf(stderr, "usage: see the comment at the top of test_main.c\n");
    return 2;
}
