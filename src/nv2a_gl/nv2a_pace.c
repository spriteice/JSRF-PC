/* The frame pacing: the flip log, the pace to the display or the clock, and
 * the frames the caches idle in. Moved from nv2a_gl.c as it was. */

#include "nv2a_pace.h"
#include "nv2a_backend.h"
#include "nv2a_display_clock.h"
#include "nv2a_gl_internal.h"
#include "nv2a_gl_platform.h"
#include "nv2a_pace_lock.h"
#include "nv2a_present.h"
#include "nv2a_regs.h"
#include "nv2a_surface.h"

struct Nv2aHitchFrame {
    unsigned compiles, tex_new, tex_dxt;           /* tex_dxt: DXT as they are */
    double   compile_s, compile_worst, tex_s;
    double   idle_s;                            /* building ahead for the shader cache */
    double   pso_ms0;                           /* the backend's pipeline time at the frame's start */
    uint32_t draws0;
};                                         /* this frame */

static struct Nv2aHitchFrame s_frame;
static struct Nv2aHitchTotals s_totals;

/* Monotonic seconds, as a double. */
double mono_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

void nv2a_pace_fliplog(const char *why)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    const struct Nv2aSurfaces *targets = nv2a_surfaces();
    static int budget = -1;
    static uint32_t prev_draws;
    if (budget < 0) {
        const char *e = sw_text(SW_RECOMP_GL_FLIPLOG);
        budget = e ? atoi(e) : 0;
    }
    /* RECOMP_GL_FLIPLOG_AFTER=<flips>: start counting the budget only once
     * this many presents have gone by -- the title scene is fifteen
     * thousand presents into a run. */
    { const char *a = sw_text(SW_RECOMP_GL_FLIPLOG_AFTER);
      const long after = a ? atol(a) : 0;
      if ((long)regs->flips < after) { prev_draws = regs->draws; return; } }
    if (budget <= 0) { prev_draws = regs->draws; return; }
    budget--;
    recomp_log_i(RL_INFO, FLIP, " %-14s flip=%u surface=%08X %ux%u  draws=%u  fbo=%u\n",
            why, regs->flips, regs->color_offset, regs->clip_w, regs->clip_h, regs->draws - prev_draws, (unsigned)targets->rt);
    prev_draws = regs->draws;
}

static struct Nv2aPaceStats g_pace_st;

/* Sleep for ts -- on Windows, for about as long as that.
 *
 * nanosleep there is winpthreads': it waits whole milliseconds, and after each
 * wait asks GetTickCount64, which moves in 15.6 ms steps, whether the time is
 * up. Measured on Windows 11 with the timer at 1 ms, the 1 ms slices below took
 * 2-3 ms on average and up to 17.5, where Linux takes 1.06: seven waits in ten
 * ended over half a millisecond past the frame's deadline, and the title's
 * vblank handler, which waits for this thread between slices, held the guest
 * lock up to a third of the time. A high-resolution waitable timer (Windows 10
 * 1803 on) wakes within a fraction of a millisecond; before that, a plain one
 * still does without the rounding. */
#if defined(_WIN32)
static void pace_sleep(const struct timespec *ts)
{
    static HANDLE timer;
    LARGE_INTEGER due;
    if (!timer)
        timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                       TIMER_ALL_ACCESS);
    if (!timer) timer = CreateWaitableTimerExW(NULL, NULL, 0, TIMER_ALL_ACCESS);
    due.QuadPart = -((LONGLONG)ts->tv_sec * 10000000 + ts->tv_nsec / 100);  /* relative */
    if (timer && SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE))
        WaitForSingleObject(timer, INFINITE);
    else
        nanosleep(ts, NULL);
}
#else
#define pace_sleep(ts) nanosleep((ts), NULL)
#endif

/* How much of the wait before a frame is spun rather than slept: the part a
 * sleep cannot be trusted to deliver.
 *
 * It was 1.2 ms everywhere, and on the Ally X that spin -- the clock, read in
 * a loop (linux-vdso.so.1) -- was 14 to 37% of the GPU thread's samples, about
 * 7% of a core, every frame. Linux's sleeps barely needed it: in nine Desktop
 * Mode runs they let one frame in 130,000 go late, by 0.5 ms, and under
 * gamescope a few a run, by up to 3 ms. So on Linux each sleep goes to an
 * absolute time, which the slices before it cannot push later, and the spin
 * starts at 0.3 ms. A sleep that ends within a quarter of the spin's start
 * widens it at once, to what that sleep overran by and 0.2 ms more (1.2 ms at
 * most); it narrows back by 2 us a frame. RECOMP_PACE_SPIN_US=<us> fixes it
 * instead. Windows keeps 1.2 ms. */
#if defined(__linux__)
#include <errno.h>
static double g_pace_margin = -1.0, g_pace_margin_min;
static int    g_pace_margin_fixed;

