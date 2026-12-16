/*
 * switches.c - every switch the engine reads, read once (switches.h).
 */
#if !defined(_POSIX_C_SOURCE) && !defined(_GNU_SOURCE)
#define _POSIX_C_SOURCE 200112L    /* setenv, unsetenv */
#endif
#include "switches.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "recomp_check.h"

typedef struct {
    const char *name;
    SwitchKind  kind;
    const char *def;
    const char *about;
    SwitchMenu menu;
} SwitchInfo;

static const SwitchInfo k_switches[SW_COUNT] = {
#define DEV(page, value, order, label) .menu = { DEV_##page, value, order, label }
#if defined(__linux__)
#define DEV_LINUX DEV
#else
#define DEV_LINUX(...) .menu = { DEV_NONE, NULL, 0, NULL }
#endif
#if defined(__linux__) || defined(_WIN32)
#define DEV_DESKTOP DEV
#else
#define DEV_DESKTOP(...) .menu = { DEV_NONE, NULL, 0, NULL }
#endif
/* The description and optional menu initializer share the final arguments. */
#define SWITCH(name, kind, def, ...) { #name, SW_KIND_##kind, def, .about = __VA_ARGS__ },
#include "switch_list.h"
#undef SWITCH
#undef DEV_DESKTOP
#undef DEV_LINUX
#undef DEV
};

/* A value, copied, and the one before it: a put keeps the old copy, so a
 * value read before a put of its switch stays readable for the run, as
 * getenv's did after a setenv. */
typedef struct SwitchCopy {
    struct SwitchCopy *older;
    char text[];
} SwitchCopy;

SwitchValue g_switches[SW_COUNT];
int g_switches_loaded;
static SwitchCopy *s_copy[SW_COUNT];    /* each switch's values, newest first */
static int s_sealed;
static pthread_once_t s_once = PTHREAD_ONCE_INIT;

static SwitchCopy *copy(const char *text, SwitchCopy *older)
{
    size_t n = strlen(text) + 1;
    SwitchCopy *c = malloc(sizeof *c + n);
    if (!c) abort();   /* a few bytes, at the start: nothing to go on with */
    c->older = older;
    memcpy(c->text, text, n);
    return c;
}

/* Switch s as text: the environment's, copied, so a later change to the
 * environment can't move it, or the default; then parsed, once. */
static void take(RecompSwitch s, const char *env)
{
    SwitchValue *v = &g_switches[s];
    if (env) s_copy[s] = copy(env, s_copy[s]);
    v->given = env != NULL;
    v->text = env ? s_copy[s]->text : k_switches[s].def;
    v->ival = v->text ? atoi(v->text) : 0;
    v->num = v->text ? atof(v->text) : 0.0;
}

static void load_all(void)
{
    int s;
    for (s = 0; s < SW_COUNT; s++) take((RecompSwitch)s, getenv(k_switches[s].name));
    __atomic_store_n(&g_switches_loaded, 1, __ATOMIC_RELEASE);
}

void switches_load(void)
{
    pthread_once(&s_once, load_all);
}

void switches_put(RecompSwitch s, const char *value)
{
    const char *name = k_switches[s].name;
    switches_load();
    if (!RECOMP_CHECK(!s_sealed, "%s=%s after the start: not changed", name, value ? value : ""))
        return;
    if (value && !*value) value = NULL;
#if defined(_WIN32)
    _putenv_s(name, value ? value : "");    /* "" takes it out */
#else
    if (value) setenv(name, value, 1);
    else       unsetenv(name);
#endif
    take(s, value);
}

void switches_seal(void)
{
    switches_load();
    s_sealed = 1;
}

static unsigned char s_consumed[SW_COUNT];
static const char *s_restart[SW_COUNT];

void switches_restart(RecompSwitch s, const char *value)
{
    if (!value) s_consumed[s] = 1;
    s_restart[s] = value;
}

const char *switch_restart_change(RecompSwitch s)
{
    if (s_restart[s]) return s_restart[s];
    return s_consumed[s] ? "" : NULL;
}

void switches_restart_cancel(void)
{
    memset(s_restart, 0, sizeof s_restart);
}

const SwitchMenu *switch_menu(RecompSwitch s) { return &k_switches[s].menu; }
const char *switch_name(RecompSwitch s)    { return k_switches[s].name; }
SwitchKind  switch_kind(RecompSwitch s)    { return k_switches[s].kind; }
const char *switch_default(RecompSwitch s) { return k_switches[s].def; }
const char *switch_about(RecompSwitch s)   { return k_switches[s].about; }
