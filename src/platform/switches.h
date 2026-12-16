/*
 * switches.h - every switch the engine reads, read once.
 *
 * A switch is an environment variable that changes what the engine does or
 * what it logs: RECOMP_GL_PROFILE, JSRF_START_MISSION and the rest, and the
 * few of the host's own the engine reads, HOME among them. Each one is in one
 * table, switch_list.h, with its kind, its default and what it does, and the
 * engine reads every one from the environment once, before any of its
 * threads starts (switches_load), so that no thread reads a switch while
 * another changes it. Restarts build a private environment for the new run.
 *
 * Read one by its name in the table, SW_ before it:
 *
 *     if (sw_given(SW_RECOMP_GL_PROFILE)) ...
 *     int us = sw_int(SW_RECOMP_ACK_SLEEP_US);
 *
 *   sw_given  whether the environment had it, with any value, even "" or 0;
 *             the only read of a FLAG
 *   sw_int    a NUM's value, or its default, as atoi() reads it (0 with
 *             neither)
 *   sw_num    the same, as atof() reads it
 *   sw_text   a TEXT's value, or its default; NULL with neither. What it
 *             gives stays readable for the run, past a put of its switch
 *
 * Each read is an array's, so it costs on a hot path what a static the code
 * kept used to. tests/switches checks that each read in src/ and port/ is
 * one its switch's kind has.
 *
 * The run's own: the start-up steps that put this run's switches in place
 * (a recording's start, port/playback.c; developer.cfg's ticks,
 * port/developer.c) do it with switches_put, which sets the environment as
 * well, as they used to; host_main ends that with switches_seal, before the
 * game starts its threads. What the menu sets for a restart (Missions,
 * Playback, File > Restart) goes only into the new process's environment.
 *
 * Linux and Windows; GCC and clang, in C and C++.
 */
#ifndef RECOMP_SWITCHES_H
#define RECOMP_SWITCHES_H

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
#define SWITCH(name, kind, def, ...) SW_##name,
#include "switch_list.h"
#undef SWITCH
    SW_COUNT
} RecompSwitch;

/* A switch's kind (switch_list.h). */
typedef enum {
    SW_KIND_FLAG,   /* on when the environment has it at all, whatever it says */
    SW_KIND_NUM,    /* a number */
    SW_KIND_TEXT    /* a word, a path or a list, which its code reads as text */
} SwitchKind;

/* Developer rows on this host. Performance ticks are inverted. */
typedef enum {
    DEV_NONE, DEV_LOGGING, DEV_ENGINE, DEV_PERFORMANCE, DEV_EXPERIMENTAL, DEV_PAGES
} SwitchPage;

typedef struct {
    SwitchPage page;
    const char *on;
    int order;
    const char *label;
} SwitchMenu;

const SwitchMenu *switch_menu(RecompSwitch s);

/* A switch as this run has it: its value as the environment gave it, or its
 * default, parsed once. */
typedef struct {
    const char *text;   /* NULL: neither */
    int         given;  /* the environment had it */
    int         ival;   /* atoi(text), 0 for none */
    double      num;    /* atof(text), 0 for none */
} SwitchValue;

extern SwitchValue g_switches[SW_COUNT];
extern int g_switches_loaded;

/* Every switch from the environment, once: the first read does it if
 * nothing has (the constructors, before main), and host_main calls it
 * first. A test calls it before the code it builds reads one, and changes a
 * switch with switches_put. */
void switches_load(void);

/* This run's value for a switch, and the environment's, as setenv does: the
 * value, or "" or NULL to take it out. At the start only, before
 * switches_seal: after it, a RECOMP_CHECK, and nothing changes. */
void switches_put(RecompSwitch s, const char *value);

/* The start is over: nothing changes a switch from here (switches_put). */
void switches_seal(void);

/* Startup stages changes before the window takes over. Only the window
 * thread stages menu changes and relaunches. NULL consumes a one-shot
 * switch for all future attempts. Menu values (including "" to remove)
 * are borrowed until the synchronous restart returns. Cancel drops them
 * but keeps consumed switches.
 * A change is NULL to inherit, "" to omit, or the replacement text. */
void switches_restart(RecompSwitch s, const char *value);
const char *switch_restart_change(RecompSwitch s);
void switches_restart_cancel(void);

/* A switch's name, kind, default and what it does, from the table. */
const char *switch_name(RecompSwitch s);
SwitchKind  switch_kind(RecompSwitch s);
const char *switch_default(RecompSwitch s);
const char *switch_about(RecompSwitch s);

static inline const SwitchValue *switch_value(RecompSwitch s)
{
    if (!__atomic_load_n(&g_switches_loaded, __ATOMIC_ACQUIRE)) switches_load();
    return &g_switches[s];
}
static inline int         sw_given(RecompSwitch s) { return switch_value(s)->given; }
static inline int         sw_int(RecompSwitch s)   { return switch_value(s)->ival; }
static inline double      sw_num(RecompSwitch s)   { return switch_value(s)->num; }
static inline const char *sw_text(RecompSwitch s)  { return switch_value(s)->text; }

#ifdef __cplusplus
}
#endif

#endif /* RECOMP_SWITCHES_H */
