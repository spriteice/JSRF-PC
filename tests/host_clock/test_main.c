/* Substitute only the OS reads. All conversions, origins and deadlines
 * below are the ones the runtime uses, including before logger startup. */
#define _GNU_SOURCE
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

static int64_t ticks;
static int64_t *competing_origin;

static int64_t read_ticks(void)
{
    int64_t sample = ticks;
    if (competing_origin) {
        /* Another reader publishes a later start while this one has
         * sampled the clock but has yet to publish its origin. */
        __atomic_store_n(competing_origin, sample + 1, __ATOMIC_RELAXED);
        competing_origin = NULL;
        ticks += 3;
    }
    return sample;
}

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define TEST_HZ 20000000LL  /* catch an assumed 10 MHz frequency */
static BOOL fake_counter(LARGE_INTEGER *out)
{
    out->QuadPart = read_ticks();
    return TRUE;
}
static BOOL fake_frequency(LARGE_INTEGER *out)
{
    out->QuadPart = TEST_HZ;
    return TRUE;
}
#define QueryPerformanceCounter fake_counter
#define QueryPerformanceFrequency fake_frequency
#else
#define TEST_HZ 1000000000LL
static int fake_clock(clockid_t id, struct timespec *out)
{
    int64_t sample = read_ticks();
    CHECK(id == CLOCK_MONOTONIC);
    out->tv_sec = sample / TEST_HZ;
    out->tv_nsec = sample % TEST_HZ;
    return 0;
}
#define clock_gettime fake_clock
#endif
#include "platform/host_clock.h"
#undef clock_gettime
#undef QueryPerformanceCounter
#undef QueryPerformanceFrequency
#include "platform/recomp_log.c"
#if defined(_WIN32)
#include "platform/xbox_winnt.h"
#endif

static void conversions(void)
{
    struct timespec t;
    ticks = 12 * TEST_HZ + 1234567 * (TEST_HZ / 10000000);
    CHECK(host_clock_ticks() == ticks && host_clock_hz() == TEST_HZ);
    CHECK(host_clock_ns() == 12123456700LL);
    CHECK(host_clock_us() == 12123456);
    CHECK(host_clock_ms() == 12123);
    CHECK(fabs(host_clock_seconds() - 12.1234567) < 1e-12);
    CHECK(fabs(host_clock_seconds_from_ticks(ticks) - 12.1234567) < 1e-12);
    CHECK(host_clock_seconds_from_ticks(TEST_HZ / 64) == 0.015625);
    CHECK(fabs(host_clock_fractional_ms() - 12123.4567) < 1e-9);
    t = host_clock_time();
    CHECK(t.tv_sec == 12 && t.tv_nsec == 123456700);

    /* One tick before a full second, well beyond 32-bit milliseconds. */
    ticks = 10000000 * TEST_HZ - 1;
    t = host_clock_time();
    CHECK(t.tv_sec == 9999999 && t.tv_nsec == 1000000000 - 1000000000 / TEST_HZ);
    CHECK(host_clock_ms() == 9999999999LL);
    CHECK(host_clock_us() == 9999999999999LL);
    CHECK(host_clock_ns() == 10000000000000000LL - 1000000000 / TEST_HZ);
    /* A long stall at 3 GHz overflows a signed multiply before division. */
    CHECK(host_clock_scale(UINT32_MAX, 1000000, 3000000000ULL) == 12884901885000ULL);
    CHECK(host_clock_scale(1, 0, 1000000) == 0);
    CHECK(host_clock_scale(30000002, 3, 1000000000) == 10000000666666666ULL);
    CHECK(host_clock_scale(19999999999ULL, 20000000000ULL, 1000000000) == 999999999);
    CHECK(host_clock_scale(TEST_HZ + TEST_HZ / 2, TEST_HZ, 733333333) == 1099999999);
}

static void origins(void)
{
    static int64_t a = -1, b = -1;
    ticks = 0;
    CHECK(host_clock_elapsed_seconds(&a) == 0);
    ticks = TEST_HZ - 1;
    CHECK(host_clock_elapsed_seconds(&b) == 0);
    ticks++;
    CHECK(host_clock_elapsed_seconds(&a) == 1.0);
    CHECK(host_clock_elapsed_seconds(&b) == 1.0 / TEST_HZ);
    b = -1;
    competing_origin = &b;
    CHECK(host_clock_elapsed_seconds(&b) == 2.0 / TEST_HZ);
    CHECK(b == TEST_HZ + 1);

    /* A cross-thread sample just before the origin is no elapsed time.
     * The raw counter still reports it. A later tick must count normally. */
    ticks = b - 1;
    CHECK(host_clock_ticks() == b - 1);
    CHECK(host_clock_elapsed_seconds(&b) == 0.0);
    CHECK(host_clock_scale(host_clock_delta(host_clock_ticks(), b), TEST_HZ, 733333333) == 0);
    ticks = b + 1;
    CHECK(host_clock_elapsed_seconds(&b) == 1.0 / TEST_HZ);
}

static void deadlines(void)
{
    long long next = 0;
    unsigned held = 0;
    struct report_window normal = REPORT_WINDOW(1, REPORT_DELAY);
    struct report_window gpu = REPORT_WINDOW(1, REPORT_DELAY);
    ticks = (1LL << 32) * (TEST_HZ / 1000) - 1;
    CHECK(recomp_log_due(&next, &held, 1) && next == (1LL << 32));
    CHECK(!recomp_report_due(&normal, host_clock_ms()));
    CHECK(!recomp_report_due(&gpu, recomp_report_at32(&gpu, (uint32_t)host_clock_ms())));
    CHECK(!recomp_log_due(&next, &held, 1) && held == 1);
    ticks++;
#if defined(_WIN32)
    CHECK(GetTickCount() == 0 && GetTickCount64() == (1ULL << 32));
#endif
    CHECK(recomp_log_due(&next, &held, 1) && held == 0);
    CHECK(recomp_report_due(&normal, host_clock_ms()));
    CHECK(recomp_report_due(&gpu, recomp_report_at32(&gpu, (uint32_t)host_clock_ms())));
    ticks -= TEST_HZ;
    CHECK(!recomp_report_due(&normal, host_clock_ms()));
    CHECK(!recomp_log_due(&next, &held, 1));
}

int main(void)
{
    conversions();
    origins();
    deadlines();
    puts("host_clock: conversions, origins, deadlines and wrap passed");
    return 0;
}
