#ifndef NV2A_PROF_H
#define NV2A_PROF_H

#include "platform/switches.h"

/* ── where a frame's CPU time goes ────────────────────────────────────────
 *
 * RECOMP_GL_PROFILE=1 prints a breakdown once a second. Every guess about why
 * a backend is slow is worth less than one measurement, and the candidates
 * here -- per-draw constant uploads, per-draw vertex buffer orphaning, the
 * texture cache's content hash, the conversion of vertices from the console's
 * formats -- all look identical from the frame rate alone.
 *
 * CLOCK_MONOTONIC around GL calls measures what the driver does on this
 * thread, which is much of the cost: an OpenGL draw call is a substantial
 * piece of CPU work before it is anything else.
 */
/* Where a draw's time goes, step by step, in the order do_draw_body takes
 * them. Only every DRAW_STEP_EVERY-th draw reads the clock at each step's
 * end, so the others pay nothing for it and the per-draw figures stay
 * comparable with a profile that has no steps. A draw that returns early
 * leaves the rest of its time with the step it was in. */
enum { STEP_SETUP, STEP_VERTS, STEP_UNIF, STEP_TEX, STEP_STATE, STEP_PROBES,
       STEP_DRAW, STEP_AFTER, DRAW_STEPS };
#define DRAW_STEP_EVERY 16
/* The pushbuffer walk outside the draws, by kind of method (pb_kind): one
 * call of each kind in PB_KIND_EVERY timed. */
enum { PBK_INLINE, PBK_ATTR, PBK_INDEX, PBK_CONST, PBK_MATRIX, PBK_ARRAYS,
       PBK_BEGIN, PBK_PROG, PBK_TEX, PBK_SURFACE, PBK_FLIP, PBK_OTHER, PB_KINDS };
#define PB_KIND_EVERY 61

typedef struct {
    double tex, verts, vbo, unif, draw, state;
    double whole_draw;      /* all of do_draw, the above included */
    double step[DRAW_STEPS];            /* the timed draws, by step */
    unsigned n_step;                    /* ... and how many there were */
    double present, pace;   /* at the flip: showing the frame, waiting for its time */
    unsigned n_draws, n_const_upload, n_prog_switch, n_tex_upload, n_tex_lookup;
    unsigned long vbo_bytes, unif_vec4;
    unsigned tex_held;                  /* textures the cache holds, now */
    unsigned long long tex_held_bytes;  /* ... and their size, as handed over */
    unsigned n_tex_rewritten;           /* dropped by tcache_verify: rewritten in place */
    unsigned long long tex_verified;    /* source bytes tcache_verify compared */
    double pbk_t[PB_KINDS];             /* the methods, by kind, net of draws and presents */
    unsigned long pbk_words[PB_KINDS];  /* ... and how many of each */
    double pbk_clock;                   /* the clock reads timing them took */
} GlProfile;
double prof_now(void);
void nv2a_prof_report(void);
void card_mark(void);

GlProfile *nv2a_profile(void);
int prof_on(void);
void prof_enable(int on);
void prof_set_probe_time(double now);
double prof_probe_time(void);

#define PROF_ON() prof_on()
#define PROF_T0() double _t0 = PROF_ON() ? prof_now() : 0.0
#define PROF_ADD(field) do { if (PROF_ON()) nv2a_profile()->field += prof_now() - _t0; } while (0)

#endif /* NV2A_PROF_H */
