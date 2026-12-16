/**
 * The sound output's ring, without SDL: what the emulated APU pushes
 * (xa2_submit_samples), what the device pulls (sa_pull), the counts the APU
 * paces itself on, Audio > Mute, and RECOMP_APU_FAKE_SINK's thread that
 * pulls as a device would. apu_sdl.c opens the device and hands its pulls
 * here. Apart from it so that tests/apu_pacing links it.
 */

#include "apu_xaudio2.h"
#include "platform/switches.h"
#include "apu_ring.h"

#include <stdatomic.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <pthread.h>
#include "platform/recomp_log.h"

static int              sa_active;

static int16_t          sa_ring[SA_RING_FRAMES][SA_CHANNELS];
static _Atomic uint32_t sa_wr, sa_rd;
static _Atomic uint32_t sa_underruns;
static _Atomic uint32_t g_drops;
static _Atomic uint64_t g_last_pull_ms;
static _Atomic int      g_muted;        /* Audio > Mute (xa2_set_mute) */
/* The device's pulls, for RECOMP_APU_STATS' line (row 12b's G8 and G10):
 * how many since the line, and the longest time between two, in us. */
static _Atomic uint32_t g_pulls;
static _Atomic uint64_t g_pull_us, g_pull_gap_us;

static uint64_t sa_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000);
}

static uint64_t sa_now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)(ts.tv_nsec / 1000);
}

/* One device pull: n frames out of the ring, silence for any it lacks. */
void sa_pull(int16_t (*out)[SA_CHANNELS], uint32_t want)
{
    uint32_t rd = atomic_load_explicit(&sa_rd, memory_order_relaxed);
    uint32_t wr = atomic_load_explicit(&sa_wr, memory_order_acquire);
    uint32_t have = wr - rd;
    uint32_t i, n = have < want ? have : want;

    atomic_store_explicit(&g_last_pull_ms, sa_now_ms(), memory_order_relaxed);
    {   uint64_t now = sa_now_us();
        uint64_t last = atomic_exchange_explicit(&g_pull_us, now, memory_order_relaxed);
        if (last && now - last > atomic_load_explicit(&g_pull_gap_us, memory_order_relaxed))
            atomic_store_explicit(&g_pull_gap_us, now - last, memory_order_relaxed);
        atomic_fetch_add_explicit(&g_pulls, 1, memory_order_relaxed); }
    for (i = 0; i < n; i++)
        memcpy(out[i], sa_ring[(rd + i) & (SA_RING_FRAMES - 1)], sizeof sa_ring[0]);
    if (n < want) {
        memset(out[n], 0, (want - n) * sizeof sa_ring[0]);
        atomic_fetch_add_explicit(&sa_underruns, 1, memory_order_relaxed);
    }
    /* Muted: taken from the ring as ever, so the APU's pacing on the pulls
     * is the same, and silence played in its place. */
    if (atomic_load_explicit(&g_muted, memory_order_relaxed))
        memset(out, 0, want * sizeof sa_ring[0]);
    atomic_store_explicit(&sa_rd, rd + n, memory_order_release);
}

/* RECOMP_APU_FAKE_SINK=1 (test only): no audio device -- a thread pulls
 * SA_BUF_FRAMES from the ring every SA_BUF_FRAMES/48000 s and throws them
 * away, the way the device would. RECOMP_APU_SINK_RAW=<path> keeps what it
 * pulled (raw s16 stereo 48 kHz). */
static pthread_t sa_fake_thread;
static void *sa_fake_sink(void *arg)
{
    static int16_t scratch[SA_BUF_FRAMES][SA_CHANNELS];
    struct timespec next;
    const long period_ns = (long)((uint64_t)SA_BUF_FRAMES * 1000000000ull / SA_RATE);
    FILE *raw = NULL;
    { const char *p = sw_text(SW_RECOMP_APU_SINK_RAW);
      if (p) raw = fopen(p, "wb"); }
    (void)arg;
    clock_gettime(CLOCK_MONOTONIC, &next);
    for (;;) {
        next.tv_nsec += period_ns;
        while (next.tv_nsec >= 1000000000L) { next.tv_nsec -= 1000000000L; next.tv_sec++; }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
        sa_pull(scratch, SA_BUF_FRAMES);
        if (raw) fwrite(scratch, sizeof scratch, 1, raw);
    }
    return NULL;
}

