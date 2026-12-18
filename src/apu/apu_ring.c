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
#include "platform/host_clock.h"
#include "platform/recomp_log.h"

static _Atomic int sa_active, sa_period = SA_BUF_FRAMES, sa_error;
/* Only the short sample copies and cursor updates share this lock.
 * The producer may discard old samples when the device stops. */
static pthread_mutex_t samples_lock = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint32_t startup_short, missing_frames;
static int started;
static uint32_t since_pull;
#define ENCODE_FRAMES 256u

void sa_set_period(int frames)
{
    if (frames > 0 && frames <= SA_RING_FRAMES) atomic_store(&sa_period, frames);
}

int xa2_target_frames(void)
{
    int ms = sw_int(SW_RECOMP_APU_RING_MS);
    int target = ms <= 0 ? 40 * 48 : ms > SA_RING_FRAMES / 48 ? SA_RING_FRAMES : ms * 48;
    int minimum = 2 * atomic_load(&sa_period);
    if (target < minimum) target = minimum;
    return target > SA_RING_FRAMES - 256 ? SA_RING_FRAMES - 256 : target;
}

int xa2_fill_error(void)
{
    return sa_active ? atomic_load(&sa_error) : 0;
}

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

/* One device pull: n frames out of the ring, silence for any it lacks. */
void sa_pull(int16_t (*out)[SA_CHANNELS], uint32_t want)
{
    pthread_mutex_lock(&samples_lock);
    uint32_t rd = atomic_load_explicit(&sa_rd, memory_order_relaxed);
    uint32_t wr = atomic_load_explicit(&sa_wr, memory_order_acquire);
    uint32_t have = wr - rd;
    uint32_t i, n = have < want ? have : want;

    since_pull = 0;
    atomic_store(&sa_error, (int)have - xa2_target_frames());
    atomic_store_explicit(&g_last_pull_ms, host_clock_ms(), memory_order_relaxed);
    {   uint64_t now = host_clock_us();
        uint64_t last = atomic_exchange_explicit(&g_pull_us, now, memory_order_relaxed);
        uint64_t gap = host_clock_delta(now, last);
        if (last && gap > atomic_load_explicit(&g_pull_gap_us, memory_order_relaxed))
            atomic_store_explicit(&g_pull_gap_us, gap, memory_order_relaxed);
        atomic_fetch_add_explicit(&g_pulls, 1, memory_order_relaxed); }
    for (i = 0; i < n; i++)
        memcpy(out[i], sa_ring[(rd + i) & (SA_RING_FRAMES - 1)], sizeof sa_ring[0]);
    if (n < want) {
        memset(out[n], 0, (want - n) * sizeof sa_ring[0]);
        if (!started) atomic_fetch_add(&startup_short, 1);
        atomic_fetch_add(&missing_frames, want - n);
        atomic_fetch_add_explicit(&sa_underruns, 1, memory_order_relaxed);
    }
    if (n) started = 1;
    atomic_store_explicit(&sa_rd, rd + n, memory_order_release);
    pthread_mutex_unlock(&samples_lock);
    /* Muted: taken from the ring as ever, so the APU's pacing on the pulls
     * is the same, and silence played in its place. */
    if (atomic_load_explicit(&g_muted, memory_order_relaxed))
        memset(out, 0, want * sizeof sa_ring[0]);
}

/* RECOMP_APU_FAKE_SINK=1 (test only): no audio device -- a thread pulls
 * SA_BUF_FRAMES from the ring every SA_BUF_FRAMES/48000 s and throws them
 * away, the way the device would. RECOMP_APU_SINK_RAW=<path> keeps what it
 * pulled (raw s16 stereo 48 kHz). */
static pthread_t sa_fake_thread;
static _Atomic int fake_running;
static void *sa_fake_sink(void *arg)
{
    static int16_t scratch[SA_BUF_FRAMES][SA_CHANNELS];
    struct timespec next;
    const long period_ns = (long)((uint64_t)SA_BUF_FRAMES * 1000000000ull / SA_RATE);
    FILE *raw = NULL;
    { const char *p = sw_text(SW_RECOMP_APU_SINK_RAW);
      if (p) raw = fopen(p, "wb"); }
    (void)arg;
    next = host_clock_time();
    while (atomic_load(&fake_running)) {
        next.tv_nsec += period_ns;
        while (next.tv_nsec >= 1000000000L) { next.tv_nsec -= 1000000000L; next.tv_sec++; }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
        sa_pull(scratch, SA_BUF_FRAMES);
        if (raw) fwrite(scratch, sizeof scratch, 1, raw);
    }
    if (raw) fclose(raw);
    return NULL;
}

