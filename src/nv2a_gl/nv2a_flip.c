/* The title's flip: the surface the window shows, and whether there is a
 * frame to show (nv2a_flip.h). Drawn out of gl_method's FLIP_STALL as it
 * was. */

#include "nv2a_flip.h"
#include "platform/recomp_log.h"

static int      g_present_slot = -1;  /* the surface shown: see nv2a_present() */
static uint32_t g_last_flip_draws;    /* draws at the last flip */
static int      g_flip_drawn;         /* a display buffer drawn since then */

int nv2a_flip_slot(void) { return g_present_slot; }

int nv2a_flip(const struct Nv2aSurf surf[SURF_CACHE], const struct Nv2aFlipRegs *r)
{
    /* Which surface the window shows for this frame.
     *
     * The one the title has set up when it flips is the back buffer it
     * is ABOUT to draw: JSRF binds the next display buffer, flips, and
     * only then copies its off-screen frame into it. Showing that buffer
     * (what the window did while surfaces were bound as their methods
     * arrived) is two frames behind the game. The buffer the console is
     * about to scan out is the other one -- same size and format, and
     * drawn since the last flip. If there is no such buffer (a title
     * that draws straight into its back buffer), the bound one it is. */
    { int k, m = -1, best = -1;
      for (k = 0; k < SURF_CACHE; k++)
          if (surf[k].used && surf[k].offset == r->color_offset
           && surf[k].w == r->clip_w && surf[k].h == r->clip_h) { m = k; break; }
      if (m >= 0)
          for (k = 0; k < SURF_CACHE; k++) {
              if (k == m || !surf[k].used) continue;
              if (surf[k].w != surf[m].w || surf[k].h != surf[m].h) continue;
              if (surf[k].fmt != (r->surf_format & 0xFFFFu)) continue;
              if (surf[k].last_draw <= g_last_flip_draws) continue;
              if (best < 0 || surf[k].last_draw > surf[best].last_draw) best = k;
          }
      g_present_slot = best >= 0 ? best : m;
      g_flip_drawn = best >= 0;
      g_last_flip_draws = r->draws; }
    /* A display buffer drawn since the last flip is a frame to show,
     * even with nothing drawn after the last pass ended. On a frame it
     * spends loading, JSRF still copies its off-screen frame into the
     * display buffer, then clears the off-screen surface -- which ends
     * a pass -- and flips with no scene. The console shows what was
     * copied, the cleared surface: the brief black between shots. Held
     * here instead, each load froze the last picture for a second or
     * more. One line per run of them, when it ends. */
    if (r->since_present || g_flip_drawn) {
        static unsigned load_run;
        static uint32_t load_surf, load_clear;
        if (!r->since_present) {
            load_run++;
            load_surf = surf[g_present_slot].offset;
            load_clear = r->clear_color;
        } else if (load_run) {
            recomp_log_i(RL_INFO, GL, " %u frame(s) in a row drew no scene after their "
                    "pass ended (a load): shown, surface %08X, last clear %08X\n",
                    load_run, load_surf, load_clear);
            load_run = 0;
        }
        return 1;
    }
    return 0;
}
