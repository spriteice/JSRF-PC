/* Host monotonic time. Keep the OS origin for absolute sleeps, display
 * timestamps and the kernel's raw performance counter. No startup required. */
#ifndef PLATFORM_HOST_CLOCK_H
#define PLATFORM_HOST_CLOCK_H

#include <stdint.h>
#include <time.h>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

/* Elapsed time between two nonnegative, full-width host readings in the
 * same units. Across threads QPC can put a sample one tick before its
 * origin. Keep that out of unsigned durations. Never adjust raw samples
 * or deadlines here, and leave wrapping 32-bit ticks to the GPU. */
static inline int64_t host_clock_delta(int64_t now, int64_t start)
{
    return now > start ? now - start : 0;
}

/* Split before multiplying. Even a few minutes of QPC ticks can overflow
 * when multiplied by a billion. All rates here are in units per second. */
static inline uint64_t host_clock_scale(uint64_t ticks, uint64_t hz, uint64_t units)
{
    if (!hz || !units) return 0;
    if (hz == units) return ticks;
    uint64_t rem = ticks % hz;
    uint64_t whole = ticks / hz * units;
    if (rem > UINT64_MAX / units)
        return whole + (uint64_t)(((unsigned __int128)rem * units) / hz);
    return whole + rem * units / hz;
}

#if defined(_WIN32)
static inline int64_t host_clock_hz(void)
{
    /* The rate is fixed. Concurrent first reads can publish the same value
     * without a lock, including when logging before runtime startup. */
    static int64_t cached;
    int64_t hz = __atomic_load_n(&cached, __ATOMIC_RELAXED);
    if (!hz) {
        LARGE_INTEGER f;
        if (!QueryPerformanceFrequency(&f) || f.QuadPart <= 0) return 0;
        hz = f.QuadPart;
        __atomic_store_n(&cached, hz, __ATOMIC_RELAXED);
    }
    return hz;
}

static inline int64_t host_clock_ticks(void)
{
    LARGE_INTEGER count;
    return QueryPerformanceCounter(&count) ? count.QuadPart : 0;
}
#else
/* Also reached from the suspend signal handler. Keep this async-signal-safe. */
static inline struct timespec host_clock_time(void)
{
    struct timespec t = { 0, 0 };
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t;
}

static inline int64_t host_clock_hz(void) { return 1000000000; }

static inline int64_t host_clock_ticks(void)
{
    struct timespec t = host_clock_time();
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}
#endif

static inline int64_t host_clock_ns(void)
{
    return (int64_t)host_clock_scale(host_clock_ticks(), host_clock_hz(), 1000000000);
}

static inline int64_t host_clock_us(void)
{
    return (int64_t)host_clock_scale(host_clock_ticks(), host_clock_hz(), 1000000);
}

static inline int64_t host_clock_ms(void)
{
    return (int64_t)host_clock_scale(host_clock_ticks(), host_clock_hz(), 1000);
}

#if defined(_WIN32)
static inline struct timespec host_clock_time(void)
{
    int64_t ns = host_clock_ns();
    struct timespec t = { (time_t)(ns / 1000000000), (long)(ns % 1000000000) };
    return t;
}
#endif

static inline double host_clock_seconds_from_ticks(int64_t ticks)
{
    int64_t hz = host_clock_hz();
    return hz ? (double)ticks / (double)hz : 0.0;
}

static inline double host_clock_seconds(void)
{
#if defined(_WIN32)
    return host_clock_seconds_from_ticks(host_clock_ticks());
#else
    struct timespec t = host_clock_time();
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
#endif
}

static inline double host_clock_fractional_ms(void)
{
#if defined(_WIN32)
    int64_t hz = host_clock_hz();
    return hz ? (double)host_clock_ticks() * 1000.0 / (double)hz : 0.0;
#else
    struct timespec t = host_clock_time();
    return (double)t.tv_sec * 1000.0 + (double)t.tv_nsec * 1e-6;
#endif
}

/* Each caller owns its first-use origin, initially -1. Return 1 to the
 * reader that set it, 0 to the rest. All readers get the winning tick
 * through start and can then sample again. Zero is a valid tick. */
static inline int host_clock_start(int64_t *origin, int64_t *start)
{
    *start = __atomic_load_n(origin, __ATOMIC_ACQUIRE);
    if (*start != -1) return 0;
    int64_t now = host_clock_ticks();
    if (!__atomic_compare_exchange_n(origin, start, now, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return 0;
    *start = now;
    return 1;
}

static inline double host_clock_elapsed_seconds(int64_t *origin)
{
    int64_t start;
    if (host_clock_start(origin, &start)) return 0.0;
    return host_clock_seconds_from_ticks(host_clock_delta(host_clock_ticks(), start));
}

#endif /* PLATFORM_HOST_CLOCK_H */
