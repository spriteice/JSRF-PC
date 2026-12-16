/* The settings file: the renderer's keys in it, read and written. Moved from
 * nv2a_gl.c as it was. */

#include "nv2a_settings.h"
#include "platform/switches.h"
#include "platform/recomp_log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#if defined(_WIN32)
/* Windows' mkdir takes no mode. */
#  include <direct.h>
#  define mkdir(path, mode) _mkdir(path)
#endif

#if defined(NV2A_GL_USE_SDL)
/* $XDG_CONFIG_HOME/jsrf-pc/settings (or JSRF_SETTINGS_FILE): lines of
 * key=value, shared with the launcher script, which keeps game_dir and
 * scale there. Only the keys this file owns are rewritten. */
void sdl_cfg_path(char *buf, size_t n)
{
    const char *f = sw_text(SW_JSRF_SETTINGS_FILE), *x = sw_text(SW_XDG_CONFIG_HOME),
               *h = sw_text(SW_HOME);
#if defined(_WIN32)
    /* %LOCALAPPDATA%\JSRF-PC\settings, b2.2's, when run without the
     * launcher, which passes its own (data\settings.cfg) as JSRF_SETTINGS_FILE. */
    const char *ad = sw_text(SW_LOCALAPPDATA);
    if (!(f && *f) && ad && *ad) { snprintf(buf, n, "%s/JSRF-PC/settings", ad); return; }
#endif
    if (f && *f)      snprintf(buf, n, "%s", f);
    else if (x && *x) snprintf(buf, n, "%s/jsrf-pc/settings", x);
    else if (h && *h) snprintf(buf, n, "%s/.config/jsrf-pc/settings", h);
    else buf[0] = 0;
}

/* A file named `file`, beside the settings file: for a port's own keys
 * apart from the player's settings (port/developer.c keeps developer.cfg),
 * or a port's own file (nv_window_file_path, below). */
static void sdl_cfg_beside(char *buf, size_t n, const char *file)
{
    char *sep;
    sdl_cfg_path(buf, n);
    if (!buf[0]) return;
    sep = strrchr(buf, '/');
#if defined(_WIN32)
    { char *bs = strrchr(buf, '\\'); if (bs && (!sep || bs > sep)) sep = bs; }
#endif
    sep = sep ? sep + 1 : buf;
    snprintf(sep, n - (size_t)(sep - buf), "%s", file);
}

static int sdl_cfg_read(const char *path, const char *key, int def)
{
    char line[1200];
    size_t kl = strlen(key);
    FILE *f;
    int v = def;
    if (!path[0] || !(f = fopen(path, "r"))) return def;
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, key, kl) && line[kl] == '=') v = atoi(line + kl + 1);
    fclose(f);
    return v;
}

int sdl_cfg_get(const char *key, int def)
{
    char path[1024];
    sdl_cfg_path(path, sizeof path);
    return sdl_cfg_read(path, key, def);
}

int nv_window_pref_num(const char *key, double *v)
{
    char path[1024], line[1200], *end;
    size_t kl = strlen(key);
    FILE *f;
    int r = 0;
    sdl_cfg_path(path, sizeof path);
    if (!path[0] || !(f = fopen(path, "r"))) return 0;
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, key, kl) && line[kl] == '=') {
            double d = strtod(line + kl + 1, &end);
            r = end != line + kl + 1 && (*end == 0 || *end == '\n' || *end == '\r') ? 1 : -1;
            if (r > 0) *v = d;
        }
    fclose(f);
    return r;
}

/* key=val in place of the key's lines, or at the end; val NULL: the
 * key's lines go. */
static void sdl_cfg_write(const char *path, const char *key, const char *val)
{
    char tmp[1100], line[1200];
    size_t kl = strlen(key);
    FILE *in, *out;
    int done = 0;
    if (!path[0]) return;
    {   /* mkdir -p the directory */
        char dir[1024]; char *p;
        snprintf(dir, sizeof dir, "%s", path);
        if ((p = strrchr(dir, '/')) != NULL) {
            *p = 0;
            for (p = dir + 1; *p; p++)
                if (*p == '/') { *p = 0; mkdir(dir, 0755); *p = '/'; }
            mkdir(dir, 0755);
        }
    }
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    if (!(out = fopen(tmp, "w"))) return;
    if ((in = fopen(path, "r")) != NULL) {
        while (fgets(line, sizeof line, in)) {
            if (!strncmp(line, key, kl) && line[kl] == '=') {
                if (!done && val) fprintf(out, "%s=%s\n", key, val);
                done = 1;
            } else fputs(line, out);
        }
        fclose(in);
    }
    if (!done && val) fprintf(out, "%s=%s\n", key, val);
    fclose(out);
    /* On Windows rename() will not replace a file that exists -- and the
     * launcher has always written this one -- so a choice made here was
     * never kept and settings.tmp stayed behind. */
    if (rename(tmp, path) != 0) {
        remove(path);
        rename(tmp, path);
    }
}

void sdl_cfg_put(const char *key, const char *val)
{
    char path[1024];
    sdl_cfg_path(path, sizeof path);
    sdl_cfg_write(path, key, val);
}

void sdl_cfg_set(const char *key, int val)
{
    char v[16];
    snprintf(v, sizeof v, "%d", val);
    sdl_cfg_put(key, v);
}

/* A number kept in the same file, for the game's own keys -- the in-game
 * menu's pages (src/menu/menu.h), which save what they change here, as a
 * hotkey does. nv_window_pref_num reads it back. */
