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
#define _POSIX_C_SOURCE 200112L    /* setenv, unsetenv */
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

/* The switches: Developer > Logging's, each of which adds lines to the log,
 * or changes what the engine does only to find a bug and log it (the heap
 * guard), then Developer > Engine switches', each of which changes what the
 * engine does, then Developer > Performance's, each of which changes what the
 * engine does for speed, then Developer > Experimental's, each of which
 * changes what the game does. A switch is ticked to give its variable the
 * value on: 1, or 0 for one that turns off something the engine does by
 * default, or the word the engine reads for it (RECOMP_APU_MIX's xemu). Its
 * row is the variable as ticking sets it -- NAME, NAME=0, or NAME=xemu -- but
 * Performance's and Experimental's, which have rows of their own, in plain
 * words; and with nothing ticked the engine does what it always does.
 * Performance's rows are the other way round: each is something the engine
 * does by default, ticked while it does, so with nothing changed all are
 * ticked, and unticking one sets its switch, which gives the variable 0. The
 * CPU profile is Linux's and Windows' only for now (port/cpuprof.c), and Use P
 * cores (port/pcores.c) and display pacing (nv2a_display_clock.c) Linux's.
 * A RECOMP_GL_ switch that never reads converted vertices back goes on the
 * vertex cache's list too (vc_debug_switch in nv2a_gl.c), or setting it turns
 * the cache off as well.
 *
 * Logging's and Engine switches' are in alphabetical order by name, as their
 * rows are shown, word by word: a name's underscore comes before any letter,
 * as a space would. A new one goes where it falls, and tests/developer checks.
 * Each switch is kept in developer.cfg by its name, so the order is the
 * menu's alone. Each is named by its entry in the engine's table
 * (src/platform/switch_list.h). */
typedef struct { RecompSwitch id; const char *on; } DevSwitch;
static const DevSwitch k_logging[] = {
    { SW_JSRF_ADX_ERR_LOG, "1" },           /* the sound library's stream errors (port/adx_err.c) */
    { SW_JSRF_CAM_LOG, "1" },               /* the game's camera (port/overrides/camera.c) */
    { SW_JSRF_EVT_LOG, "0.2" },             /* where skaters are posed, every 0.2 s (port/overrides/poser.c) */
    { SW_JSRF_FLOW_LOG, "1" },              /* each step a mission's flow reaches (port/overrides/flow.c) */
    { SW_JSRF_SUN_LOG, "1" },               /* the sun flare's line test, the game's and the real line's (port/sun_flare.h) */
    { SW_JSRF_TALK_LOG, "1" },              /* talks and the event manager's calls (port/overrides/events.c) */
    { SW_RECOMP_APU_CHANNELS, "1" },
    { SW_RECOMP_APU_STATS, "1" },
    { SW_RECOMP_APU_WATCH, "1" },           /* the sound post-mortem's watch: voices' loop words, line B's end (src/apu/apu_vp.c) */
#if defined(__linux__) || defined(_WIN32)
    { SW_RECOMP_CPU_PROFILE, "1" },
#endif
    { SW_RECOMP_GL_ERRORS_PER_DRAW, "1" },
    { SW_RECOMP_GL_PROFILE, "1" },
    { SW_RECOMP_GL_SEETHRU_LOG, "1" },      /* the see-through fix's census, one frame in 600 */
    { SW_RECOMP_GL_TIMELINE, "1" },         /* a frame's surfaces and skinned draws, every 5 s */
    { SW_RECOMP_GL_UNHANDLED, "1" },
    { SW_RECOMP_GL_UPSCALE_LOG, "1" },      /* 2D, 3D and graffiti upscaling's census: what their rules take (nv2a_upscale.h) */
    { SW_RECOMP_GL_VERBOSE, "1" },
    { SW_RECOMP_HEAP_GUARD, "1" },          /* released memory held, and its misuse said (src/kernel/xbox_heap.c) */
    { SW_RECOMP_INPUT_LATENCY, "1" },       /* each press's way to the screen (src/nv2a_gl/nv2a_latency.h) */
    { SW_RECOMP_KERNEL_IO, "1" },
    { SW_RECOMP_LOCK_WATCH, "1" },
    { SW_RECOMP_LOG_DIRECT, "1" },          /* each line written at once by its thread, timed (src/platform/recomp_log.h) */
    { SW_RECOMP_MMTRACE, "1" },             /* each block the heap and the contiguous window hand out and take back (src/kernel/xbox_heap.c) */
    { SW_RECOMP_USB_TRACE, "1" },
    { SW_RECOMP_WAITLOG, "1" },
};
static const DevSwitch k_engine[] = {
    { SW_RECOMP_APU_MIX, "xemu" },          /* each voice's own sides, not the mixbins folded */
    { SW_RECOMP_GL_SEETHRU_HOLD, "0" },     /* see-through pixels in place, not held back (nv2a_seethru.h) */
    { SW_RECOMP_GL_STENCILVIS, "1" },       /* the stencil buffer in place of the shadows */
    { SW_RECOMP_GL_VCACHE, "0" },           /* no vertex cache */
};
/* Performance's, each with its row in k_perf_row: something the engine does
 * by default, which the switch turns off. Use P cores is the first, and stays
 * the first: a new one goes after it. */