static double pace_margin(void)
{
    if (g_pace_margin < 0.0) {
        const char *v = sw_text(SW_RECOMP_PACE_SPIN_US);
        g_pace_margin_fixed = v != NULL;
        g_pace_margin_min = v ? atof(v) * 1e-6 : 0.0003;
        if (g_pace_margin_min < 0.0) g_pace_margin_min = 0.0;
        if (g_pace_margin_min > 0.005) g_pace_margin_min = 0.005;
        g_pace_margin = g_pace_margin_min;
        g_pace_st.margin_max = g_pace_margin;
    }
    return g_pace_margin;
}

/* The last sleep before the spin ended `over` past the spin's start. */
static void pace_margin_learn(double over)
{
    if (over > g_pace_st.ran_over_max) g_pace_st.ran_over_max = over;
    if (g_pace_margin_fixed) return;
    if (over > g_pace_margin * 0.75) {
        g_pace_margin = over + 0.0002 < 0.0012 ? over + 0.0002 : 0.0012;
        g_pace_st.widened++;
        if (g_pace_margin > g_pace_st.margin_max) g_pace_st.margin_max = g_pace_margin;
    } else if (g_pace_margin > g_pace_margin_min) {
        g_pace_margin -= 0.000002;
        if (g_pace_margin < g_pace_margin_min) g_pace_margin = g_pace_margin_min;
    }
}

static void pace_sleep_until(double until)
{
    struct timespec ts;
    ts.tv_sec = (time_t)until;
    ts.tv_nsec = (long)((until - (double)ts.tv_sec) * 1e9);
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR) { }
}
#endif

void frame_pace(void)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    const Nv2aGfx *gfx = nv2a_gl_device();
        const char *v = sw_text(SW_RECOMP_FPS);
        const double fps = v ? atof(v) : 60.0;
        const double period = (fps > 0.0) ? 1.0 / fps : 0.0;
        static double deadline;
        double now;
#if defined(NV2A_DISPLAY_CLOCK)
        int by_display = 0;
#endif
        /*
         * From the first frame, the boot sequence included. The title times
         * its opening cards in frames (about 360 a logo, and at least 420
         * for the disclaimer), so they last as long as on the console only
         * at its 60 a second. The wait gives the guest lock up (below), so
         * the title's other threads run on through it.
         */
        if (period > 0.0) {
            /*
             * Pace against a deadline that advances by exactly one period,
             * not against "one period from whenever the last sleep happened
             * to end".
             *
             * nanosleep only promises to sleep at least as long as asked, and
             * on this hardware it routinely overshoots by two or three
             * milliseconds. Restarting the clock afterwards folds every
             * overshoot into the next frame's budget, so a 16.7 ms period
             * became a 19.5 ms one and a 60 fps cap delivered 51. Advancing a
             * fixed deadline instead makes an overshoot cost only itself: the
             * next frame simply sleeps less.
             *
             * The last millisecond is spun rather than slept, because that is
             * the part the sleep cannot deliver accurately, and a millisecond
             * of one core is a cheaper way to hold 60 fps than missing it.
             * (On Linux, less of it: see pace_margin.)
             */
            now = mono_now();
            if (deadline == 0.0 || deadline < now - 1.0) deadline = now;
#if defined(NV2A_SDL_PRESENTER)
            {
                /* In step with the display, when the presenter or, on Linux,
                 * the kernel's count of its refreshes has measured one
                 * (nv2a_pace_lock.h). */
                double ref = 0.0, refresh = 0.0, lp = pres_lock(period, &ref, &refresh);
#if defined(NV2A_DISPLAY_CLOCK)
                by_display = nv2a_pace_lock_to_display(&deadline, period, now, lp, ref, refresh);
#else
                nv2a_pace_lock_to_display(&deadline, period, now, lp, ref, refresh);
#endif
            }
#else
            deadline += period;
#endif
            g_pace_st.frames++;
            if (now > deadline) {
                double l = (now - deadline) * 1000.0;
                g_pace_st.late++;
                if (l > g_pace_st.late_max) g_pace_st.late_max = l;
            }
            if (now > deadline + period * 4.0) {
                g_pace_st.restarts++;
                /* Genuinely behind -- the emulation could not keep up. Start
                 * again from here rather than sprinting to catch up on frames
                 * whose moment has passed. */
                deadline = now + period;
            } else if (now < deadline) {
#if defined(NV2A_DISPLAY_CLOCK)
                /* In step with the display, the frame is to be finished
                 * early in the refresh it is handed over in: its commands go
                 * to the card now, to be drawn while this waits, and not
                 * only with the swap after it. */
                if (by_display && nv2a_gl_is_opengl()) glFlush();
#endif
                int held = xbox_guest_lock_drop ? xbox_guest_lock_drop() : 0;
#if defined(PACE_ABSOLUTE)
                double spin = deadline - pace_margin();
                int slept = 0;
#else
                double spin = deadline - 0.0012;
#endif
                if (now < spin) {
#if defined(PACE_ABSOLUTE)
                    /* To an absolute time, the guest lock given up as below. */
                    pace_sleep_until(spin);
                    slept = 1;
                    now = mono_now();
#else
                    struct timespec ts;
                    double wait = spin - now;
                    ts.tv_sec = (time_t)wait;
                    ts.tv_nsec = (long)((wait - (double)ts.tv_sec) * 1e9);
                    /* Wait the way the console waits: with the rest of the
                     * guest still running. This is guest code holding the lock
                     * that serialises guest threads, so sleeping here without
                     * giving it up stops the loader and the sound thread too. */
                    pace_sleep(&ts);
#endif
                }
#if defined(PACE_ABSOLUTE)
                if (slept) pace_margin_learn(now - spin);
#endif
                while ((now = mono_now()) < deadline) { }
                /* A sleep that overran the deadline lets the frame go late;
                 * counted from half a millisecond. */
                if (now - deadline > 0.0005) {
                    g_pace_st.overslept++;
                    if (now - deadline > g_pace_st.overslept_max) g_pace_st.overslept_max = now - deadline;
                }
                if (held && xbox_guest_lock_retake) xbox_guest_lock_retake(held);
            }
            { double t = mono_now();
#if defined(NV2A_DISPLAY_CLOCK)
              nv2a_dclock_handed_over(t);
#endif
              if (g_pace_st.last > 0.0) {
                  double ms = (t - g_pace_st.last) * 1000.0;
                  g_pace_st.iv[ms < 14.0 ? 0 : ms < 19.5 ? 1 : ms < 30.0 ? 2 : ms < 45.0 ? 3 : 4]++;
                  if (ms >= period * 1500.0) {
                      s_totals.hitches++;
                      if (s_totals.logged < 200 || s_totals.hitches % 50 == 0) {
                          double pso = gfx->pipeline_ms ? gfx->pipeline_ms() - s_frame.pso_ms0 : 0.0;
                          double other = ms - 1000.0 * (s_frame.compile_s + s_frame.tex_s + s_frame.idle_s) - pso;
                          char pl[96] = "";
                          if (gfx->pipeline_ms) snprintf(pl, sizeof pl, ", pipelines %.1f ms", pso);
                          if (s_frame.idle_s > 0.0)
                              snprintf(pl + strlen(pl), sizeof pl - strlen(pl), ", %.1f ms building ahead",
                                       1000.0 * s_frame.idle_s);
                          s_totals.logged++;
                          recomp_log(RL_INFO, HITCH, " frame %u: %.1f ms flip to flip, %u draws | "
                                  "%u programs built in %.1f ms (worst %.1f)%s | %u textures new, "
                                  "%.1f ms in textures | %.1f ms the rest | %u of the new textures "
                                  "DXT, as they are\n",
                                  regs->frames, ms, regs->draws - s_frame.draws0, s_frame.compiles,
                                  1000.0 * s_frame.compile_s, 1000.0 * s_frame.compile_worst, pl,
                                  s_frame.tex_new, 1000.0 * s_frame.tex_s, other < 0.0 ? 0.0 : other,
                                  s_frame.tex_dxt);
                      }
                  }
              }
              g_pace_st.last = t;
              memset(&s_frame, 0, sizeof s_frame);
              s_frame.draws0 = regs->draws;
              if (gfx->pipeline_ms) s_frame.pso_ms0 = gfx->pipeline_ms(); }
        }
}

