/* apu_pacing's test: the APU's frame thread, src/apu/apu_pacing.c, linked
 * whole, and the output's ring with its fake sink, src/apu/apu_ring.c (a
 * thread that pulls 512 frames every 10.7 ms, as the device does).
 *
 * mcpx_apu_frame_thread runs as the engine runs it, with the APU's counter
 * on and its front end free-running, so that every turn of its loop is
 * throttle and then se_frame. The work is left out: what se_frame calls,
 * and the rest of the APU apu_pacing.c calls, are this file's (below). Two
 * of them stand where the work was and do what the test needs:
 * mcpx_apu_update_dsp_preference, the first call of se_frame, so just after
 * throttle let the frame go, notes when it ran; and mcpx_apu_monitor_frame
 * sends the encode processor's 256 samples to the ring every eighth frame,
 * as the real one does. The waits throttle asks for (qemu_cond_timedwait,
 * a few milliseconds at a time) reach win32_compat.c's
 * SleepConditionVariableCS, which run.py's link wraps (--wrap): the wrapper
 * notes what was asked and how long it took, then waits as ever.
 *
 * With the argument "wall", there is no ring and no device, as with XAudio2
 * (xa2_ring_level is -1), and throttle paces by the wall clock. With "mute",
 * the ring and the device muted from the start (xa2_set_mute, as Audio >
 * Mute): the device is given silence, and takes from the ring as ever, so
 * the pacing is the ring's (run.py reads what it was given, from
 * RECOMP_APU_SINK_RAW). The samples sent are never silence. With "hold",
 * the ring as ever, and another thread taking the APU's lock for HOLD_US
 * once a second, as a game thread's long register write would (the APU's
 * register handlers take d->lock): a block inside the pacing, which run.py's
 * checks must fail.
 * DirectSound waits for the next voice processor frame each time it
 * restarts a sound, so what matters is how long, from any moment, until the
 * next frame: the mean of that is the sum of the squared gaps over twice
 * their sum.
 *
 * A stall of the machine is not the pacing's, and is counted apart. The
 * machine stalled when the frame thread lost STALL_US in which it neither
 * ran nor had asked to wait, or when a wait of throttle's ended with the
 * device's pull that much overdue (the wrapper notes what throttle asks for
 * and how long since the pull; the fake sink is a thread of its own). A
 * container does it for 44 to 90 ms about one run in six, and one such gap
 * alone took the mean wait past its limit, or the wall clock's rate under
 * its own, as it gives up the time it lost on purpose (known bug 22). That
 * gap, and SETTLE_US after it while the ring fills again, are set aside; the
 * pacing is measured on the rest. A gap throttle waited or spun through with
 * the device on time is the pacing's, however long. A wait whose lock
 * another thread held is lost time this thread didn't ask for too, so it is
 * set aside alike: run.py allows one stall a run, as bug 22's failing runs
 * had, and the "hold" case shows that a lock held once a second is caught.
 * For each gap set aside, the time throttle waited is printed beside what it
 * asked: the record a filter on the wait itself would need before it could
 * replace this one. */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "apu/apu_state.h"
#include "apu/apu_mixer.h"
#include "apu/apu_output.h"
#include "apu/apu_pacing.h"
#include "apu/apu_xaudio2.h"
#include "apu/apu_ring.h"

#define SECONDS     3
#define WARM_US     500000      /* the ring fills at once at the start */
#define MAX_FRAMES  (SECONDS * 2000)
#define STALL_US    20000       /* lost to the machine, not asked for */
#define SETTLE_US   100000      /* set aside after a stall */
#define PULL_MS     (SA_BUF_FRAMES * 1000 / SA_RATE)    /* the device's, whole ms */
#define SENT        1000        /* every sample sent: not silence */
#define HOLD_US     30000       /* "hold": the lock held this long */
#define HOLD_EVERY_S 1          /* once in this many seconds */
#define SAID_MAX    8           /* gaps set aside printed, at most */

static int64_t now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

/* This thread's time on a CPU. */
static int64_t ran_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static int by_value(const void *a, const void *b)
{
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return (x > y) - (x < y);
}

/* "hold": the APU's lock taken for HOLD_US once every HOLD_EVERY_S, while
 * the test runs. */
static void *holder(void *arg)
{
    MCPXAPUState *d = arg;
    const struct timespec every = { HOLD_EVERY_S, 0 }, held = { 0, HOLD_US * 1000L };
    for (;;) {
        nanosleep(&every, NULL);
        qemu_mutex_lock(&d->lock);
        nanosleep(&held, NULL);
        qemu_mutex_unlock(&d->lock);
    }
    return NULL;
}