static const DevSwitch k_perf[] = {
#if defined(__linux__)
    { SW_RECOMP_P_CORES, "0" },             /* the game's thread and the renderer's on any core */
#endif
    { SW_RECOMP_NV2A_QUEUE, "0" },          /* the game no more than a kick ahead of the GPU thread */
#if defined(__linux__)
    { SW_RECOMP_PACE_DISPLAY, "0" },        /* frames paced by the game's clock, not the display's */
#endif
    { SW_RECOMP_FENCE_WAIT, "0" },          /* the game spins while it waits for the GPU thread */
    { SW_RECOMP_GL_DXT, "0" },              /* DXT textures decoded, not handed over as they are */
};
/* Experimental's, each with its row in k_tries_row. A new one goes before
 * the end. With none, Experimental is not shown. */
static const DevSwitch k_tries[] = {
    { SW_JSRF_SUN_FIX, "1" },               /* the sun flare's line tested along each piece (port/sun_flare.h) */
    { SW_COUNT, NULL },                    /* the end */
};
#define DEV_LOGGING  ((int)(sizeof k_logging / sizeof k_logging[0]))
#define DEV_ENGINE   ((int)(sizeof k_engine / sizeof k_engine[0]))
#define DEV_PERF     ((int)(sizeof k_perf / sizeof k_perf[0]))
#define DEV_TRIES    ((int)(sizeof k_tries / sizeof k_tries[0]) - 1)
#define DEV_NAMED    (DEV_LOGGING + DEV_ENGINE)     /* the switches whose rows are their names */
#define DEV_SWITCHES (DEV_NAMED + DEV_PERF + DEV_TRIES)

/* What developer.cfg keeps for a switch ticked: 0 for one set to 0, and 1 for
 * the rest, whose value is 1 or a word. */
static int dev_cfg_on(const char *on) { return strcmp(on, "0") != 0; }

/* Switch i: Logging's first, then Engine switches', Performance's and
 * Experimental's, as their bits are. */
static const DevSwitch *dev_switch(int i)
{
    if (i < DEV_LOGGING) return &k_logging[i];
    i -= DEV_LOGGING;
    if (i < DEV_ENGINE) return &k_engine[i];
    i -= DEV_ENGINE;
    return i < DEV_PERF ? &k_perf[i] : &k_tries[i - DEV_PERF];
}

#if defined(XBOXRECOMP_MENU)
#define DEV_ROW_MAX 64          /* a row: the name, =0 and " (Restart)" */
static char        s_row_text[DEV_NAMED][DEV_ROW_MAX];
static const char *s_row[DEV_NAMED];
/* Performance's rows, one for each of k_perf, in its order: what the engine
 * does, ticked while it does it. */