int sa_start_fake_sink(void)
{
    return pthread_create(&sa_fake_thread, NULL, sa_fake_sink, NULL) == 0;
}

void sa_reset(void)
{
    atomic_store(&sa_wr, 0);
    atomic_store(&sa_rd, 0);
}

void sa_set_active(int on) { sa_active = on; }

int xa2_is_active(void) { return sa_active; }

uint32_t sa_underrun_count(void) { return atomic_load(&sa_underruns); }

int xa2_get_buffer_size(void) { return SA_BUF_FRAMES; }

void xa2_set_mute(int on) { atomic_store_explicit(&g_muted, on != 0, memory_order_relaxed); }

int xa2_muted(void) { return atomic_load_explicit(&g_muted, memory_order_relaxed); }

int xa2_ring_level(void)
{
    if (!sa_active) return -1;
    return (int)(atomic_load_explicit(&sa_wr, memory_order_acquire)
               - atomic_load_explicit(&sa_rd, memory_order_acquire));
}

int xa2_ms_since_pull(void)
{
    uint64_t t;
    if (!sa_active) return -1;
    t = atomic_load_explicit(&g_last_pull_ms, memory_order_relaxed);
    if (!t) return 1 << 30;
    return (int)(sa_now_ms() - t);
}

int xa2_submit_samples(const int16_t *samples, int num_samples)
{
    uint32_t wr, rd, space;
    int i;

    if (!sa_active || num_samples <= 0) return 0;
    wr = atomic_load_explicit(&sa_wr, memory_order_relaxed);
    rd = atomic_load_explicit(&sa_rd, memory_order_acquire);
    space = SA_RING_FRAMES - (wr - rd);
    /* Full: the guest is ahead of real time. Drop the oldest audio, not the
     * newest, so the delay cannot grow without bound. */
    if ((uint32_t)num_samples > space) {
        uint32_t drop = (uint32_t)num_samples - space;
        atomic_store_explicit(&sa_rd, rd + drop, memory_order_release);
        atomic_fetch_add_explicit(&g_drops, drop, memory_order_relaxed);
    }
    /* RECOMP_APU_STATS=1: how the ring is doing, once a second. */
    { static struct report_window window = REPORT_WINDOW(1000, REPORT_DELAY);
      static uint32_t lu, ld;
      if (sw_given(SW_RECOMP_APU_STATS)) {
          long long now = recomp_report_tick(), last_ms = window.last;
          if (!now) now = (long long)sa_now_ms();
          if (recomp_report_due(&window, now)) {
              uint32_t u = atomic_load(&sa_underruns), dr = atomic_load(&g_drops);
              recomp_report_i(RC_FIELDS(ring, RC(frames, wr - rd), RC(underruns, u - lu),
                                        RC(dropped, dr - ld)), APU, " ring %u/%u frames (%.0f ms), "
                      "%u underruns/s, %u frames dropped/s\n",
                      wr - rd, (unsigned)SA_RING_FRAMES,
                      (double)(wr - rd) * 1000.0 / SA_RATE, u - lu, dr - ld);
              /* The device's own cadence (row 12b's G8 and G10): its pulls
               * in the last second and the longest wait between two. */
              unsigned pulls = atomic_exchange_explicit(&g_pulls, 0, memory_order_relaxed);
              uint64_t gap = atomic_exchange_explicit(&g_pull_gap_us, 0, memory_order_relaxed);
              recomp_report_i(RC_FIELDS(device, RC(pulls, pulls), RC(ms, now - last_ms),
                                        RC(max_gap_us, gap)), APU,
                      " the device pulled %u times in %.2f s, the longest %.1f ms between two\n",
                      pulls, (double)(now - last_ms) / 1000.0, (double)gap / 1000.0);
              lu = u; ld = dr;
          }
      } }
    for (i = 0; i < num_samples; i++)
        memcpy(sa_ring[(wr + (uint32_t)i) & (SA_RING_FRAMES - 1)],
               &samples[i * SA_CHANNELS], sizeof sa_ring[0]);
    atomic_store_explicit(&sa_wr, wr + (uint32_t)num_samples, memory_order_release);
    return 1;
}