/* What the frame thread notes of each frame, for main to measure once it
 * has ended: when throttle let it go, what throttle had asked to wait and
 * had waited until then, the thread's time on a CPU, the longest the device
 * had gone without a pull when a wait ended, and the device's underruns. */
static int64_t g_asked_us, g_waited_us;
static int g_pull_overdue_ms;
static int64_t at[MAX_FRAMES], asked[MAX_FRAMES], waited[MAX_FRAMES], ran[MAX_FRAMES];
static int overdue[MAX_FRAMES];
static uint32_t under[MAX_FRAMES];
static int n, first = -1;
static int64_t t0;
static int16_t eight[8 * NUM_SAMPLES_PER_FRAME * 2];

/* throttle's waits: win32_compat.c's, wrapped by the link (run.py). */
BOOL __real_SleepConditionVariableCS(PCONDITION_VARIABLE cv, PCRITICAL_SECTION cs, DWORD ms);
BOOL __wrap_SleepConditionVariableCS(PCONDITION_VARIABLE cv, PCRITICAL_SECTION cs, DWORD ms);
BOOL __wrap_SleepConditionVariableCS(PCONDITION_VARIABLE cv, PCRITICAL_SECTION cs, DWORD ms)
{
    int64_t from;
    int since;
    BOOL r;
    if (ms == INFINITE) return __real_SleepConditionVariableCS(cv, cs, ms);
    from = now_us();
    r = __real_SleepConditionVariableCS(cv, cs, ms);
    g_asked_us += (int64_t)ms * 1000;
    g_waited_us += now_us() - from;
    since = xa2_ms_since_pull();
    if (since > g_pull_overdue_ms) g_pull_overdue_ms = since;
    return r;
}

/* The rest of the APU, as apu_pacing.c calls it: nothing, but for these
 * two. se_frame's first call, just after throttle: the frame is noted, and
 * the thread asked to end after SECONDS. */
void mcpx_apu_update_dsp_preference(MCPXAPUState *d)
{
    if (n < MAX_FRAMES) {
        at[n] = now_us();
        asked[n] = g_asked_us;
        waited[n] = g_waited_us;
        ran[n] = ran_us();
        overdue[n] = g_pull_overdue_ms;
        g_pull_overdue_ms = 0;
        under[n] = sa_underrun_count();
        if (first < 0 && at[n] - t0 >= WARM_US) first = n;
        n++;
    }
    if (n >= MAX_FRAMES || now_us() - t0 >= SECONDS * 1000000LL)
        qatomic_set(&d->exiting, true);
}

/* The encode processor's 256 samples to the ring every eighth frame, as the
 * real one does (src/apu/apu_output.c). */
void mcpx_apu_monitor_frame(MCPXAPUState *d, bool dsp_written)
{
    if (!dsp_written) abort(); /* This fixture runs continuously. */
    if ((d->ep_frame_div + 1) % 8 == 0)
        xa2_submit_samples(eight, 8 * NUM_SAMPLES_PER_FRAME);
}

struct McpxApuDebug g_dbg;
int apu_mixer_playing(void) { return 0; }
bool apu_test_tone_on(void) { return false; }
void mcpx_apu_vp_frame(MCPXAPUState *d, float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME])
{
    (void)d; (void)mixbins;
}
void mcpx_apu_vp_reset(MCPXAPUState *d) { (void)d; }
void mcpx_apu_dsp_frame(MCPXAPUState *d, float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME])
{
    (void)d; (void)mixbins;
}
void mcpx_apu_dsp_ack_tick(MCPXAPUState *d) { (void)d; }

/* Feed the production ring and deadline controller exact device clocks.
 * A half-second outage must neither build a backlog nor delay a frame. */
static int periods(void)
{
    static const int sizes[] = {480, 512, 1024, 2048};
    static int16_t out[2048][SA_CHANNELS];
    sa_set_active(1);
    for (unsigned k = 0; k < sizeof sizes / sizeof sizes[0]; k++) {
        int period = sizes[k];
        sa_reset();
        sa_set_period(period);
        if (xa2_get_buffer_size() != period) return 1;
        int target = xa2_target_frames();
        if (target < 2 * period) return 2;
        for (int j = 0; j < target; j += 256) xa2_submit_samples(eight, 256);
        uint32_t start = sa_underrun_count();
        int64_t due = 0, pull = 0;
        for (int i = 0; i < 4500; i++) {
            if (due >= pull) {
                if (due < 3000000 || due >= 4500000) {
                    if (due >= 4500000 && due < 4500000 + period * 125 / 2 && xa2_ring_level() != target)
                        return 3;
                    sa_pull(out, period);
                }
                pull += period * 125 / 2;
            }
            if (i % 8 == 7) xa2_submit_samples(eight, 256);
            int step = apu_frame_step();
            if (step < 1980 || step > 2020) return 4;
            due += step;
        }
        if (sa_underrun_count() != start) return 5;
    }
    return 0;
}