static const char *const k_perf_row[] = {
#if defined(__linux__)
    "Use P cores (Restart)",
#endif
    "GPU queue (Restart)",
#if defined(__linux__)
    "Display pacing (Restart)",
#endif
    "Sleep while waiting for the GPU (Restart)",
    "Compressed textures direct (Restart)",
};
_Static_assert(sizeof k_perf_row / sizeof k_perf_row[0] == DEV_PERF, "a row for each of Performance's");
/* Experimental's rows, one for each of k_tries. */
static const char *const k_tries_row[] = {
    "Sun flare fix (Restart)",
    NULL,                                   /* the end */
};
_Static_assert(sizeof k_tries_row / sizeof k_tries_row[0] == DEV_TRIES + 1,
               "a row for each experiment");
#endif

/* Each switch ticked in developer.cfg, and each this run put in the
 * environment: a page has as many rows as it has switches (menu.h, ticked). */
static unsigned char s_on[DEV_SWITCHES], s_ours[DEV_SWITCHES];
static int s_log = 1;
static int s_out = -1, s_err = -1;     /* the log, kept while it is not written to */

/* The environment alone: the next run's, at a restart. */
static void set_env(const char *name, const char *val)
{
#if defined(_WIN32)
    _putenv_s(name, val);               /* "" takes it out */
#else
    if (*val) setenv(name, val, 1);
    else      unsetenv(name);
#endif
}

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
    if (!s_log) recomp_log("[DEV] Log to file off: nothing more is written here until it is on again\n");
    log_output(s_log);
    if (s_log) recomp_log("[DEV] Log to file on again\n");
}
static void switch_flip(int i)
{
    const DevSwitch *sw = dev_switch(i);
    const char *name = switch_name(sw->id);
    int on = dev_cfg_on(sw->on), bare = !strcmp(sw->on, "1");
    int ticked = s_on[i] = !s_on[i];
    nv_window_file_set(DEV_FILE, name, ticked ? on : !on);
    recomp_log("[DEV] %s%s%s %s from the next start\n", name, bare ? "" : "=",
            bare ? "" : sw->on, ticked ? "on" : "off");
}
/* A page's ticks, one row at a time (menu.h, ticked), from its first
 * switch's. A TOGGLES row's ticked and pick take no context, so each page has
 * its own pair. */
static int  logging_ticked(int i) { return s_on[i]; }
static void logging_flip(int i)   { switch_flip(i); }
static int  engine_ticked(int i)  { return s_on[DEV_LOGGING + i]; }
static void engine_flip(int i)    { switch_flip(DEV_LOGGING + i); }
/* Performance's rows are ticked while their switches are not. */
static int  perf_ticked(int i)    { return !s_on[DEV_NAMED + i]; }
static void perf_flip(int i)      { switch_flip(DEV_NAMED + i); }
static int  tries_ticked(int i)   { return s_on[DEV_NAMED + DEV_PERF + i]; }
static void tries_flip(int i)     { switch_flip(DEV_NAMED + DEV_PERF + i); }
#endif
#endif

/* At the start of the run, before anything reads the switches but the start
 * itself, and before switches_seal. */
