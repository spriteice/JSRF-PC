/* Run with: python tests/developer/run.py
 *
 * port/developer.c without the game or the menu, reading the engine's own
 * settings code (taken from src/nv2a_gl/nv2a_settings.c by run.py). run.py
 * writes the settings file and developer.cfg beside it, and checks the log
 * this writes: what developer_start put in the environment, that nothing
 * reached the log while Log to file was off, and that startup excludes its
 * own switches from the next process and developer_restart restores the log.
 *
 * Built with the in-game menu too, where xbox_MenuAdd is stood in for: each
 * page of switches is a line in the log, its label then its rows in order,
 * and a line after it with its ticks, a 1 or a 0 for each row in order;
 * then a line of the menu's own rows, its submenus among them, in order. A
 * row without a hint, or with one too long for the strip (menu.h), stops it
 * there.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(XBOXRECOMP_MENU)
#  include "menu.h"
#endif

void developer_start(void);
void developer_restart(void);

#if defined(XBOXRECOMP_MENU)
void xbox_MenuAdd(const XBOX_MENU_ITEM *items, int count)
{
    int i, k;
    fprintf(stderr, "[ROWS]");
    for (i = 0; i < count; i++)
        if (!items[i].group && !items[i].under) fprintf(stderr, "%s%s", i ? " | " : " ", items[i].label);
    fprintf(stderr, "\n");
    for (i = 0; i < count; i++) {
        /* Each with a hint, a sentence short enough for the strip (menu.h). */
        const char *h = items[i].hint;
        if (!h || strlen(h) > MENU_HINT_LONGEST || h[strlen(h) - 1] != '.') {
            fprintf(stderr, "[MENU] %s: no hint, or not one sentence of at most %d characters\n",
                    items[i].label, MENU_HINT_LONGEST);
            exit(1);
        }
        if (items[i].kind != XBOX_ITEM_TOGGLES) continue;
        fprintf(stderr, "[MENU] %s:", items[i].label);
        for (k = 0; k < items[i].nchoices; k++)
            fprintf(stderr, "%s%s", k ? " | " : " ", items[i].choices[k]);
        /* Each row's tick, asked one at a time (menu.h, ticked), first to
         * last. */
        fprintf(stderr, "\n[TICKS] %s: ", items[i].label);
        for (k = 0; k < items[i].nchoices; k++)
            fprintf(stderr, "%d", items[i].ticked(k) != 0);
        fprintf(stderr, "\n");
    }
}
#endif

/* Two of Logging's switches, three of Engine switches': one that is set to
 * 1, one that is set to 0, and RECOMP_APU_MIX, set to a word, xemu; and
 * Experimental's last, the last switch of all. A line each, "-" when it is
 * not set. */
static void show(const char *when)
{
    static const RecompSwitch ids[] = { SW_RECOMP_GL_PROFILE, SW_RECOMP_LOCK_WATCH,
                                        SW_RECOMP_GL_STENCILVIS, SW_RECOMP_GL_VCACHE,
                                        SW_RECOMP_APU_MIX, SW_JSRF_SUN_FIX };
    size_t i;
    for (i = 0; i < sizeof ids / sizeof ids[0]; i++) {
        const char *name = switch_name(ids[i]), *v = getenv(name);
        const char *next = switch_restart_change(ids[i]);
        if (!!v != sw_given(ids[i]) || (v && strcmp(v, switch_value(ids[i])->text))) exit(1);
        if (next && !strcmp(when, "restarting")) v = *next ? next : NULL;
        fprintf(stderr, "%s: %s=%s\n", when, name, v ? v : "-");
    }
}

int main(void)
{
    developer_start();
    show("started");
    developer_restart();
    show("restarting");
    return 0;
}
