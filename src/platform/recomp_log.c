/*
 * recomp_log.c - the log, written by a thread of its own (recomp_log.h).
 *
 * Each thread that logs has a ring of its own, RING bytes, made the first
 * time it logs and given back when it ends (a pthread key's destructor on
 * Linux, a fiber-local slot's callback on Windows, which the game's own
 * threads, made by CreateThread, run too). A piece goes into it as a header,
 * its number in the log's order, its length and its file, then its text; the
 * thread moves the ring's head, and only the logger moves its tail. Neither
 * waits for the other: the head is the thread's, the tail the logger's.
 *
 * The logger takes the pieces from every ring in the order of their numbers.
 * A number it hasn't got yet is a piece a thread is still putting: it waits
 * for that one GAP_MS at most, so a thread stopped halfway (the game suspends
 * its threads) can't stop the log, and a piece that comes after that is
 * written when it comes. The text goes into a buffer for each file, and each
 * buffer is written when it fills and when the drain ends.
 *
 * recomp_log_end() is the crash path: it sets the mode to ENDED, so every
 * piece from then on is written at once by its thread; waits for any piece a
 * thread is halfway through putting (the putting flag, read after the mode is
 * set, as each thread sets the flag before it reads the mode); waits for the
 * logger to finish the piece it has; and writes out the rings itself, with
 * buffers of its own. It uses write(), the clock and a short sleep, nothing
 * that allocates or locks.
 */
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "recomp_log.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#else
#include <fcntl.h>
#include <pthread.h>
#if defined(__linux__)
#include <poll.h>
#include <sys/eventfd.h>
#endif
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#endif

#define RING        (256u * 1024u)    /* bytes a thread's ring holds; a power of two */
#define RINGS_MAX   256               /* rings made, all run; a thread past them writes at once */
#define FILES_MAX   4                 /* stderr, and the files recomp_log_file makes */
#define PIECE_STACK 1024              /* a piece this long is formatted on the stack */
#define PIECE_MAX   (RING / 4)        /* a longer piece goes in as several */
#define DRAIN_MS    5                 /* idle wait between drains */
#define GAP_MS      50                /* the longest it waits for a piece still being put */
#define END_WAIT_MS 200               /* the longest recomp_log_end waits for the logger */
#define PUT_WAIT_MS 100               /* and for the threads halfway through a piece, all told */
#define REPORTERS   4                 /* recomp_log_on_report's functions */
#define OUT_BYTES   (64u * 1024u)     /* a file's buffer in a drain */

enum { MODE_NOT_STARTED, MODE_RING, MODE_DIRECT, MODE_ENDED };
enum { RING_FREE, RING_OWNED, RING_ENDED };

struct piece {                        /* before each piece's text in a ring */
    uint64_t seq;                     /* its place in the log's order */
    uint32_t len;                     /* its text's length */
    uint32_t file;                    /* 0 stderr, else recomp_log_file's number */
};
#define HEADER ((uint32_t)sizeof(struct piece))
#define SPAN(len) (HEADER + (((uint32_t)(len) + 7u) & ~7u))

struct ring {
    uint64_t head __attribute__((aligned(64)));   /* bytes put, all run: the thread's */
    uint64_t tail __attribute__((aligned(64)));   /* bytes taken, all run: the logger's */
    int state __attribute__((aligned(64)));       /* RING_FREE, RING_OWNED, RING_ENDED */
    int putting;                      /* 1 while the thread puts a piece (recomp_log_end) */
    int logger;                       /* the logger's own ring: not in the [LOG] line's counts */
    unsigned long tid;                /* the owner's thread, for the [LOG] line */
    uint64_t dropped[FILES_MAX];      /* pieces lost per destination, across ring reuse */
    unsigned long long longest_ns;    /* the longest piece on its thread since the last [LOG] line */
    unsigned char *buf;
};

/* What a drain keeps between pieces: one for the logger and recomp_log_sync,
 * which take turns (s_drainer), and one for recomp_log_end. */
struct drain {
    struct ring *ring[RINGS_MAX];
    uint64_t tail[RINGS_MAX], head[RINGS_MAX];
    struct piece next[RINGS_MAX];
    int have[RINGS_MAX];
    unsigned char out[FILES_MAX][OUT_BYTES];
    uint32_t used[FILES_MAX];
    long long gap_since_ms;           /* when the logger began waiting for a piece, or 0 */
};

static int s_mode = MODE_NOT_STARTED;
static uint64_t s_seq;                /* the next piece's number: the one thing threads share */
static uint64_t s_next;               /* the logger's: the number it writes next */
static struct ring *s_rings[RINGS_MAX];
static int s_rings_made;
static int s_fd[FILES_MAX] = { 2, -1, -1, -1 };
static char s_name[FILES_MAX][256] = { "last-run.log" };  /* published with s_fd */
static int s_files = 1;
static int s_drainer;                 /* 1 while the logger or recomp_log_sync drains */
static unsigned long s_drainer_tid;
static int s_hold;                    /* recomp_log_hold: the logger doesn't drain */
static int s_end_done;                /* recomp_log_end has written out the rings */
static struct drain s_drain, s_end_drain;