void developer_start(void);
void developer_start(void)
{
#if defined(NV2A_GL_USE_SDL)
    double v;
    int i;
    for (i = 0; i < DEV_SWITCHES; i++) {
        const DevSwitch *sw = dev_switch(i);
        const char *name = switch_name(sw->id);
        int on = dev_cfg_on(sw->on);
        /* Ticked when developer.cfg gives it its value on (any but 0, for 1). */
        if ((nv_window_file_get(DEV_FILE, name, !on) != 0) != on) continue;
        s_on[i] = 1;
        if (sw_given(sw->id)) continue;
        switches_put(sw->id, sw->on);
        s_ours[i] = 1;
        recomp_log("[DEV] %s=%s from " DEV_FILE "\n", name, sw->on);
    }
#if defined(XBOXRECOMP_MENU)
    for (i = 0; i < DEV_NAMED; i++) {
        const DevSwitch *sw = dev_switch(i);
        int bare = !strcmp(sw->on, "1");
        snprintf(s_row_text[i], DEV_ROW_MAX, "%s%s%s (Restart)", switch_name(sw->id), bare ? "" : "=",
                 bare ? "" : sw->on);
        s_row[i] = s_row_text[i];
    }
    {
        const XBOX_MENU_ITEM rows[] = {
            { .menu = XBOX_MENU_DEVELOPER, .kind = XBOX_ITEM_TOGGLE, .label = "Log to file",
              .state = log_on, .run = log_flip,
              .hint = "Writes the log to last-run.log, for bug reports." },
            { .menu = XBOX_MENU_DEVELOPER, .kind = XBOX_ITEM_TOGGLES, .label = "Logging",
              .ticked = logging_ticked, .pick = logging_flip, .choices = s_row, .nchoices = DEV_LOGGING,
              .hint = "Adds the engine's diagnostic lines to the log. Applies on restart." },
            { .menu = XBOX_MENU_DEVELOPER, .kind = XBOX_ITEM_TOGGLES, .label = "Engine switches",
              .ticked = engine_ticked, .pick = engine_flip, .choices = s_row + DEV_LOGGING,
              .nchoices = DEV_ENGINE,
              .hint = "Turns parts of the engine off, or changes them. Applies on restart." },
            { .menu = XBOX_MENU_DEVELOPER, .kind = XBOX_ITEM_TOGGLES, .label = "Performance",
              .ticked = perf_ticked, .pick = perf_flip, .choices = k_perf_row, .nchoices = DEV_PERF,
              .hint = "Tweaks that improve performance. Turn one off only if you have issues." },
            /* Right below Performance (spriteice, 15 November 2026), shown
             * once port/missions_menu.c has put the missions in it. */
            { .menu = XBOX_MENU_DEVELOPER, .kind = XBOX_ITEM_GROUP, .label = XBOX_GROUP_MISSIONS,
              .hint = "Restarts the game at a story mission, with the story up to it done." },
            /* Right below Missions, filled by port/playback.c. */
            { .menu = XBOX_MENU_DEVELOPER, .kind = XBOX_ITEM_GROUP, .label = XBOX_GROUP_PLAYBACK,
              .hint = "Records your presses, and plays a recording back." },
            { .menu = XBOX_MENU_DEVELOPER, .kind = XBOX_ITEM_TOGGLES, .label = "Experimental",
              .ticked = tries_ticked, .pick = tries_flip, .choices = k_tries_row,
              .nchoices = DEV_TRIES,
              .hint = "Experimental features go here. No guarantees on functionality." },
        };
        /* Experimental, the last, only while it has a row. */
        xbox_MenuAdd(rows, (int)(sizeof rows / sizeof rows[0]) - !DEV_TRIES);
    }
#endif
    if (nv_window_pref_num("logging", &v) > 0 && v == 0) {
        s_log = 0;
        recomp_log("[DEV] Log to file off (logging=0 in the settings): nothing more is written here\n");
        log_output(0);
    }
#endif
    /* The CPU profile and Use P cores are the switches no engine code reads:
     * they start here, before the game does (port/cpuprof.c, port/pcores.c). */
    cpuprof_start();
    pcores_start();
}

/* Before the game starts itself again: what this run put in the environment
 * comes out, and the log comes back, so the next run starts from developer.cfg
 * and the settings file afresh -- and with the log to write to. */
void developer_restart(void);
void developer_restart(void)
{
    cpuprof_stop();
    pcores_stop();
#if defined(NV2A_GL_USE_SDL)
    int i;
    for (i = 0; i < DEV_SWITCHES; i++)
        if (s_ours[i]) set_env(switch_name(dev_switch(i)->id), "");
    log_output(1);
#endif
}
