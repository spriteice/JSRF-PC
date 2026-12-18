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
/* For the long-page case only, expose otherwise hidden engine flags at
 * the top of Logging. Link the actual registry and Developer callbacks. */
const SwitchMenu *__real_switch_menu(RecompSwitch id);
const SwitchMenu *__wrap_switch_menu(RecompSwitch id)
{
    static const SwitchMenu extra = { DEV_LOGGING, "1", -1, NULL };
    const SwitchMenu *row = __real_switch_menu(id);
    if (!row->page && switch_kind(id) == SW_KIND_FLAG && !strncmp(switch_name(id), "RECOMP_", 7)
        && getenv("JSRF_TEST_LONG_PAGE")) return &extra;
    return row;
}

/* Match by the displayed choice, then exercise the actual page callbacks.
 * A bad offset can still give a correct list of labels and default ticks. */
static void check_choices(const XBOX_MENU_ITEM *item, int seen[SW_COUNT])
{
    static const char *const pages[DEV_PAGES] = {
        NULL, "Logging", "Engine switches", "Performance", "Experimental"
    };
    for (int k = 0; k < item->nchoices; k++) {
        int id;
        for (id = 0; id < SW_COUNT; id++) {
            const SwitchMenu *sw = switch_menu(id);
            const char *name = switch_name(id);
            char row[128];
            if (!sw->page || strcmp(pages[sw->page], item->label)) continue;
            if (sw->label || !strcmp(sw->on, "1"))
                snprintf(row, sizeof row, "%s (Restart)", sw->label ? sw->label : name);
            else
                snprintf(row, sizeof row, "%s=%s (Restart)", name, sw->on);
            if (strcmp(row, item->choices[k])) continue;
            seen[id]++;
            for (int pick = 0; pick < 2; pick++) {
                int before = item->ticked(k);
                item->pick(k);
                int on = item->ticked(k) != (sw->page == DEV_PERFORMANCE);
                int saved = nv_window_file_get("developer.cfg", name, -1);
                int expected = !strcmp(sw->on, "0") ? !on : on;
                if (item->ticked(k) == before || saved != expected) {
                    fprintf(stderr, "FAIL %s: pick %d saved %d\n", name, pick, saved);
                    exit(1);
                }
            }
            break;
        }
        if (id == SW_COUNT) {
            fprintf(stderr, "FAIL unexpected choice %s\n", item->choices[k]);
            exit(1);
        }
    }
}

void xbox_MenuAdd(const XBOX_MENU_ITEM *items, int count)
{
    int i, k, seen[SW_COUNT] = { 0 };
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
        if (!items[i].ticked || !items[i].pick || items[i].state ||
            items[i].presets != XBOX_PRESETS_UNSAID || items[i].tick_presets) {
            fprintf(stderr, "FAIL %s: expected independent ticks outside File > Presets\n", items[i].label);
            exit(1);
        }
        fprintf(stderr, "[MENU] %s:", items[i].label);
        for (k = 0; k < items[i].nchoices; k++)
            fprintf(stderr, "%s%s", k ? " | " : " ", items[i].choices[k]);
        /* Each row's tick, asked one at a time (menu.h, ticked), first to
         * last. */
        fprintf(stderr, "\n[TICKS] %s: ", items[i].label);
        for (k = 0; k < items[i].nchoices; k++)
            fprintf(stderr, "%d", items[i].ticked(k) != 0);
        fprintf(stderr, "\n");
        check_choices(&items[i], seen);
    }
    for (i = 0; i < SW_COUNT; i++)
        if (seen[i] != (switch_menu(i)->page != DEV_NONE)) {
            fprintf(stderr, "FAIL %s shown %d times\n", switch_name(i), seen[i]);
            exit(1);
        }
}
#endif

/* Two of Logging's switches, three of Engine switches': one that is set to
 * 1, one that is set to 0, and RECOMP_APU_MIX, set to a word, xemu; and
 * Experimental's two switches. A line each, "-" when it is
 * not set. */
static void show(const char *when)
{
    static const RecompSwitch ids[] = { SW_RECOMP_GL_PROFILE, SW_RECOMP_LOCK_WATCH,
                                        SW_RECOMP_GL_STENCILVIS, SW_RECOMP_GL_VCACHE,
                                        SW_RECOMP_APU_MIX, SW_JSRF_SUN_FIX, SW_JSRF_SKATE_OVERLAP };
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
