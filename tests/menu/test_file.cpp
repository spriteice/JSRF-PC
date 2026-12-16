/* Run with: python3 tests/menu/run.py
 *
 * File's rows (src/menu/menu_window.h, menu_window_file_rows), with no
 * window, GPU or SDL; the window's File > Restart and File > Presets > Reset
 * (nv2a_window.c), and its close for File > Exit (MENU_WINDOW), are stood in
 * for below, counted.
 *
 * Checks the rows in order: About, a line, Presets, a submenu, then
 * Restart and Exit after a line; in Presets, a row for each preset: Xbox
 * (Restart) and Modern (Restart), a line, Performance, Balanced and
 * Quality, a line, and Reset (Restart) (spriteice, 23 November 2026). Where
 * the game can't start itself again, no Restart, no Reset and no line above
 * it, but the line after Modern. Then, added beside a row of 70 ticks and
 * a choice each preset sets to its own value: Performance, Balanced and Quality by their
 * paths, as input playback chooses them, each set that row to its value,
 * and is the one row ticked, with no restart; with the row at none of
 * theirs, none is ticked. Xbox (Restart) and Modern (Restart) ask first, as
 * Reset does, so a path runs none of them; each one's OK sets the row,
 * ticks it, and restarts the game once. Presets alone runs nothing. And File
 * > About, laid out from what the window said of itself as the menu started
 * (menu_window_start), and File > Exit's OK, which closes the window once.
 */
#include "menu.h"
#include "menu_window.h"
#include "platform/recomp_log.h"
#include "imgui.h"
#include "backends/imgui_impl_null.h"
#include <stdio.h>
#include <string.h>

static int g_fail;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

/* File's rows are src/menu/menu_window.cpp's, linked as it is (run.py),
 * with no SDL in it, reached through menu_window.h alone. */

/* The port's and the window's: the version, the restarts and the close,
 * counted. */
extern "C" const char *recomp_version(void) { return "test"; }
static int s_restarts, s_resets, s_quits;
extern "C" void nv_window_restart(void) { s_restarts++; }
extern "C" void nv_window_reset(void) { s_resets++; }
static void window_quits(void) { s_quits++; }

/* A row each preset sets to its own value, 0 to 4, out of six: the sixth
 * is none of theirs. */
static int s_level;
static const char *const k_levels[] = { "Xbox's", "Modern's", "Least", "Between", "Most", "Other" };
#define LEVEL_NONE 5
static int  level_state(void) { return s_level; }
static void level_pick(int i) { s_level = i; }

/* Cross both the old 31-choice limit and the width of a 64-bit mask.
 * Return a non-unit true value to exercise the callback contract. */
enum { TICKS = 70 };
static bool s_ticks[TICKS];
static int s_picks;
static int ticked(int i) { return s_ticks[i] ? 7 : 0; }
static void flip(int i) { s_ticks[i] = !s_ticks[i]; s_picks++; }

static void add_ticks(void)
{
    static char names[TICKS][16];
    static const char *choices[TICKS];
    static unsigned targets[TICKS];
    for (int i = 0; i < TICKS; i++) {
        snprintf(names[i], sizeof names[i], "Tick %d", i + 1);
        choices[i] = names[i];
    }
    targets[30] = targets[32] = XBOX_PRESET_BIT(XBOX_PRESET_QUALITY);
    targets[31] = targets[69] = XBOX_PRESET_BIT(XBOX_PRESET_QUALITY) | XBOX_PRESET_BIT(XBOX_PRESET_PERFORMANCE);
    XBOX_MENU_ITEM row = {};
    row.menu = XBOX_MENU_GRAPHICS;
    row.kind = XBOX_ITEM_TOGGLES;
    row.label = "Options";
    row.hint = "Sets individual options.";
    row.choices = choices;
    row.nchoices = TICKS;
    row.ticked = ticked;
    row.pick = flip;
    row.presets = XBOX_PRESETS_SET;
    row.tick_presets = targets;
    row.leave = XBOX_PRESET_BIT(XBOX_PRESET_BALANCED);
    xbox_MenuAdd(&row, 1);
}

/* Preset p's row in File's rows: Xbox's and Modern's, then the line, then
 * the others'. */
static int preset_row(int p) { return p <= XBOX_PRESET_MODERN ? 3 + p : 4 + p; }

