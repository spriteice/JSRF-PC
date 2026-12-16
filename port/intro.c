/* The intro (intro.h): skipintro=1 in the settings file, or Gameplay > Skips >
 * Skip intro.
 *
 * Read once, at start (intro_start). The menu's row changes it at once and
 * keeps it in the settings file; it runs on the window's thread, and the
 * cards' update reads it on the game's. */
#include <stdio.h>
#include "intro.h"
#include "platform/recomp_log.h"
#if defined(XBOXRECOMP_MENU)
#  include "menu.h"
#endif

#if defined(NV2A_GL_USE_SDL)
/* nv2a_gl.c: a number from the settings file the engine already keeps, and a
 * number kept there. */
extern int  nv_window_pref_num(const char *key, double *v);
extern void nv_window_pref_set_num(const char *key, double v);
#else
/* Without the SDL window (a headless build) there is no settings file: no
 * keys. */
static int nv_window_pref_num(const char *key, double *v)
{
    (void)key; (void)v;
    return 0;
}
#endif

/* Off with no skipintro= in the settings: the intro plays, as on the Xbox. */
#define INTRO_SKIP_DEFAULT 0

static volatile int s_skip;

#if defined(XBOXRECOMP_MENU)
static int  menu_skip(void) { return s_skip; }
static void menu_skip_flip(void)
{
    s_skip = !s_skip;
    recomp_log(RL_INFO, INTRO, " skip %s (the menu)\n", s_skip ? "on" : "off");
    nv_window_pref_set_num("skipintro", s_skip);
}
#endif

void intro_start(void)
{
    double v;
    s_skip = nv_window_pref_num("skipintro", &v) > 0 ? v != 0 : INTRO_SKIP_DEFAULT;
    recomp_log(RL_INFO, INTRO, " skip %s (settings)\n", s_skip ? "on" : "off");
#if defined(XBOXRECOMP_MENU)
    {
        /* In Gameplay's Skips, which the window adds once it is up. */
        const XBOX_MENU_ITEM row = {
            .menu = XBOX_MENU_GAMEPLAY, .kind = XBOX_ITEM_TOGGLE, .label = "Skip intro",
            .state = menu_skip, .run = menu_skip_flip, .group = XBOX_GROUP_SKIPS,
            /* File > Presets: the intro plays in Xbox, as on the Xbox, and
             * is skipped in Modern; the others change only the visuals, so
             * leave it (spriteice, 23 November 2026). */
            .presets = XBOX_PRESETS_SET, .preset = { 0, 1, 0, 0, 0 }, .leave = XBOX_PRESETS_LEVELS,
            .hint = "Skips the intro logos and graffiti disclaimer." };
        xbox_MenuAdd(&row, 1);
    }
#endif
}

int intro_skip(void)
{
    return s_skip;
}

void intro_skip_set(int on)
{
    s_skip = on != 0;
}
