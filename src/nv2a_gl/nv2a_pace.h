#ifndef NV2A_PACE_H
#define NV2A_PACE_H

#include <stdint.h>

/*
 * Hitches.
 *
 * A player who reports "micro-stuttering" is describing frames that took two
 * or three times the period, every now and then -- which the averages in the
 * pacing report (and RECOMP_GL_PROFILE's per-second shares) cannot show. So
 * the renderer notes, per frame, the work that comes in lumps: programs built
 * (a GLSL compile and link is milliseconds each, and a
 * new effect or object brings several at once), and textures decoded and
 * uploaded. A frame half again the period or longer is written to the log
 * with those, and with what is left over -- the game itself, its loading and
 * its sound, which the renderer does not see. The first two hundred are
 * written, then one in fifty.
 */
struct Nv2aHitchTotals {
    unsigned long long hitches, logged, compiles;
    double   compile_s, compile_worst;
};                                         /* the whole run */

double mono_now(void);

/* RECOMP_GL_FLIPLOG=<n>: what each present is actually for.
 *
 * nv2a_present() runs at the end of a render pass, not at the end of a
 * displayed frame -- a title that builds shadows, reflections and a UI layer
 * into separate targets ends several passes per frame, and each one looked
 * like a flip. That is why capping the frame rate stretched this title's
 * boot by six times: the cap was counting passes. This says which is which. */
void nv2a_pace_fliplog(const char *why);

/*
 * Frame pacing.
 *
 * The console's frame loop is bounded by the display: a title swaps and
 * waits. Nothing here made it wait, so the guest was presenting sixteen
 * hundred times a second -- twenty-seven times faster than it was written
 * to run. Everything paced by real time loses that race: streaming, the
 * loader, the music, and any thread that sleeps for a fixed number of
 * milliseconds expecting the world to have moved on. Some runs sat on the
 * loading screen forever with seven shaders compiled while the frame loop
 * spun; the loader was not stuck, it was outnumbered.
 *
 * RECOMP_FPS sets the rate; 0 removes the limit, which is what the
 * diagnostic runs want when they are trying to reach a late phase of a
 * title quickly.
 */
/* How the pacing went, for the report: frames that reached the flip after
 * their moment, and the time from one released frame to the next. */
struct Nv2aPaceStats {
    uint64_t frames, late, restarts, iv[5], overslept, widened;
    double   late_max, last, overslept_max, ran_over_max, margin_max;
};

#if defined(__linux__)
#define PACE_ABSOLUTE 1
#endif

void frame_pace(void);
void cache_idle_frame(void);

const struct Nv2aPaceStats *pace_stats(void);
#if defined(__linux__)
double pace_spin_margin(void);
#endif
void pace_note_compile(double seconds);
void pace_note_texture(double seconds, int dxt);
const struct Nv2aHitchTotals *pace_totals(void);

#endif /* NV2A_PACE_H */