void nv_window_pref_set_num(const char *key, double v)
{
    char s[32];
    snprintf(s, sizeof s, "%.15g", v);
    sdl_cfg_put(key, s);
}

/* A line's text from a file beside the settings file (sdl_cfg_beside), for
 * the input layer's layouts (src/input/input_remap.c, remap.cfg), which keep
 * SDL's names for their inputs: 1 and buf, the key's last line's value
 * without its line end, when it has one; 0 when there is no such key. And
 * keeping one, val NULL deleting the key's line, as a layout does for a
 * control back at its default. */
int nv_window_file_str(const char *file, const char *key, char *buf, size_t n)
{
    char path[1024], line[1200];
    size_t kl = strlen(key);
    FILE *f;
    int r = 0;
    sdl_cfg_beside(path, sizeof path, file);
    if (!n || !path[0] || !(f = fopen(path, "r"))) return 0;
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, key, kl) && line[kl] == '=') {
            line[kl + 1 + strcspn(line + kl + 1, "\r\n")] = 0;
            snprintf(buf, n, "%s", line + kl + 1);
            r = 1;
        }
    fclose(f);
    return r;
}
void nv_window_file_set_str(const char *file, const char *key, const char *val)
{
    char path[1024];
    sdl_cfg_beside(path, sizeof path, file);
    sdl_cfg_write(path, key, val);
}

/* A number kept in a file beside the settings file (sdl_cfg_beside): its
 * value, def when it is not there; and setting one. */
int nv_window_file_get(const char *file, const char *key, int def)
{
    char path[1024];
    sdl_cfg_beside(path, sizeof path, file);
    return sdl_cfg_read(path, key, def);
}
void nv_window_file_set(const char *file, const char *key, int val)
{
    char path[1024], v[16];
    sdl_cfg_beside(path, sizeof path, file);
    snprintf(v, sizeof v, "%d", val);
    sdl_cfg_write(path, key, v);
}

/* The path of a file named `file` beside the settings file (sdl_cfg_beside),
 * for a port's own file that isn't key=value: port/missions.c's
 * start-states.txt. "" when there is no settings file. */
void nv_window_file_path(const char *file, char *buf, size_t n)
{
    sdl_cfg_beside(buf, n, file);
}

/* File > Presets > Reset (nv_window_reset in nv2a_window.c): every setting back to its
 * default. The settings file keeps only the launchers' record of where the
 * game is (SDL_CFG_KEEP: launcher/linux/jsrf_launcher.c's and
 * launcher/windows/jsrf_launcher.c's game_dir=), without which the next start
 * would ask for the game again; and the files beside it that hold settings
 * go: Input's layouts (src/input/input_remap.c's INPUT_REMAP_FILE) and
 * Developer's switches (port/developer.c's DEV_FILE). The saves, the shader
 * cache and the logs are no settings, and stay. At the start the reset
 * restarts into, before anything reads a setting (nv_window_reset_at_start),
 * so nothing the run before held can write one back. */
#define SDL_CFG_KEEP "game_dir"
static const char *const k_cfg_side[] = { "remap.cfg", "developer.cfg" };
void nv_window_reset_at_start(void)
{
    const char *reset = sw_text(SW_RECOMP_RESET_SETTINGS);
    char path[1024], tmp[1100], line[1200];
    size_t kl = strlen(SDL_CFG_KEEP), i;
    FILE *in, *out;
    if (!reset || strcmp(reset, "1")) return;
    switches_restart(SW_RECOMP_RESET_SETTINGS, NULL);
    sdl_cfg_path(path, sizeof path);
    if (!path[0]) return;
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    if ((in = fopen(path, "r")) != NULL) {
        if ((out = fopen(tmp, "w")) != NULL) {
            while (fgets(line, sizeof line, in))
                if (!strncmp(line, SDL_CFG_KEEP, kl) && line[kl] == '=') fputs(line, out);
            fclose(out);
            fclose(in);
            /* As sdl_cfg_write: Windows' rename() replaces no file. */
            if (rename(tmp, path) != 0) {
                remove(path);
                rename(tmp, path);
            }
        } else fclose(in);
    }
    for (i = 0; i < sizeof k_cfg_side / sizeof k_cfg_side[0]; i++) {
        sdl_cfg_beside(path, sizeof path, k_cfg_side[i]);
        if (path[0]) remove(path);
    }
    recomp_log(RL_INFO, WIN, " settings reset to their defaults: the settings file but its "
            SDL_CFG_KEEP "=, %s and %s\n", k_cfg_side[0], k_cfg_side[1]);
}

/* nv2a_widescreen() asks this when RECOMP_WIDESCREEN is not set. */
int nv_window_pref_widescreen(void) { return sdl_cfg_get("widescreen", 1) != 0; }

int nv_window_pref_shape(void)
{
    char path[1024], line[1200];
    size_t kl = strlen(SDL_CFG_ASPECT);
    int shape = -1;
    FILE *f;
    sdl_cfg_path(path, sizeof path);
    if (path[0] && (f = fopen(path, "r"))) {
        while (fgets(line, sizeof line, f))
            if (!strncmp(line, SDL_CFG_ASPECT, kl) && line[kl] == '=')
                shape = nv2a_wide_shape_parse(line + kl + 1);
        fclose(f);
    }
    if (shape < 0)
        shape = sdl_cfg_get("widescreen", -1) >= 0 ? NV2A_WIDE_SHAPE_16_9 : SDL_CFG_SHAPE_DEFAULT;
    return shape;
}
#endif