/* A frame with little in it -- a logo, a loading screen, a menu -- is where
 * the shader cache builds what earlier runs needed (cache_idle), a few
 * milliseconds at a time, so that the game finds it built. It is done in the
 * frame's slack, before frame_pace waits out the rest of the period, and with
 * the guest lock given up as frame_pace gives it up, so that a loader running
 * behind a loading screen carries on meanwhile. */
void cache_idle_frame(void)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    const Nv2aGfx *gfx = nv2a_gl_device();
    static uint32_t last_draws;
    static int more = 1;
    uint32_t nd = regs->draws - last_draws;
    last_draws = regs->draws;
    if (!more || !gfx || !gfx->cache_idle) return;
    if (nd < 150) {
        double t0 = mono_now();
        int held = xbox_guest_lock_drop ? xbox_guest_lock_drop() : 0;
        more = gfx->cache_idle(6.0) > 0;
        if (held && xbox_guest_lock_retake) xbox_guest_lock_retake(held);
        s_frame.idle_s += mono_now() - t0;
    }
}

const struct Nv2aPaceStats *pace_stats(void) { return &g_pace_st; }
#if defined(__linux__)
double pace_spin_margin(void) { return g_pace_margin; }
#endif
const struct Nv2aHitchTotals *pace_totals(void) { return &s_totals; }

void pace_note_compile(double seconds)
{
    s_frame.compiles++;
    s_frame.compile_s += seconds;
    if (seconds > s_frame.compile_worst) s_frame.compile_worst = seconds;
    s_totals.compiles++;
    s_totals.compile_s += seconds;
    if (seconds > s_totals.compile_worst) s_totals.compile_worst = seconds;
}

void pace_note_texture(double seconds, int dxt)
{
    s_frame.tex_s += seconds;
    if (dxt) s_frame.tex_dxt++;
    s_frame.tex_new++;
}