/* The [LOG] line's counts since the last one: the logger's alone, but for
 * the direct mode's, which every thread adds to. */
static unsigned long long s_lines, s_bytes, s_direct_longest_ns;
static unsigned long long s_write_longest_ns, s_dropped_window;
static uint64_t s_dropped_said[RINGS_MAX][FILES_MAX];
static int s_wrote_from[RINGS_MAX];
static long long s_tick_ms, s_report_from_ms;
static struct report_window s_log_window = REPORT_WINDOW(REPORT_NORMAL_MS, REPORT_FIXED);
static void (*s_reporters[REPORTERS])(void);
static int s_reporters_n;

static __thread struct ring *t_ring;
static __thread int t_busy;           /* in recomp_log already: a signal on top of it writes at once */

#if defined(_WIN32)
static DWORD s_fls = FLS_OUT_OF_INDEXES;
static LARGE_INTEGER s_qpf;
#else
static pthread_key_t s_key;
static int s_key_made;
#endif

/* ---- the host's clock, thread, sleep and write -------------------------- */

static unsigned long long now_ns(void)
{
#if defined(_WIN32)
    LARGE_INTEGER c;
    unsigned long long f;
    QueryPerformanceCounter(&c);
    f = s_qpf.QuadPart ? (unsigned long long)s_qpf.QuadPart : 10000000ull;
    return (unsigned long long)c.QuadPart / f * 1000000000ull
         + (unsigned long long)c.QuadPart % f * 1000000000ull / f;
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (unsigned long long)t.tv_sec * 1000000000ull + (unsigned long long)t.tv_nsec;
#endif
}

static long long now_ms(void) { return (long long)(now_ns() / 1000000ull); }

static unsigned long this_thread(void)
{
#if defined(_WIN32)
    return (unsigned long)GetCurrentThreadId();
#else
    return (unsigned long)syscall(SYS_gettid);
#endif
}

static void sleep_ms(int ms)
{
#if defined(_WIN32)
    Sleep((DWORD)ms);
#else
    struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000L };
    while (nanosleep(&t, &t) != 0 && errno == EINTR) {}
#endif
}

/* One process-lifetime notification for the detached logger. A crossing
 * during a drain stays pending until the next wait. Multiple rings can
 * share a wake because the logger looks at all of them. Never close it
 * under a producer or the logger on the crash path. */
#if defined(_WIN32)
static HANDLE s_wake;
#elif defined(__linux__)
static int s_wake = -1;
#endif

static void wake_logger(void)
{
#if defined(_WIN32)
    if (s_wake)
        SetEvent(s_wake);
#elif defined(__linux__)
    if (s_wake >= 0) {
        while (eventfd_write(s_wake, 1) < 0 && errno == EINTR) {}
    }
#endif
}

/* Return 1 for a notification, 0 for the periodic drain. Keep the timer
 * even if the host couldn't create the event. */
static int logger_wait(void)
{
#if defined(_WIN32)
    if (s_wake) {
        DWORD result = WaitForSingleObject(s_wake, DRAIN_MS);
        if (result != WAIT_FAILED)
            return result == WAIT_OBJECT_0;
    }
#elif defined(__linux__)
    if (s_wake >= 0) {
        struct pollfd p = { s_wake, POLLIN, 0 };
        int result = poll(&p, 1, DRAIN_MS);
        if (result == 0 || (result < 0 && errno == EINTR))
            return 0;
        if (result > 0 && (p.revents & POLLIN)) {
            eventfd_t count;
            return eventfd_read(s_wake, &count) == 0;
        }
    }
#endif
    sleep_ms(DRAIN_MS);
    return 0;
}

/* All of it, or as much as the file takes. On Windows through the C
 * library's _write, which on a text-mode descriptor (stderr, and the files
 * made here) turns each LF into CR LF, as fprintf does. Timed, for the
 * [LOG] line's longest write. */
static void write_all(int fd, const void *p, size_t n)
{
    const char *c = (const char *)p;
    unsigned long long t0 = now_ns(), dt;
    if (fd < 0)
        return;
    while (n > 0) {
#if defined(_WIN32)
        int w = _write(fd, c, n > 0x40000000u ? 0x40000000u : (unsigned)n);
#else
        ssize_t w = write(fd, c, n);
#endif
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            break;
        c += w;
        n -= (size_t)w;
    }
    dt = now_ns() - t0;
    if (dt > __atomic_load_n(&s_write_longest_ns, __ATOMIC_RELAXED))
        __atomic_store_n(&s_write_longest_ns, dt, __ATOMIC_RELAXED);
}

/* ---- a thread's ring ---------------------------------------------------- */

static void ring_thread_end(void *p)
{
    struct ring *r = (struct ring *)p;
    if (t_ring == r)
        t_ring = NULL;
    if (r)
        __atomic_store_n(&r->state, RING_ENDED, __ATOMIC_RELEASE);
}

