/* Where a frame's CPU time goes (RECOMP_GL_PROFILE), and the graphics card's
 * own clock (the card's line). Moved from nv2a_gl.c as it was. */

#include "nv2a_prof.h"
#include "nv2a_gl_internal.h"
#include "nv2a_gl_platform.h"
#include "nv2a_regs.h"
#include "nv2a_vc.h"

static GlProfile nv2a_prof;
static int g_prof_on = -1;

double prof_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

/* The time at the last present, for the always-on probes in do_draw_body.
 * They report every few seconds, so a clock read once a pass does what one
 * read in every draw did, and the draws are spared it. */
static double g_probe_now;

GlProfile *nv2a_profile(void) { return &nv2a_prof; }
void prof_enable(int on) { g_prof_on = on; }
int prof_on(void)
{
    if (g_prof_on < 0) prof_enable(sw_given(SW_RECOMP_GL_PROFILE));
    return g_prof_on;
}

void prof_set_probe_time(double now) { g_probe_now = now; }
double prof_probe_time(void) { return g_probe_now; }

/* Time spent walking the pushbuffer, measured by the walker and reported here
 * so that it lands beside the GL numbers. See nv2a_pb_scan. */
static double g_pb_time;
static unsigned long g_pb_words;
static double g_pb_t0;
void nv2a_pb_time_begin(void);
void nv2a_pb_time_end(unsigned words);
void nv2a_pb_time_begin(void) { if (PROF_ON()) g_pb_t0 = prof_now(); }
void nv2a_pb_time_end(unsigned words)
{
    if (!PROF_ON()) return;
    g_pb_time += prof_now() - g_pb_t0;
    g_pb_words += words;
}
static void card_report(void);      /* the graphics card's own clock, below */

