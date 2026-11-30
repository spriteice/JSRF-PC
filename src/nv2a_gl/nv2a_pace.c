/* The frame pacing: the flip log, the pace to the display or the clock, and
 * the frames the caches idle in. Moved from nv2a_gl.c as it was. */

#include "nv2a_gl_units.h"

/* Copy what GL drew into the title's own surface, so the rest of the runtime
 * -- the framebuffer dump, the presentation window -- sees a finished frame
 * without knowing a GPU was involved. */
/* Monotonic seconds, as a double. */
double mono_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

void nv2a_pace_fliplog(const char *why)
{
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
      if ((long)S.flips < after) { prev_draws = S.draws; return; } }
    if (budget <= 0) { prev_draws = S.draws; return; }
    budget--;
    recomp_log("  [FLIP] %-14s flip=%u surface=%08X %ux%u  draws=%u  fbo=%u\n",
            why, S.flips, S.color_offset, S.clip_w, S.clip_h, S.draws - prev_draws, (unsigned)nv2a_gl_cur_rt);
    prev_draws = S.draws;
}

struct Nv2aPaceStats g_pace_st;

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
double g_pace_margin = -1.0, g_pace_margin_min;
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
                /* In step with the display, when the presenter has measured
                 * one that runs at the game's rate or a whole multiple of it
                 * (pres_lock): its period, and each frame handed over half a
                 * refresh before the one that will show it -- as far as can
                 * be from either, so that each is shown exactly once. Eased
                 * towards, a fifth of the way each frame. */
                double ref = 0.0, refresh = 0.0, at = 0.5, lp = pres_lock(period, &ref, &refresh);
#if defined(NV2A_DISPLAY_CLOCK)
                /* Or, on Linux, the display's refreshes as the kernel
                 * counts them, each frame handed over early in one
                 * (nv2a_display_clock.c). */
                if (lp <= 0.0 && (lp = nv2a_dclock_lock(period, now, &ref, &refresh, &at)) > 0.0)
                    by_display = 1;
#endif
                if (lp > 0.0) {
                    deadline += lp;
                    if (ref > 0.0 && now - ref < 0.25) {
                        /* How far past the point in the refresh it aims at,
                         * from half a refresh before it to half after. */
                        double ph = fmod(deadline - ref - at * refresh, refresh);
                        if (ph < 0.0) ph += refresh;
                        if (ph >= 0.5 * refresh) ph -= refresh;
                        deadline -= ph * 0.2;
                    }
                } else {
                    deadline += period;
                }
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
                if (by_display && g_is_gl) glFlush();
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
                      nv2a_gl_ht.hitches++;
                      if (nv2a_gl_ht.logged < 200 || nv2a_gl_ht.hitches % 50 == 0) {
                          double pso = G->pipeline_ms ? G->pipeline_ms() - nv2a_gl_hf.pso_ms0 : 0.0;
                          double other = ms - 1000.0 * (nv2a_gl_hf.compile_s + nv2a_gl_hf.tex_s + nv2a_gl_hf.idle_s) - pso;
                          char pl[96] = "";
                          if (G->pipeline_ms) snprintf(pl, sizeof pl, ", pipelines %.1f ms", pso);
                          if (nv2a_gl_hf.idle_s > 0.0)
                              snprintf(pl + strlen(pl), sizeof pl - strlen(pl), ", %.1f ms building ahead",
                                       1000.0 * nv2a_gl_hf.idle_s);
                          nv2a_gl_ht.logged++;
                          recomp_log("[HITCH] frame %u: %.1f ms flip to flip, %u draws | "
                                  "%u programs built in %.1f ms (worst %.1f)%s | %u textures new, "
                                  "%.1f ms in textures | %.1f ms the rest | %u of the new textures "
                                  "DXT, as they are\n",
                                  S.frames, ms, S.draws - nv2a_gl_hf.draws0, nv2a_gl_hf.compiles,
                                  1000.0 * nv2a_gl_hf.compile_s, 1000.0 * nv2a_gl_hf.compile_worst, pl,
                                  nv2a_gl_hf.tex_new, 1000.0 * nv2a_gl_hf.tex_s, other < 0.0 ? 0.0 : other,
                                  nv2a_gl_hf.tex_dxt);
                      }
                  }
              }
              g_pace_st.last = t;
              memset(&nv2a_gl_hf, 0, sizeof nv2a_gl_hf);
              nv2a_gl_hf.draws0 = S.draws;
              if (G->pipeline_ms) nv2a_gl_hf.pso_ms0 = G->pipeline_ms(); }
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
    static uint32_t last_draws;
    static int more = 1;
    uint32_t nd = S.draws - last_draws;
    last_draws = S.draws;
    if (!more || !G || !G->cache_idle) return;
    if (nd < 150) {
        double t0 = mono_now();
        int held = xbox_guest_lock_drop ? xbox_guest_lock_drop() : 0;
        more = G->cache_idle(6.0) > 0;
        if (held && xbox_guest_lock_retake) xbox_guest_lock_retake(held);
        nv2a_gl_hf.idle_s += mono_now() - t0;
    }
}