#if defined(_WIN32)
static void WINAPI ring_thread_end_fls(void *p) { ring_thread_end(p); }
#endif

/* This thread's ring: one given back by a thread that ended, or a new one.
 * NULL when RINGS_MAX are made and none is free, or memory ran out: the
 * thread's pieces are then written at once. */
static struct ring *ring_mine(int logger)
{
    struct ring *r = t_ring;
    int i, n;
    if (r)
        return r;
    n = __atomic_load_n(&s_rings_made, __ATOMIC_ACQUIRE);
    for (i = 0; i < n && i < RINGS_MAX; i++) {
        int free_ = RING_FREE;
        struct ring *c = __atomic_load_n(&s_rings[i], __ATOMIC_ACQUIRE);
        if (c && __atomic_compare_exchange_n(&c->state, &free_, RING_OWNED, 0,
                                             __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            r = c;
            break;
        }
    }
    if (!r) {
        struct ring *c = (struct ring *)calloc(1, sizeof *c);
        unsigned char *buf = c ? (unsigned char *)malloc(RING) : NULL;
        if (!buf) {
            free(c);
            return NULL;
        }
        i = __atomic_fetch_add(&s_rings_made, 1, __ATOMIC_ACQ_REL);
        if (i >= RINGS_MAX) {
            __atomic_fetch_sub(&s_rings_made, 1, __ATOMIC_ACQ_REL);
            free(buf);
            free(c);
            return NULL;
        }
        c->buf = buf;
        c->state = RING_OWNED;
        r = c;
        __atomic_store_n(&s_rings[i], c, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&r->tid, this_thread(), __ATOMIC_RELAXED);
    __atomic_store_n(&r->logger, logger, __ATOMIC_RELAXED);
#if defined(_WIN32)
    if (s_fls != FLS_OUT_OF_INDEXES)
        FlsSetValue(s_fls, r);
#else
    if (s_key_made)
        pthread_setspecific(s_key, r);
#endif
    t_ring = r;
    return r;
}

static void copy_in(struct ring *r, uint64_t at, const void *p, uint32_t n)
{
    uint32_t i = (uint32_t)(at & (RING - 1)), first = RING - i < n ? RING - i : n;
    memcpy(r->buf + i, p, first);
    memcpy(r->buf, (const unsigned char *)p + first, n - first);
}

static void copy_out(const struct ring *r, uint64_t at, void *p, uint32_t n)
{
    uint32_t i = (uint32_t)(at & (RING - 1)), first = RING - i < n ? RING - i : n;
    memcpy(p, r->buf + i, first);
    memcpy((unsigned char *)p + first, r->buf, n - first);
}

/* ---- writing at once ----------------------------------------------------- */

static void direct(int file, const char *fmt, va_list ap)
{
    if (file == 0) {
        vfprintf(stderr, fmt, ap);
    } else if (file > 0 && file < FILES_MAX) {
        char stack[PIECE_STACK];
        va_list again;
        int n;
        va_copy(again, ap);
        n = vsnprintf(stack, sizeof stack, fmt, ap);
        if (n >= (int)sizeof stack) {
            char *heap = (char *)malloc((size_t)n + 1);
            if (heap) {
                vsnprintf(heap, (size_t)n + 1, fmt, again);
                write_all(s_fd[file], heap, (size_t)n);
                free(heap);
            }
        } else if (n > 0) {
            write_all(s_fd[file], stack, (size_t)n);
        }
        va_end(again);
    }
}

static unsigned long long count_lines(const char *p, size_t n)
{
    unsigned long long lines = 0;
    const char *e = p + n;
    while (p < e && (p = (const char *)memchr(p, '\n', (size_t)(e - p))) != NULL) {
        lines++;
        p++;
    }
    return lines;
}

/* ---- putting a piece ----------------------------------------------------- */

/* Once recomp_log_end has begun, a thread's next piece waits for the rings
 * to be written out (a short while at most), so it comes after the pieces
 * the thread put before. */
static void end_wait(void)
{
    long long until;
    if (__atomic_load_n(&s_end_done, __ATOMIC_ACQUIRE))
        return;
    until = now_ms() + END_WAIT_MS + PUT_WAIT_MS + 100;
    while (!__atomic_load_n(&s_end_done, __ATOMIC_ACQUIRE) && now_ms() < until)
        sleep_ms(1);
}

/* One piece into this thread's ring. 0 if the mode has moved on from the
 * ring (recomp_log_end), and the caller writes it at once instead. */
static int put(struct ring *r, int file, const char *text, uint32_t len)
{
    uint64_t head, tail;
    struct piece h;
    __atomic_exchange_n(&r->putting, 1, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&s_mode, __ATOMIC_SEQ_CST) != MODE_RING) {
        __atomic_store_n(&r->putting, 0, __ATOMIC_RELEASE);
        return 0;
    }
    head = r->head;
    tail = __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE);
    if (RING - (head - tail) < SPAN(len)) {
        /* Publish this owner's tid even if the drain saw the ring free
         * before we claimed it and hasn't looked at our head yet. */
        __atomic_fetch_add(&r->dropped[file], 1, __ATOMIC_RELEASE);
        __atomic_store_n(&r->putting, 0, __ATOMIC_RELEASE);
        return 1;
    }
    h.seq = __atomic_fetch_add(&s_seq, 1, __ATOMIC_RELAXED);
    h.len = len;
    h.file = (uint32_t)file;
    copy_in(r, head, &h, HEADER);
    copy_in(r, head + HEADER, text, len);
    __atomic_store_n(&r->head, head + SPAN(len), __ATOMIC_RELEASE);
    __atomic_store_n(&r->putting, 0, __ATOMIC_RELEASE);
    /* A concurrent drain can move the ring back below half while we
     * copy. Recheck after publishing, but only if half is reachable.
     * Use one tail for both sides of the crossing. */
    if (head - tail + SPAN(len) >= RING / 2) {
        tail = __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE);
        if (head - tail < RING / 2 && head + SPAN(len) - tail >= RING / 2)
            wake_logger();
    }
    return 1;
}