int main(int argc, char **argv)
{
    static MCPXAPUState state;
    static int64_t gap[MAX_FRAMES];
    MCPXAPUState *d = &state;
    int i, k = 0, stalls = 0, said = 0;
    uint32_t dry = 0;
    int64_t sum = 0, sq = 0, longest = 0, settled = 0;
    int wall = argc > 1 && !strcmp(argv[1], "wall");
    int mute = argc > 1 && !strcmp(argv[1], "mute");
    int hold = argc > 1 && !strcmp(argv[1], "hold");
    pthread_t holding, frames;

    for (i = 0; i < (int)(sizeof eight / sizeof eight[0]); i++) eight[i] = SENT;
    if (argc > 1 && !strcmp(argv[1], "periods")) return periods();
    xa2_set_mute(mute);
    if (xa2_muted() != mute) return 4;
    qemu_mutex_init(&d->lock);
    qemu_cond_init(&d->cond);
    qemu_cond_init(&d->idle_cond);
    /* The counter on (any mode but off) and the front end free-running: the
     * APU is running, so each turn of the loop is throttle, then se_frame. */
    d->regs[NV_PAPU_XGSLIM] = 2048;
    SET_MASK(d->regs[NV_PAPU_SECTL], NV_PAPU_SECTL_XCNTMODE, 1);
    SET_MASK(d->regs[NV_PAPU_FECTL], NV_PAPU_FECTL_FEMETHMODE,
             NV_PAPU_FECTL_FEMETHMODE_FREE_RUNNING);
    if (!wall) {
        sa_set_active(1);
        if (!sa_start_fake_sink()) return 2;
    }
    if (hold && pthread_create(&holding, NULL, holder, d) != 0) return 2;

    t0 = now_us();
    if (pthread_create(&frames, NULL, mcpx_apu_frame_thread, d) != 0) return 2;
    if (pthread_join(frames, NULL) != 0) return 2;
    if (!wall) sa_stop_fake_sink();
    if (first < 0 || n - first < 100) return 3;
    if (d->regs[NV_PAPU_XGSCNT] != (uint32_t)n * NUM_SAMPLES_PER_FRAME % 2048) return 5;

    for (i = 1; i < n; i++) {
        int64_t g = at[i] - at[i - 1];
        if (g - (asked[i] - asked[i - 1]) - (ran[i] - ran[i - 1]) >= STALL_US ||
            overdue[i] >= PULL_MS + STALL_US / 1000) {
            /* one stall, with any more before it has settled */
            if (i > first) {
                if (at[i - 1] >= settled) stalls++;
                if (g > longest) longest = g;
                if (said++ < SAID_MAX)
                    printf("set aside at %.2f s: a gap of %.1f ms, throttle asked %.1f ms and "
                           "waited %.1f ms, ran %.1f ms, the pull %d ms overdue\n",
                           (at[i] - t0) / 1e6, g / 1000.0, (asked[i] - asked[i - 1]) / 1000.0,
                           (waited[i] - waited[i - 1]) / 1000.0, (ran[i] - ran[i - 1]) / 1000.0,
                           overdue[i]);
            }
            settled = at[i] + SETTLE_US;
            continue;
        }
        if (i <= first || at[i - 1] < settled) continue;
        gap[k] = g;
        sum += g;
        sq += g * g;
        dry += under[i] - under[i - 1];
        k++;
    }
    printf("stalls of the machine set aside: %d, the longest %.1f ms; %.2f s measured\n",
           stalls, longest / 1000.0, sum / 1e6);
    if (k < 100) return 3;
    qsort(gap, (size_t)k, sizeof gap[0], by_value);
    printf("frames a second: %.0f\n", k * 1e6 / (double)sum);
    printf("wait for the next frame: %.2f ms on average\n", sq / (2.0 * sum) / 1000.0);
    printf("gaps: 99%% under %.2f ms, the longest %.2f ms\n",
           gap[k * 99 / 100] / 1000.0, gap[k - 1] / 1000.0);
    printf("device underruns after the first half second: %u\n", dry);
    return 0;
}
