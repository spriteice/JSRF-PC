/* The Developer menu (menu.h), the last on the bar: Log to file, Logging,
 * the engine's own diagnostic switches, Engine switches, which change what
 * the engine does, to compare one way with the other, Performance, the same
 * for what the engine does for speed, Missions, which restarts the game at a
 * story mission (its rows are port/missions_menu.c's), Playback, which
 * records the pad and plays a recording back (its rows are
 * port/playback.c's), and Experimental, which changes what the game does,
 * for a comparison.
 *
 * Log to file is logging= in the settings file, on when it is not there. Off,
 * the game's output -- what the launchers keep as last-run.log -- goes to the
 * null device instead; on again, back to the log. The log file itself is left
 * as it is. It changes at once.
 *
 * The switches are the engine's (src/platform/switches.h): environment
 * variables, RECOMP_GL_PROFILE and the rest, that the engine reads once, at
 * the start of the run, so each applies from the next start -- File >
 * Restart's, or the next launch -- and its row says so. They are kept in
 * developer.cfg, beside the settings file, as the value each is to have,
 * NAME=1 or NAME=0 (1 for one whose value is a word), and the ones that are
 * ticked are put in place at the start of the run (switches_put), in the
 * environment too -- unless it already has them: the environment wins, as it
 * does over the settings file. */
#define _POSIX_C_SOURCE 200112L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#if defined(_WIN32)
#  include <io.h>
#  define DEV_NULL "NUL"
#else
#  include <unistd.h>
#  define DEV_NULL "/dev/null"
#endif
#if defined(XBOXRECOMP_MENU)
#  include "menu.h"
#endif
#include "platform/switches.h"
#include "platform/recomp_log.h"

void cpuprof_start(void);
void cpuprof_stop(void);
void pcores_start(void);
void pcores_stop(void);

#if defined(NV2A_GL_USE_SDL)
/* nv2a_gl.c: the settings file, and a file of ours beside it. */
extern int  nv_window_pref_num(const char *key, double *v);
extern void nv_window_pref_set_num(const char *key, double v);
extern int  nv_window_file_get(const char *file, const char *key, int def);
extern void nv_window_file_set(const char *file, const char *key, int val);
#define DEV_FILE "developer.cfg"

/* Only the menu needs a different order from switch_list.h. Plain labels
 * have an explicit position. For variable names, '_' sorts like a space. */
static RecompSwitch s_switch[SW_COUNT];
static unsigned char s_on[SW_COUNT];
#if defined(XBOXRECOMP_MENU)
static struct { int first, count; } s_page[DEV_PAGES];
#define DEV_ROW_MAX 64
static char s_row_text[SW_COUNT][DEV_ROW_MAX];
static const char *s_row[SW_COUNT];
#endif

static int row_order(const void *left, const void *right)
{
    RecompSwitch a = *(const RecompSwitch *)left, b = *(const RecompSwitch *)right;
    const SwitchMenu *ma = switch_menu(a), *mb = switch_menu(b);
    const char *x = switch_name(a), *y = switch_name(b);
    if (ma->page != mb->page) return (int)ma->page - (int)mb->page;
    if (ma->order != mb->order) return ma->order - mb->order;
    while (*x && *x == *y) { x++; y++; }
    return (*x == '_' ? ' ' : *x) - (*y == '_' ? ' ' : *y);
}

/* developer.cfg stores 0 for a switch set to 0 and 1 for all other
 * values, including words and fractional intervals. */
static int dev_cfg_on(const char *on) { return strcmp(on, "0") != 0; }

static int s_log = 1;
static int s_out = -1, s_err = -1;     /* the log, kept while it is not written to */

/* Standard output and error to the null device, or back to the log: each
 * once the log's own thread has written every line before it
 * (src/platform/recomp_log.h), so none goes to the wrong one. */
static void log_output(int on)
{
    int null;
    fflush(stdout);
    recomp_log_sync();
    if (!on && s_err < 0) {
        if ((null = open(DEV_NULL, O_WRONLY)) < 0) return;
        s_out = dup(1);
        s_err = dup(2);
        dup2(null, 1);
        dup2(null, 2);
        close(null);
    } else if (on && s_err >= 0) {
        dup2(s_out, 1);
        dup2(s_err, 2);
        close(s_out);
        close(s_err);
        s_out = s_err = -1;
    }
}

#if defined(XBOXRECOMP_MENU)
static int  log_on(void)       { return s_log; }
static void log_flip(void)
{
    s_log = !s_log;
    nv_window_pref_set_num("logging", s_log);
    if (!s_log) recomp_log(RL_INFO, DEV, " Log to file off: nothing more is written here until it is on again\n");
    log_output(s_log);
    if (s_log) recomp_log(RL_INFO, DEV, " Log to file on again\n");
}
static void switch_flip(int i)
{
    const SwitchMenu *sw = switch_menu(s_switch[i]);
    const char *name = switch_name(s_switch[i]);
    int on = dev_cfg_on(sw->on), bare = !strcmp(sw->on, "1");
    int ticked = s_on[i] = !s_on[i];
    nv_window_file_set(DEV_FILE, name, ticked ? on : !on);
    recomp_log(RL_INFO, DEV, " %s%s%s %s from the next start\n", name, bare ? "" : "=",
            bare ? "" : sw->on, ticked ? "on" : "off");
}
/* A page's ticks, one row at a time (menu.h, ticked), from its first
 * switch's. A TOGGLES row's ticked and pick take no context, so each page has
 * its own pair. */