static int row_is(const XBOX_MENU_ITEM &it, int kind, const char *label, const char *group)
{
    return it.kind == kind && (label ? it.label && !strcmp(it.label, label) : !it.label)
        && (group ? it.group && !strcmp(it.group, group) : !it.group);
}

int main(void)
{
    static const char *const presets[XBOX_PRESETS] = {
        "Xbox (Restart)", "Modern (Restart)", "Performance", "Balanced", "Quality" };
    /* The window, as xbox_MenuInit says it: SDL 2.30.12, built against
     * 2.30.0, on X11. */
    static const MENU_WINDOW window = { "Linux", { 2, 30, 12 }, { 2, 30, 0 }, "x11", "Test GPU", "4.6 test",
                                        window_quits };
    XBOX_MENU_ITEM rows[MENU_WINDOW_FILE_ROWS];

    /* Where the game can't start itself again: no Restart, no Reset, and
     * no line above Reset; the line after Modern stays. */
    int n = menu_window_file_rows(rows, 0);
    CHECK(n == 11);
    if (n == 11) {
        CHECK(row_is(rows[2], XBOX_ITEM_GROUP, "Presets", NULL));
        CHECK(row_is(rows[4], XBOX_ITEM_TOGGLE, "Modern (Restart)", "Presets"));
        CHECK(row_is(rows[5], XBOX_ITEM_SEPARATOR, NULL, "Presets"));
        CHECK(row_is(rows[8], XBOX_ITEM_TOGGLE, "Quality", "Presets"));
        CHECK(row_is(rows[9], XBOX_ITEM_SEPARATOR, NULL, NULL));
        CHECK(row_is(rows[10], XBOX_ITEM_ACTION, "Exit", NULL));
    }

    n = menu_window_file_rows(rows, 1);
    CHECK(n == 14 && n == MENU_WINDOW_FILE_ROWS);
    if (n != 14) return 1;
    CHECK(row_is(rows[0], XBOX_ITEM_INFO, "About", NULL));
    CHECK(row_is(rows[1], XBOX_ITEM_SEPARATOR, NULL, NULL));
    CHECK(row_is(rows[2], XBOX_ITEM_GROUP, "Presets", NULL));
    for (int p = 0; p < XBOX_PRESETS; p++)
        CHECK(row_is(rows[preset_row(p)], XBOX_ITEM_TOGGLE, presets[p], "Presets") && rows[preset_row(p)].hint);
    CHECK(row_is(rows[5], XBOX_ITEM_SEPARATOR, NULL, "Presets"));
    /* Xbox and Modern set Audio effects (Restart), so ask first; the others
     * don't. */
    CHECK(rows[3].confirm && !strcmp(rows[3].confirm, "Apply Xbox and restart, losing unsaved progress?"));
    CHECK(rows[4].confirm && !strcmp(rows[4].confirm, "Apply Modern and restart, losing unsaved progress?"));
    for (int p = XBOX_PRESET_PERFORMANCE; p < XBOX_PRESETS; p++) CHECK(!rows[preset_row(p)].confirm);
    CHECK(row_is(rows[9], XBOX_ITEM_SEPARATOR, NULL, "Presets"));
    CHECK(row_is(rows[10], XBOX_ITEM_ACTION, "Reset (Restart)", "Presets") && rows[10].confirm);
    CHECK(row_is(rows[11], XBOX_ITEM_SEPARATOR, NULL, NULL));
    CHECK(row_is(rows[12], XBOX_ITEM_ACTION, "Restart", NULL));
    CHECK(row_is(rows[13], XBOX_ITEM_ACTION, "Exit", NULL));
    CHECK(rows[10].run == nv_window_reset && rows[12].run == nv_window_restart);

    XBOX_MENU_ITEM level = { XBOX_MENU_DISPLAY, XBOX_ITEM_CHOICE, "Level", level_state, NULL, level_pick,
                             k_levels, 6, NULL, NULL, NULL, NULL, 0, 0, 0, NULL, 0, NULL,
                             "Sets the level.", XBOX_PRESETS_SET, { 0, 1, 2, 3, 4 }, NULL, NULL, NULL, NULL,
                             XBOX_BIND_NONE, NULL, NULL, NULL, 0, NULL, NULL };
    xbox_MenuAdd(&level, 1);
    add_ticks();
    xbox_MenuAdd(rows, n);

    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = NULL;
    ImGui_ImplNull_Init();
    menu_window_start(&window);

    /* File > About: the build, then the window's details, each section as
     * docs/menu-format.md lays them out, and Dear ImGui's version. */
    {
        static const char head[] = "JSRF-PC\n-test\n\nLinux\n-Built with ";
        static const char rest[] = "\n\nGraphics\n-Test GPU\n\nSDL\n-2.30.12\n-Built against 2.30.0\n-x11 video"
                                   "\n\nOpenGL\n-4.6 test\n\nDear ImGui\n-" IMGUI_VERSION;
        const char *about = rows[0].text();
        const char *at = strstr(about, "\n\nGraphics\n");
        fprintf(stderr, "file: About reads\n%s\n", about);
        CHECK(!strncmp(about, head, sizeof head - 1) && at && !strcmp(at, rest));
    }

    /* Performance, Balanced and Quality by their paths: the row at its
     * value, and its row alone ticked, with no restart. Balanced leaves
     * the ticks alone. Only Quality needs to restore a manual change. */
    for (int p = XBOX_PRESETS - 1; p >= XBOX_PRESET_PERFORMANCE; p--) {
        char path[64];
        snprintf(path, sizeof path, "File > Presets > %s", presets[p]);
        CHECK(menu_path_run(path) == MENU_PATH_OK && s_level == p && menu_preset_now() == p);
        for (int q = 0; q < XBOX_PRESETS; q++) CHECK(rows[preset_row(q)].state() == (q == p));
        CHECK(s_ticks[31] && s_ticks[69]);
        CHECK(s_ticks[30] == (p != XBOX_PRESET_PERFORMANCE) && s_ticks[32] == s_ticks[30]);
        if (p == XBOX_PRESET_QUALITY) {
            CHECK(s_picks == 4);
            CHECK(menu_path_run("Graphics > Options > Tick 70 > On") == MENU_PATH_OK && s_picks == 4);
            CHECK(menu_path_run("Graphics > Options > Tick 70 > Off") == MENU_PATH_OK && s_picks == 5);
            CHECK(!s_ticks[69] && menu_preset_now() == -1);
        }
        CHECK(menu_path_run(path) == MENU_PATH_OK && s_level == p && rows[preset_row(p)].state());
        CHECK(s_ticks[69] && s_picks == (p == XBOX_PRESET_PERFORMANCE ? 8 : 6));
    }
    CHECK(s_restarts == 0);
    /* Modern (Restart) and Xbox (Restart) ask first, so their paths change
     * nothing; each one's OK (the row's run) sets the row, ticks it alone,
     * and restarts once. */
    CHECK(menu_path_run("File > Presets > Modern (Restart)") == MENU_PATH_ASKS && s_level == 2);
    CHECK(menu_path_run("File > Presets > Xbox (Restart)") == MENU_PATH_ASKS && s_level == 2);
    rows[4].run();
    CHECK(s_picks == 10 && !s_ticks[31] && !s_ticks[69]);
    CHECK(s_level == 1 && menu_preset_now() == XBOX_PRESET_MODERN && s_restarts == 1);
    for (int q = 0; q < XBOX_PRESETS; q++) CHECK(rows[preset_row(q)].state() == (q == XBOX_PRESET_MODERN));
    rows[3].run();
    CHECK(s_picks == 10);
    CHECK(s_level == 0 && menu_preset_now() == XBOX_PRESET_XBOX && s_restarts == 2);
    for (int q = 0; q < XBOX_PRESETS; q++) CHECK(rows[preset_row(q)].state() == (q == XBOX_PRESET_XBOX));
    /* None of theirs: none ticked. */
    s_level = LEVEL_NONE;
    for (int q = 0; q < XBOX_PRESETS; q++) CHECK(!rows[preset_row(q)].state());
    /* Reset asks first; Presets alone runs nothing. */
    CHECK(menu_path_run("File > Presets > Reset (Restart)") == MENU_PATH_ASKS);
    CHECK(menu_path_check("File > Presets") == MENU_PATH_NOT_RUN);
    CHECK(s_resets == 0 && s_restarts == 2 && s_quits == 0 && s_level == LEVEL_NONE);
    /* Exit's OK (its row's run): the window closed, once, as its close button
     * closes it, and nothing else. */
    rows[13].run();
    CHECK(s_quits == 1 && s_restarts == 2 && s_resets == 0);

    ImGui_ImplNull_Shutdown();
    ImGui::DestroyContext();
    if (!g_fail) fprintf(stderr, "file: ok\n");
    return g_fail;
}