void nv2a_prof_report(void)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    static double last;
    static GlProfile prev;
    static uint64_t prev_tris_p;
    double now;
    if (!PROF_ON()) return;
    now = prof_now();
    if (last == 0.0) { last = now; prev = nv2a_prof; return; }
    if (now - last < 1.0) return;
    {
        double dt = now - last;
        GlProfile d;
        d.tex   = nv2a_prof.tex   - prev.tex;
        d.verts = nv2a_prof.verts - prev.verts;
        d.vbo   = nv2a_prof.vbo   - prev.vbo;
        d.unif  = nv2a_prof.unif  - prev.unif;
        d.draw  = nv2a_prof.draw  - prev.draw;
        d.state = nv2a_prof.state - prev.state;
        d.whole_draw = nv2a_prof.whole_draw - prev.whole_draw;
        d.present = nv2a_prof.present - prev.present;
        d.pace    = nv2a_prof.pace    - prev.pace;
        recomp_log(
            "[GLPROF] %.0f draws/s | tex %4.1f%%  verts %4.1f%%  vbo %4.1f%%  "
            "uniforms %4.1f%%  glDraw %4.1f%%  state %4.1f%%  (rest %4.1f%%)\n",
            (nv2a_prof.n_draws - prev.n_draws) / dt,
            100 * d.tex / dt, 100 * d.verts / dt, 100 * d.vbo / dt,
            100 * d.unif / dt, 100 * d.draw / dt, 100 * d.state / dt,
            100 * (dt - d.tex - d.verts - d.vbo - d.unif - d.draw - d.state) / dt);
        /* Where the rest goes: the draws' own work outside the calls above
         * (finding the program, the uniforms by name, the bookkeeping), and
         * the flip -- showing the frame, and waiting for its moment. */
        recomp_log(
            "[GLPROF]   draws in all %4.1f%% (%.1f us each, %.1f us outside the above) | "
            "present %4.1f%%  pacing %4.1f%%\n",
            100 * d.whole_draw / dt,
            (nv2a_prof.n_draws - prev.n_draws)
                ? 1e6 * d.whole_draw / (nv2a_prof.n_draws - prev.n_draws) : 0.0,
            (nv2a_prof.n_draws - prev.n_draws)
                ? 1e6 * (d.whole_draw - d.tex - d.verts - d.vbo - d.unif - d.draw - d.state)
                  / (nv2a_prof.n_draws - prev.n_draws) : 0.0,
            100 * d.present / dt, 100 * d.pace / dt);
        if (nv2a_prof.n_step != prev.n_step) {
            unsigned ns = nv2a_prof.n_step - prev.n_step;
            double us[DRAW_STEPS];
            int s;
            for (s = 0; s < DRAW_STEPS; s++)
                us[s] = 1e6 * (nv2a_prof.step[s] - prev.step[s]) / ns;
            recomp_log(
                "[GLPROF]   a draw by step, us (every %dth timed): setup %.2f  "
                "vertices %.2f  uniforms %.2f  textures %.2f  state %.2f  "
                "probes %.2f  glDraw %.2f  after %.2f\n", DRAW_STEP_EVERY,
                us[STEP_SETUP], us[STEP_VERTS], us[STEP_UNIF], us[STEP_TEX],
                us[STEP_STATE], us[STEP_PROBES], us[STEP_DRAW], us[STEP_AFTER]);
        }
        { static double last_vc;
          if (now - last_vc >= 10.0) { last_vc = now; vc_report(" (so far)"); } }
        /* Per second, not per frame -- which is what it used to say, and the
         * numbers were read as per-frame for long enough to be worth the
         * correction: six thousand program switches in a frame is an
         * emergency, and six thousand a second is forty-five per frame.
         *
         * The frame rate goes on the same line because it is the number this
         * is all for, and because without it "13,756 draws a second" cannot
         * be turned into "two hundred and thirty draws a frame", which is the
         * form that says whether the title or the port is the expensive one.
         * Frames are flips; passes are every render target the title finishes,
         * and this title finishes three of those per frame. */
        { static uint32_t prev_frames, prev_flips;
          double fps = (regs->frames - prev_frames) / dt;
          recomp_log(
            "[GLPROF]   %.1f fps, %.0f passes/s, %.0f draws and %.0f "
            "triangles per frame\n",
            fps, (regs->flips - prev_flips) / dt,
            fps > 0 ? (nv2a_prof.n_draws - prev.n_draws) / dt / fps : 0.0,
            fps > 0 ? (double)(regs->tris - prev_tris_p) / dt / fps : 0.0);
          prev_frames = regs->frames; prev_flips = regs->flips; prev_tris_p = regs->tris; }
        recomp_log(
            "[GLPROF]   per second: %lu KB of vertices, %lu constant vec4s, "
            "%u constant uploads, %u program switches, %u texture uploads, "
            "%u texture lookups; %u textures held (%llu MB); %llu KB compared, "
            "%u rewritten in place\n",
            (nv2a_prof.vbo_bytes - prev.vbo_bytes) / 1024,
            nv2a_prof.unif_vec4 - prev.unif_vec4,
            nv2a_prof.n_const_upload - prev.n_const_upload,
            nv2a_prof.n_prog_switch - prev.n_prog_switch,
            nv2a_prof.n_tex_upload  - prev.n_tex_upload,
            nv2a_prof.n_tex_lookup  - prev.n_tex_lookup,
            nv2a_prof.tex_held, nv2a_prof.tex_held_bytes >> 20,
            (nv2a_prof.tex_verified - prev.tex_verified) >> 10,
            nv2a_prof.n_tex_rewritten - prev.n_tex_rewritten);
        {
            static double prev_pb; static unsigned long prev_words;
            recomp_log(
                "[GLPROF]   pushbuffer walk (decode + backend state machine): "
                "%4.1f%% of wall time, %lu K words/s -- everything not "
                "accounted for is the recompiled guest itself\n",
                100 * (g_pb_time - prev_pb) / dt,
                (g_pb_words - prev_words) / 1000);
            /* The walk outside the draws and the flip, by kind of method
             * (pb_kind). "The walk itself" is what is left: reading the
             * words, decoding them, the executor's own checks, and the
             * counting by kind. The clock reads timing the kinds are this
             * profile's, not the walk's, so they get their own figure. */
            { static const char *const name[PB_KINDS] = {
                  "inline vertices", "vertex attributes", "indices",
                  "constants", "matrices", "vertex arrays", "begin/end",
                  "vertex programs", "textures", "surfaces and clears",
                  "flips and fences", "other state" };
              double clock = nv2a_prof.pbk_clock - prev.pbk_clock;
              double rest = (g_pb_time - prev_pb) - d.whole_draw - d.present - d.pace
                          - clock;
              int k;
              recomp_log("[GLPROF]   the walk outside the draws by method, "
                      "%% of wall time (K words/s, ns each):");
              for (k = 0; k < PB_KINDS; k++) {
                  double t = nv2a_prof.pbk_t[k] - prev.pbk_t[k];
                  unsigned long n = nv2a_prof.pbk_words[k] - prev.pbk_words[k];
                  rest -= t;
                  if (n) recomp_log(" %s %.1f%% (%lu, %.1f)", name[k],
                                 100 * t / dt, n / 1000, 1e9 * t / n);
              }
              recomp_log("; the walk itself %.1f%%; timing them %.1f%%\n",
                      100 * rest / dt, 100 * clock / dt); }
            prev_pb = g_pb_time; prev_words = g_pb_words;
        }
        card_report();
        last = now; prev = nv2a_prof;
    }
}