static int  logging_ticked(int i) { return s_on[s_page[DEV_LOGGING].first + i]; }
static void logging_flip(int i)   { switch_flip(s_page[DEV_LOGGING].first + i); }
static int  engine_ticked(int i)  { return s_on[s_page[DEV_ENGINE].first + i]; }
static void engine_flip(int i)    { switch_flip(s_page[DEV_ENGINE].first + i); }
static int  perf_ticked(int i)    { return !s_on[s_page[DEV_PERFORMANCE].first + i]; }
static void perf_flip(int i)      { switch_flip(s_page[DEV_PERFORMANCE].first + i); }
static int  tries_ticked(int i)   { return s_on[s_page[DEV_EXPERIMENTAL].first + i]; }
static void tries_flip(int i)     { switch_flip(s_page[DEV_EXPERIMENTAL].first + i); }
#endif
#endif

/* At the start of the run, before anything reads the switches but the start
 * itself, and before switches_seal. */
void developer_start(void);
void developer_start(void)
{
#if defined(NV2A_GL_USE_SDL)
    double v;
    int i, count = 0;
#if defined(XBOXRECOMP_MENU)
    memset(s_page, 0, sizeof s_page);
#endif
    for (i = 0; i < SW_COUNT; i++)
        if (switch_menu(i)->page != DEV_NONE) s_switch[count++] = i;
    qsort(s_switch, count, sizeof s_switch[0], row_order);
    for (i = 0; i < count; i++) {
        RecompSwitch id = s_switch[i];
        const SwitchMenu *sw = switch_menu(id);
        const char *name = switch_name(id);
        int on = dev_cfg_on(sw->on);
#if defined(XBOXRECOMP_MENU)
        int bare = sw->label || !strcmp(sw->on, "1");
        if (!s_page[sw->page].count) s_page[sw->page].first = i;
        s_page[sw->page].count++;
        snprintf(s_row_text[i], DEV_ROW_MAX, "%s%s%s (Restart)", sw->label ? sw->label : name,
                 bare ? "" : "=", bare ? "" : sw->on);
        s_row[i] = s_row_text[i];
#endif
        if ((nv_window_file_get(DEV_FILE, name, !on) != 0) != on) continue;
        s_on[i] = 1;
        if (sw_given(id)) continue;
        switches_put(id, sw->on);
        switches_restart(id, NULL);  /* read developer.cfg afresh on restart */
        recomp_log(RL_INFO, DEV, " %s=%s from " DEV_FILE "\n", name, sw->on);
    }
#if defined(XBOXRECOMP_MENU)
    {
        const XBOX_MENU_ITEM rows[] = {
            { .menu = XBOX_MENU_DEVELOPER, .kind = XBOX_ITEM_TOGGLE, .label = "Log to file",
              .state = log_on, .run = log_flip,
              .hint = "Writes the log to last-run.log, for bug reports." },
            { .menu = XBOX_MENU_DEVELOPER, .kind = XBOX_ITEM_TOGGLES, .label = "Logging",
              .ticked = logging_ticked, .pick = logging_flip,
              .choices = s_row + s_page[DEV_LOGGING].first, .nchoices = s_page[DEV_LOGGING].count,
              .hint = "Adds the engine's diagnostic lines to the log. Applies on restart." },
            { .menu = XBOX_MENU_DEVELOPER, .kind = XBOX_ITEM_TOGGLES, .label = "Engine switches",
              .ticked = engine_ticked, .pick = engine_flip,
              .choices = s_row + s_page[DEV_ENGINE].first, .nchoices = s_page[DEV_ENGINE].count,
              .hint = "Turns parts of the engine off, or changes them. Applies on restart." },
            { .menu = XBOX_MENU_DEVELOPER, .kind = XBOX_ITEM_TOGGLES, .label = "Performance",
              .ticked = perf_ticked, .pick = perf_flip,
              .choices = s_row + s_page[DEV_PERFORMANCE].first, .nchoices = s_page[DEV_PERFORMANCE].count,
              .hint = "Tweaks that improve performance. Turn one off only if you have issues." },
            /* Right below Performance (spriteice, 15 November 2026), shown
             * once port/missions_menu.c has put the missions in it. */
            { .menu = XBOX_MENU_DEVELOPER, .kind = XBOX_ITEM_GROUP, .label = XBOX_GROUP_MISSIONS,
              .hint = "Restarts the game at a story mission, with the story up to it done." },
            /* Right below Missions, filled by port/playback.c. */
            { .menu = XBOX_MENU_DEVELOPER, .kind = XBOX_ITEM_GROUP, .label = XBOX_GROUP_PLAYBACK,
              .hint = "Records your presses, and plays a recording back." },
            { .menu = XBOX_MENU_DEVELOPER, .kind = XBOX_ITEM_TOGGLES, .label = "Experimental",
              .ticked = tries_ticked, .pick = tries_flip,
              .choices = s_row + s_page[DEV_EXPERIMENTAL].first, .nchoices = s_page[DEV_EXPERIMENTAL].count,
              .hint = "Experimental features go here. No guarantees on functionality." },
        };
        /* Experimental, the last, only while it has a row. */
        xbox_MenuAdd(rows, (int)(sizeof rows / sizeof rows[0]) - !s_page[DEV_EXPERIMENTAL].count);
    }
#endif
    if (nv_window_pref_num("logging", &v) > 0 && v == 0) {
        s_log = 0;
        recomp_log(RL_INFO, DEV, " Log to file off (logging=0 in the settings): nothing more is written here\n");
        log_output(0);
    }
#endif
    /* The CPU profile and Use P cores are the switches no engine code reads:
     * they start here, before the game does (port/cpuprof.c, port/pcores.c). */
    cpuprof_start();
    pcores_start();
}

/* Give the next process the launcher log even if logging is currently off. */
void developer_restart(void);
void developer_restart(void)
{
    cpuprof_stop();
    pcores_stop();
#if defined(NV2A_GL_USE_SDL)
    log_output(1);
#endif
}