int sa_start_fake_sink(void)
{
    atomic_store(&fake_running, 1);
    if (!pthread_create(&sa_fake_thread, NULL, sa_fake_sink, NULL)) return 1;
    atomic_store(&fake_running, 0);
    return 0;
}

void sa_stop_fake_sink(void)
{
    if (atomic_exchange(&fake_running, 0)) pthread_join(sa_fake_thread, NULL);
}

void sa_reset(void)
{
    since_pull = 0;
    started = 0;
    atomic_store(&sa_period, SA_BUF_FRAMES);
    atomic_store(&sa_error, 0);
    atomic_store(&g_pull_us, 0);
    atomic_store(&g_last_pull_ms, 0);
    atomic_store(&sa_wr, 0);
    atomic_store(&sa_rd, 0);
}

void sa_set_active(int on) { sa_active = on; }

int xa2_is_active(void) { return sa_active; }

uint32_t sa_underrun_count(void) { return atomic_load(&sa_underruns); }

int xa2_get_buffer_size(void) { return atomic_load(&sa_period); }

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
    return (int)host_clock_delta(host_clock_ms(), t);
}

int xa2_submit_samples(const int16_t *samples, int num_samples)
{
    uint32_t wr, rd, capacity;
    int i;

    if (!sa_active || num_samples <= 0 || num_samples > SA_RING_FRAMES) return 0;
    uint32_t target = (uint32_t)xa2_target_frames();
    uint32_t period = (uint32_t)xa2_get_buffer_size();
    pthread_mutex_lock(&samples_lock);
    /* Allow callback jitter, but after two missed periods keep only
     * the latest target's worth. Never overwrite a concurrent pull. */
    if (since_pull <= 3 * period) since_pull += (uint32_t)num_samples;
    capacity = since_pull > 3 * period ? target : target + period + ENCODE_FRAMES;
    if (capacity > SA_RING_FRAMES) capacity = SA_RING_FRAMES;
    wr = atomic_load_explicit(&sa_wr, memory_order_relaxed);
    rd = atomic_load_explicit(&sa_rd, memory_order_acquire);
    if (wr - rd + (uint32_t)num_samples > capacity) {
        uint32_t drop = wr - rd + (uint32_t)num_samples - capacity;
        atomic_store_explicit(&sa_rd, rd + drop, memory_order_release);
        atomic_fetch_add_explicit(&g_drops, drop, memory_order_relaxed);
    }
    for (i = 0; i < num_samples; i++)
        memcpy(sa_ring[(wr + (uint32_t)i) & (SA_RING_FRAMES - 1)],
               &samples[i * SA_CHANNELS], sizeof sa_ring[0]);
    atomic_store_explicit(&sa_wr, wr + (uint32_t)num_samples, memory_order_release);
    pthread_mutex_unlock(&samples_lock);

    /* Log on the producer only, at most once a second. */
    static uint64_t last_report;
    static uint32_t last_short, stops;
    static int stopped;
    uint64_t now_us = host_clock_us();
    int since = xa2_ms_since_pull();
    int stalled = since > 3 * xa2_get_buffer_size() / 48 + 10;
    if (!atomic_load(&g_last_pull_ms)) stalled = 0;
    if (stalled && !stopped) stops++;
    if (stalled != stopped) {
        stopped = stalled;
        atomic_store(&sa_error, 0);
    }
    static uint32_t last_stops;
    static int last_state;
    uint32_t shorts = sa_underrun_count();
    if ((shorts != last_short || stops != last_stops || stopped != last_state) &&
        host_clock_delta(now_us, last_report) >= 1000000) {
        recomp_log(RL_INFO, APU, " output totals: %u short pulls (%u at startup), "
                   "%u missing frames, %u stops, pulls %s\n", shorts,
                   atomic_load(&startup_short), atomic_load(&missing_frames),
                   stops, stopped ? "stopped" : "running");
        last_short = shorts;
        last_stops = stops;
        last_state = stopped;
        last_report = now_us;
    }
    /* RECOMP_APU_STATS=1: how the ring is doing, once a second. */
    { static struct report_window window = REPORT_WINDOW(1000, REPORT_DELAY);
      static uint32_t lu, ld;
      if (sw_given(SW_RECOMP_APU_STATS)) {
          long long now = recomp_report_tick(), last_ms = window.last;
          if (!now) now = (long long)host_clock_ms();
          if (recomp_report_due(&window, now)) {
              uint32_t u = atomic_load(&sa_underruns), dr = atomic_load(&g_drops);
              recomp_report_i(RC_FIELDS(ring, RC(frames, wr - rd), RC(underruns, u - lu),
                                        RC(dropped, dr - ld)), APU, " ring %u/%u frames (%.0f ms), "
                      "%u underruns/s, %u frames dropped/s\n",
                      wr - rd, capacity,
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
    return 1;
}