/* ── the graphics card's own clock ────────────────────────────────────────
 *
 * The profile's other figures time this thread. Whether the card keeps up
 * they cannot say: a frame handed over in 5 ms may keep the card busy for 20.
 * So with RECOMP_GL_PROFILE on, a frame's drawing ends with a timestamp query
 * (glQueryCounter), which the card fills in once it has finished everything
 * before it. It goes in as the frame is shown, after pacing, so that the
 * window's swap (or the presenter's flush) sends it on with the frame: put
 * after them, it would wait in the driver for the next frame's work. Once a
 * second the answers that have come in are read, none waited for
 * (GL_QUERY_RESULT_AVAILABLE), and the card's clock is set beside ours
 * (GL_TIMESTAMP). Both reads wait for Mesa's GL thread, as glGetError does,
 * so they are made once a second and not each frame, and the line says how
 * long they took. It says how long after its hand-over the card finished each
 * frame -- next to nothing while it keeps up -- and how far apart it finished
 * them by its own clock. OpenGL 3.3's timer queries. */
#define CARD_QUERIES 128                     /* two seconds of frames at 60 fps */
static GLuint   g_card_q[CARD_QUERIES];
static double   g_card_sent[CARD_QUERIES];   /* our clock at each hand-over */
static unsigned g_card_head, g_card_tail;    /* queries sent, and read */
static unsigned g_card_untimed;              /* frames shown with every query out */
static int      g_card_any;                  /* a frame has been read ... */
static double   g_card_last;                 /* ... and the card finished it then */

void card_mark(void)
{
    static int made;
    unsigned i = g_card_head % CARD_QUERIES;
    if (!nv2a_gl_is_opengl() || !PROF_ON()) return;
    if (!made) { glGenQueries(CARD_QUERIES, g_card_q); made = 1; }
    if (g_card_head - g_card_tail == CARD_QUERIES) { g_card_untimed++; return; }
    glQueryCounter(g_card_q[i], GL_TIMESTAMP);
    g_card_sent[i] = prof_now();
    g_card_head++;
}

static void card_report(void)
{
    double t0, off, lag, lag_sum = 0.0, lag_most = 0.0;
    double from = g_card_last, first = 0.0, apart_most = 0.0;
    GLint64 now;
    int n = 0, gaps = 0, waiting;
    char untimed[64] = "";
    if (!nv2a_gl_is_opengl() || g_card_head == g_card_tail) return;
    t0 = prof_now();
    glGetInteger64v(GL_TIMESTAMP, &now);
    off = (double)now * 1e-9 - prof_now();   /* the card's clock less ours */
    while (g_card_tail != g_card_head) {
        unsigned i = g_card_tail % CARD_QUERIES;
        GLint ready = 0;
        GLuint64 done;
        double t;
        glGetQueryObjectiv(g_card_q[i], GL_QUERY_RESULT_AVAILABLE, &ready);
        if (!ready) break;                   /* the card answers them in order */
        glGetQueryObjectui64v(g_card_q[i], GL_QUERY_RESULT, &done);
        t = (double)done * 1e-9;
        lag = t - off - g_card_sent[i];
        lag_sum += lag;
        if (lag > lag_most) lag_most = lag;
        if (g_card_any) {
            gaps++;
            if (t - g_card_last > apart_most) apart_most = t - g_card_last;
        }
        if (!n) first = t;
        g_card_any = 1;
        g_card_last = t;
        g_card_tail++;
        n++;
    }
    waiting = (int)(g_card_head - g_card_tail);
    if (g_card_untimed)
        snprintf(untimed, sizeof untimed, "; %u frames not timed, every query out", g_card_untimed);
    g_card_untimed = 0;
    if (n)
        recomp_log("[GLPROF]   the card, by its own clock: %d frames finished %.1f ms after "
                "hand-over on average, %.1f at worst; %.1f ms apart on average, %.1f at the "
                "most; %d still out%s (reading them %.2f ms)\n",
                n, 1e3 * lag_sum / n, 1e3 * lag_most,
                gaps ? 1e3 * (g_card_last - (gaps == n ? from : first)) / gaps : 0.0,
                1e3 * apart_most, waiting, untimed, 1e3 * (prof_now() - t0));
    else
        recomp_log("[GLPROF]   the card, by its own clock: no frame finished since the "
                "last report; %d still out%s\n", waiting, untimed);
}