static void piece(int file, unsigned prefix, const char *fmt, va_list ap)
{
    unsigned long long t0 = now_ns(), dt;
    int mode = __atomic_load_n(&s_mode, __ATOMIC_ACQUIRE);
    char stack[PIECE_STACK], *text = stack, *heap = NULL;
    struct ring *r;
    va_list again;
    int n;

    if (mode == MODE_NOT_STARTED && prefix) {
        (void)va_arg(ap, int);  /* skip the severity with the header */
        fmt += prefix;
    }
    if ((mode != MODE_RING && mode != MODE_DIRECT) || t_busy || file < 0 || file >= FILES_MAX) {
        if (mode == MODE_ENDED)
            end_wait();
        direct(file, fmt, ap);
        return;
    }
    t_busy = 1;
    va_copy(again, ap);
    n = vsnprintf(stack, sizeof stack, fmt, ap);
    if (n >= (int)sizeof stack) {
        heap = (char *)malloc((size_t)n + 1);
        if (heap) {
            vsnprintf(heap, (size_t)n + 1, fmt, again);
            text = heap;
        } else {
            n = (int)sizeof stack - 1;
        }
    }
    va_end(again);
    if (n <= 0)
        goto done;

    if (mode == MODE_DIRECT) {
        /* The old way, timed: the thread writes its own piece. */
        if (file == 0)
            fwrite(text, 1, (size_t)n, stderr);
        else
            write_all(s_fd[file], text, (size_t)n);
        __atomic_fetch_add(&s_lines, count_lines(text, (size_t)n), __ATOMIC_RELAXED);
        __atomic_fetch_add(&s_bytes, (unsigned long long)n, __ATOMIC_RELAXED);
        dt = now_ns() - t0;
        {
            unsigned long long was = __atomic_load_n(&s_direct_longest_ns, __ATOMIC_RELAXED);
            while (dt > was && !__atomic_compare_exchange_n(&s_direct_longest_ns, &was, dt, 0,
                                                            __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
        }
        goto done;
    }

    r = ring_mine(0);
    {
        const char *p = text;
        size_t left = (size_t)n;
        while (left > 0) {
            uint32_t len = left > PIECE_MAX ? PIECE_MAX : (uint32_t)left;
            if (!r || !put(r, file, p, len)) {
                /* No ring, or the log has ended since: the rest at once,
                 * after what the rings held. */
                if (r)
                    end_wait();
                if (file == 0)
                    fwrite(p, 1, left, stderr);
                else
                    write_all(s_fd[file], p, left);
                break;
            }
            p += len;
            left -= len;
        }
    }
    if (r) {
        unsigned long long was = __atomic_load_n(&r->longest_ns, __ATOMIC_RELAXED);
        dt = now_ns() - t0;
        while (dt > was && !__atomic_compare_exchange_n(&r->longest_ns, &was, dt, 0,
                                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
    }
done:
    free(heap);
    t_busy = 0;
}

long long recomp_report_tick(void)
{
    return __atomic_load_n(&s_tick_ms, __ATOMIC_RELAXED);
}

int recomp_report_due(struct report_window *w, long long tick)
{
    if (!w->started) {
        w->started = 1;
        w->last = w->start == REPORT_UPTIME ? 0 : tick;
        w->next = w->last + w->period;
    }
    if (tick < w->last) {  /* wrapped caller clock */
        w->next = tick;
    }
    if (tick < w->next)
        return 0;
    w->last = tick;
    w->next = (w->start == REPORT_FIXED ? w->next : tick) + w->period;
    if (w->next <= tick)
        w->next = tick + w->period;  /* no burst of catch-up reports */
    return 1;
}

int recomp_log_marked(void)
{
    return __atomic_load_n(&s_mode, __ATOMIC_ACQUIRE) != MODE_NOT_STARTED;
}

/* Keep a sample and its readable text in the same piece. The format is
 * assembled only on report ticks. Only identifiers and unsigned decimal
 * digits may enter the prefix. Never interpret a value as a conversion. */
void recomp_report_write(const char *group, const struct report_counter *fields,
                         const char *tag, const char *fmt, ...)
{
    char record[2048];
    va_list ap;
    size_t used = 0;
    if (recomp_log_marked()) {
        int n = snprintf(record, sizeof record, "@I%s{%s", tag, group);
        while (n > 0 && (size_t)n < sizeof record - used) {
            used += (size_t)n;
            if (!fields->name) {
                if (!memchr(record, '%', used) && strlen(fmt) + 3 <= sizeof record - used) {
                    memcpy(record + used, "} ", 2);
                    memcpy(record + used + 2, fmt, strlen(fmt) + 1);
                    fmt = record;
                }
                break;
            }
            n = snprintf(record + used, sizeof record - used, " %s=%llu",
                         fields->name, fields->value);
            fields++;
        }
    }
    va_start(ap, fmt);
    piece(0, 0, fmt, ap);
    va_end(ap);
}

/* Command-line tools and callers that never start logging keep plain
 * stderr. After shutdown (including crash handlers) keep recording levels. */
void recomp_log_record(unsigned prefix, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    piece(0, prefix, fmt, ap);
    va_end(ap);
}

void recomp_log_more(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    piece(0, 0, fmt, ap);
    va_end(ap);
}

void recomp_log_to(int file, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    piece(file, 0, fmt, ap);
    va_end(ap);
}

int recomp_log_file(const char *path)
{
    int fd, i;
#if defined(_WIN32)
    fd = _open(path, _O_WRONLY | _O_CREAT | _O_TRUNC | _O_TEXT | _O_NOINHERIT, _S_IREAD | _S_IWRITE);
#else
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
#endif
    if (fd < 0)
        return -1;
    i = __atomic_fetch_add(&s_files, 1, __ATOMIC_ACQ_REL);
    if (i >= FILES_MAX) {
        __atomic_fetch_sub(&s_files, 1, __ATOMIC_ACQ_REL);
#if defined(_WIN32)
        _close(fd);
#else
        close(fd);
#endif
        return -1;
    }
    /* The caller's path may be temporary. Keep only the destination name. */
    const char *base = path;
    for (const char *p = path; *p; p++)
        if (*p == '/' || *p == '\\')
            base = p + 1;
    snprintf(s_name[i], sizeof s_name[i], "%s", base);
    __atomic_store_n(&s_fd[i], fd, __ATOMIC_RELEASE);
    return i;
}

/* ---- the logger ------------------------------------------------------------ */

static void out_flush(struct drain *d, int file)
{
    if (d->used[file]) {
        write_all(__atomic_load_n(&s_fd[file], __ATOMIC_ACQUIRE), d->out[file], d->used[file]);
        d->used[file] = 0;
    }
}

/* The next piece in a ring, if the drain's look at it has one, into
 * d->next[i]. */
static void peek(struct drain *d, int i)
{
    d->have[i] = 0;
    if (d->tail[i] != d->head[i]) {
        copy_out(d->ring[i], d->tail[i], &d->next[i], HEADER);
        d->have[i] = 1;
    }
}

/* A look at every ring: the rings made since the last look (from rings
 * *n on), and each ring's head. A drain takes what its looks found, so it
 * ends however fast the threads log. */
static void look(struct drain *d, int *n)
{
    int made = __atomic_load_n(&s_rings_made, __ATOMIC_ACQUIRE), i;
    if (made > RINGS_MAX)
        made = RINGS_MAX;
    for (i = *n; i < made; i++) {
        d->ring[i] = NULL;
        d->have[i] = 0;
    }
    if (made > *n)
        *n = made;
    for (i = 0; i < *n; i++) {
        if (!d->ring[i]) {
            d->ring[i] = __atomic_load_n(&s_rings[i], __ATOMIC_ACQUIRE);
            if (!d->ring[i])
                continue;           /* made, and not there yet: the next look */
            d->tail[i] = __atomic_load_n(&d->ring[i]->tail, __ATOMIC_RELAXED);
            d->have[i] = 0;
        }
        d->head[i] = __atomic_load_n(&d->ring[i]->head, __ATOMIC_ACQUIRE);
        if (!d->have[i])
            peek(d, i);
    }
}

/* Every piece the rings hold, in the order of their numbers, into the files.
 * force: no waiting for a number not yet there (recomp_log_end, and
 * recomp_log_sync once its time is up). logger: 1 for the logger's and
 * recomp_log_sync's, which count what they write for the [LOG] line and
 * stop at the next piece once the log has ended; 0 for recomp_log_end's. */
static void drain(struct drain *d, int force, int logger)
{
    int n = 0, i, f, looked_again = 0;
    look(d, &n);
    for (;;) {
        int best = -1;
        struct piece h;
        struct ring *r;
        uint32_t span, len, taken;
        if (logger && __atomic_load_n(&s_mode, __ATOMIC_ACQUIRE) == MODE_ENDED)
            break;
        for (i = 0; i < n; i++)
            if (d->have[i] && (best < 0 || d->next[i].seq < d->next[best].seq))
                best = i;
        if (best < 0)
            break;
        h = d->next[best];
        if (h.seq > s_next && !force) {
            /* A piece before it came after the look, or is still being put. */
            long long now;
            if (!looked_again) {
                looked_again = 1;
                look(d, &n);
                continue;
            }
            now = now_ms();
            if (!d->gap_since_ms)
                d->gap_since_ms = now;
            if (now - d->gap_since_ms < GAP_MS)
                break;              /* the next drain looks again */
        }
        d->gap_since_ms = 0;
        r = d->ring[best];
        len = h.len;
        span = SPAN(len);
        f = h.file < FILES_MAX ? (int)h.file : 0;
        for (taken = 0; taken < len; ) {
            uint32_t room = OUT_BYTES - d->used[f], step = len - taken < room ? len - taken : room;
            copy_out(r, d->tail[best] + HEADER + taken, d->out[f] + d->used[f], step);
            if (logger && !__atomic_load_n(&r->logger, __ATOMIC_RELAXED)) {
                __atomic_fetch_add(&s_lines, count_lines((const char *)d->out[f] + d->used[f], step),
                                   __ATOMIC_RELAXED);
                __atomic_fetch_add(&s_bytes, (unsigned long long)step, __ATOMIC_RELAXED);
            }
            d->used[f] += step;
            taken += step;
            if (d->used[f] == OUT_BYTES)
                out_flush(d, f);
        }
        if (logger && !__atomic_load_n(&r->logger, __ATOMIC_RELAXED))
            __atomic_store_n(&s_wrote_from[best], 1, __ATOMIC_RELAXED);
        d->tail[best] += span;
        __atomic_store_n(&r->tail, d->tail[best], __ATOMIC_RELEASE);
        if (h.seq >= s_next)
            s_next = h.seq + 1;
        peek(d, best);
    }
    for (f = 0; f < FILES_MAX; f++)
        out_flush(d, f);
    /* Observe thread exit before reading its final counts. If it exits
     * during this scan, wait for the next drain before giving its ring
     * (and hence its thread ID) to another producer. */
    for (i = 0; i < n; i++) {
        struct ring *r = d->ring[i];
        int state;
        if (!r)
            continue;
        state = __atomic_load_n(&r->state, __ATOMIC_ACQUIRE);
        if (logger && __atomic_load_n(&s_mode, __ATOMIC_ACQUIRE) == MODE_RING) {
            for (f = 0; f < FILES_MAX; f++) {
                uint64_t total = __atomic_load_n(&r->dropped[f], __ATOMIC_ACQUIRE);
                unsigned long long gone = total - s_dropped_said[i][f];
                if (!gone)
                    continue;
                s_dropped_said[i][f] = total;
                __atomic_fetch_add(&s_dropped_window, gone, __ATOMIC_RELAXED);
                recomp_log(RL_WARN, LOG, " thread %lu's ring was full: %llu of its pieces dropped for %s\n",
                           __atomic_load_n(&r->tid, __ATOMIC_RELAXED), gone,
                           __atomic_load_n(&s_fd[f], __ATOMIC_ACQUIRE) >= 0 ? s_name[f] : "unopened file");
            }
        }
        if (state == RING_ENDED
            && __atomic_load_n(&r->head, __ATOMIC_ACQUIRE) == __atomic_load_n(&r->tail, __ATOMIC_RELAXED)) {
            __atomic_compare_exchange_n(&r->state, &state, RING_FREE, 0,
                                        __ATOMIC_RELEASE, __ATOMIC_RELAXED);
        }
    }
}

static int drainer_take(int wait_ms)
{
    long long until = now_ms() + wait_ms;
    for (;;) {
        int idle = 0;
        if (__atomic_compare_exchange_n(&s_drainer, &idle, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            __atomic_store_n(&s_drainer_tid, this_thread(), __ATOMIC_RELAXED);
            return 1;
        }
        if (now_ms() >= until)
            return 0;
        sleep_ms(1);
    }
}

static void drainer_give(void)
{
    __atomic_store_n(&s_drainer_tid, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&s_drainer, 0, __ATOMIC_RELEASE);
}

static void fmt_us(char *b, size_t n, unsigned long long ns)
{
    if (ns >= 10000000ull)
        snprintf(b, n, "%llu ms", ns / 1000000ull);
    else if (ns >= 1000000ull)
        snprintf(b, n, "%llu.%llu ms", ns / 1000000ull, ns / 100000ull % 10);
    else
        snprintf(b, n, "%llu us", ns / 1000ull);
}

/* The [LOG] line: what the log cost since the last one. None when nothing
 * but the [LOG] lines was logged. */
static void report(void)
{
    char took[32], wrote[32];
    unsigned long long lines, bytes, longest = 0, dropped;
    int threads = 0, n = __atomic_load_n(&s_rings_made, __ATOMIC_ACQUIRE), i;
    long long now = now_ms(), secs = (now - s_report_from_ms + 500) / 1000;
    int mode = __atomic_load_n(&s_mode, __ATOMIC_ACQUIRE);

    if (n > RINGS_MAX)
        n = RINGS_MAX;
    lines = RC_TAKE(s_lines);
    bytes = RC_TAKE(s_bytes);
    dropped = RC_TAKE(s_dropped_window);
    s_report_from_ms = now;
    for (i = 0; i < n; i++) {
        struct ring *r = __atomic_load_n(&s_rings[i], __ATOMIC_ACQUIRE);
        unsigned long long t;
        if (!r || __atomic_load_n(&r->logger, __ATOMIC_RELAXED))
            continue;
        threads += __atomic_exchange_n(&s_wrote_from[i], 0, __ATOMIC_RELAXED);
        t = __atomic_exchange_n(&r->longest_ns, 0, __ATOMIC_RELAXED);
        if (t > longest)
            longest = t;
    }
    if (mode == MODE_DIRECT)
        longest = RC_TAKE(s_direct_longest_ns);
    if (!lines && !dropped)
        return;
    fmt_us(took, sizeof took, longest);
    unsigned long long write_ns = RC_TAKE(s_write_longest_ns);
    fmt_us(wrote, sizeof wrote, write_ns);
    if (mode == MODE_DIRECT)
        recomp_report(RC_FIELDS(logger, RC(lines, lines), RC(bytes, bytes), RC(dropped, dropped),
                                RC(piece_ns, longest), RC(write_ns, write_ns), RC(threads, threads)),
                      LOG, " the last %lld s: %llu lines, %llu KB, each written by the thread that logged it "
                   "(RECOMP_LOG_DIRECT); the longest a thread spent on a piece %s\n",
                   secs, lines, (bytes + 1023) / 1024, took);
    else
        recomp_report(RC_FIELDS(logger, RC(lines, lines), RC(bytes, bytes), RC(dropped, dropped),
                                RC(piece_ns, longest), RC(write_ns, write_ns), RC(threads, threads)),
                      LOG, " the last %lld s: %llu lines, %llu KB, from %d threads through their rings; "
                   "the longest a thread spent on a piece %s; %llu dropped; the logger's longest write %s\n",
                   secs, lines, (bytes + 1023) / 1024, threads, took, dropped, wrote);
}

int recomp_log_on_report(void (*fn)(void))
{
    int i = __atomic_fetch_add(&s_reporters_n, 1, __ATOMIC_ACQ_REL);
    if (i >= REPORTERS) {
        __atomic_fetch_sub(&s_reporters_n, 1, __ATOMIC_ACQ_REL);
        return 0;
    }
    __atomic_store_n(&s_reporters[i], fn, __ATOMIC_RELEASE);
    return 1;
}

/* Every ten seconds: what the logs that hold lines back held, then the
 * [LOG] line, which counts their lines with the rest. */
static void report_all(void)
{
    int n = __atomic_load_n(&s_reporters_n, __ATOMIC_ACQUIRE), i;
    for (i = 0; i < n && i < REPORTERS; i++) {
        void (*fn)(void) = __atomic_load_n(&s_reporters[i], __ATOMIC_ACQUIRE);
        if (fn)
            fn();
    }
    report();
}

void recomp_log_report_now(void) { report_all(); }

#if defined(_WIN32)
static DWORD WINAPI logger_main(void *arg)
#else
static void *logger_main(void *arg)
#endif
{
    struct ring *mine;
    (void)arg;
    mine = ring_mine(1);
    (void)mine;
    for (;;) {
        int woke = logger_wait();
        if (__atomic_load_n(&s_mode, __ATOMIC_ACQUIRE) == MODE_ENDED)
            break;
        if (!__atomic_load_n(&s_hold, __ATOMIC_RELAXED) && drainer_take(0)) {
            if (__atomic_load_n(&s_mode, __ATOMIC_ACQUIRE) == MODE_RING)
                drain(&s_drain, 0, 1);
            drainer_give();
        }
#ifdef RECOMP_LOG_TEST
        recomp_log_test_drained(woke);
#else
        (void)woke;
#endif
        long long tick = now_ms();
        __atomic_store_n(&s_tick_ms, tick, __ATOMIC_RELAXED);
        if (recomp_report_due(&s_log_window, tick))
            report_all();
    }
    return 0;
}

void recomp_log_start(int direct)
{
    int want = direct ? MODE_DIRECT : MODE_RING, ok;
    if (__atomic_load_n(&s_mode, __ATOMIC_ACQUIRE) != MODE_NOT_STARTED)
        return;
#if defined(_WIN32)
    QueryPerformanceFrequency(&s_qpf);
    s_fls = FlsAlloc(ring_thread_end_fls);
    if (!direct && !s_wake)
        s_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
#else
    s_key_made = pthread_key_create(&s_key, ring_thread_end) == 0;
#if defined(__linux__)
    if (!direct && s_wake < 0)
        s_wake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
#endif
#endif
    s_report_from_ms = now_ms();
    recomp_report_due(&s_log_window, s_report_from_ms);
    __atomic_store_n(&s_tick_ms, s_report_from_ms, __ATOMIC_RELAXED);
    /* The mode before the thread, so the logger's first drain finds it. */
    __atomic_store_n(&s_mode, want, __ATOMIC_SEQ_CST);
#if defined(_WIN32)
    {
        HANDLE h = CreateThread(NULL, 0, logger_main, NULL, 0, NULL);
        ok = h != NULL;
        if (h)
            CloseHandle(h);
    }
#else
    {
        pthread_t t;
        pthread_attr_t a;
        pthread_attr_init(&a);
        pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
        ok = pthread_create(&t, &a, logger_main, NULL) == 0;
        pthread_attr_destroy(&a);
    }
#endif
    if (!ok) {
        __atomic_store_n(&s_tick_ms, 0, __ATOMIC_RELAXED);
        __atomic_store_n(&s_mode, MODE_NOT_STARTED, __ATOMIC_SEQ_CST);
        recomp_log(RL_WARN, LOG, " no thread of its own could start: each line is written at once by its thread\n");
        return;
    }
    atexit(recomp_log_end);
    if (want == MODE_DIRECT)
        recomp_log(RL_INFO, LOG, " each line written at once by the thread that logs it (RECOMP_LOG_DIRECT)\n");
    else
        recomp_log(RL_INFO, LOG, " each line goes into its thread's ring; the logger drains every %d ms or at half full\n",
                   DRAIN_MS);
}

void recomp_log_sync(void)
{
    uint64_t want;
    long long until;
    if (__atomic_load_n(&s_mode, __ATOMIC_ACQUIRE) != MODE_RING)
        return;
    want = __atomic_load_n(&s_seq, __ATOMIC_SEQ_CST);
    if (!drainer_take(END_WAIT_MS))
        return;
    until = now_ms() + GAP_MS;
    while (__atomic_load_n(&s_mode, __ATOMIC_ACQUIRE) == MODE_RING) {
        drain(&s_drain, now_ms() >= until, 1);
        if (s_next >= want || now_ms() >= until)
            break;
        sleep_ms(1);
    }
    drainer_give();
}

void recomp_log_end(void)
{
    long long until;
    int i, n, was = __atomic_exchange_n(&s_mode, MODE_ENDED, __ATOMIC_SEQ_CST);
    if (was != MODE_RING) {
        if (was != MODE_ENDED)
            __atomic_store_n(&s_end_done, 1, __ATOMIC_RELEASE);
        return;
    }
    /* The logger, or recomp_log_sync, stops at its next piece. Not when this
     * is that thread, crashing in its drain. */
    until = now_ms() + END_WAIT_MS;
    while (__atomic_load_n(&s_drainer, __ATOMIC_ACQUIRE)
           && __atomic_load_n(&s_drainer_tid, __ATOMIC_RELAXED) != this_thread()
           && now_ms() < until)
        sleep_ms(1);
    /* Each piece a thread is halfway through. */
    until = now_ms() + PUT_WAIT_MS;
    n = __atomic_load_n(&s_rings_made, __ATOMIC_ACQUIRE);
    if (n > RINGS_MAX)
        n = RINGS_MAX;
    for (i = 0; i < n; i++) {
        struct ring *r = __atomic_load_n(&s_rings[i], __ATOMIC_ACQUIRE);
        while (r && r != t_ring && __atomic_load_n(&r->putting, __ATOMIC_ACQUIRE) && now_ms() < until)
            sleep_ms(1);
    }
    drain(&s_end_drain, 1, 0);
    __atomic_store_n(&s_end_done, 1, __ATOMIC_RELEASE);
}

/* ---- the rate limits and the tests' hooks --------------------------------- */

int recomp_log_due(long long *next, unsigned *held, int ms)
{
    long long now = now_ms(), due = __atomic_load_n(next, __ATOMIC_RELAXED);
    unsigned h;
    if (now < due || !__atomic_compare_exchange_n(next, &due, now + ms, 0,
                                                  __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
        __atomic_fetch_add(held, 1, __ATOMIC_RELAXED);
        return 0;
    }
    h = __atomic_exchange_n(held, 0, __ATOMIC_RELAXED);
    if (h)
        recomp_log(RL_INFO, LOG, " %u more like the next held back, one each %d ms\n", h, ms);
    return 1;
}

void recomp_log_hold(int on) { __atomic_store_n(&s_hold, on, __ATOMIC_RELAXED); }

unsigned long long recomp_log_dropped(void)
{
    unsigned long long all = 0;
    int n = __atomic_load_n(&s_rings_made, __ATOMIC_ACQUIRE), i;
    for (i = 0; i < n && i < RINGS_MAX; i++) {
        struct ring *r = __atomic_load_n(&s_rings[i], __ATOMIC_ACQUIRE);
        if (r) {
            for (int f = 0; f < FILES_MAX; f++)
                all += __atomic_load_n(&r->dropped[f], __ATOMIC_RELAXED);
        }
    }
    return all;
}

int recomp_log_rings(void) { return __atomic_load_n(&s_rings_made, __ATOMIC_ACQUIRE); }
