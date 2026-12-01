/*
 * The settings file (nv2a_settings.c): $XDG_CONFIG_HOME/jsrf-pc/settings, or
 * JSRF_SETTINGS_FILE, lines of key=value the renderer's keys and the game's
 * own are kept in, and the files beside it; read and written. Part of the
 * game's builds, which have a window and a settings file (NV2A_GL_USE_SDL).
 *
 * Plain C, with nothing of GL's or SDL's, so a test links it (tests/intro,
 * among others).
 */
#ifndef NV2A_SETTINGS_H
#define NV2A_SETTINGS_H

#include <stddef.h>
#include "nv2a_wide.h"          /* SDL_CFG_SHAPE_DEFAULT, one of its shapes */

#if defined(NV2A_GL_USE_SDL)
void sdl_cfg_path(char *buf, size_t n);
int  sdl_cfg_get(const char *key, int def);
void sdl_cfg_put(const char *key, const char *val);
void sdl_cfg_set(const char *key, int val);

/* A number from the same file, for the game's own keys (port/freecam.c):
 * 1 and *v when the key's last line holds one, -1 when it holds something
 * else, 0 when there is no such key -- which sdl_cfg_get's atoi cannot tell
 * apart, nor read 0.05. */
int nv_window_pref_num(const char *key, double *v);
void nv_window_pref_set_num(const char *key, double v);

/* Files beside the settings file: a line's text (1 and buf, or 0 when there
 * is no such key) and keeping one (val NULL: the key's line goes), as the
 * input layer's layouts keep remap.cfg; a number, def when it is not there,
 * and setting one; and the path of a file there, "" when there is no
 * settings file. */
int nv_window_file_str(const char *file, const char *key, char *buf, size_t n);
void nv_window_file_set_str(const char *file, const char *key, const char *val);
int nv_window_file_get(const char *file, const char *key, int def);
void nv_window_file_set(const char *file, const char *key, int val);
void nv_window_file_path(const char *file, char *buf, size_t n);

/* File > Presets > Reset: every setting back to its default. */
void nv_window_settings_reset(void);

/* nv2a_widescreen() asks this when RECOMP_WIDESCREEN is not set. */
int nv_window_pref_widescreen(void);

/* And this, for the shape it is on at: aspect='s last line as a wide shape
 * (nv2a_wide_shape_parse). With none, 16:9 when widescreen= is there, so a
 * settings file from before aspect= reads as it did, and Match screen when
 * neither is: so widescreen is on at Match screen until the player chooses.
 * widescreen= stays whether it is on, so a build from before aspect= still
 * finds it. */
#define SDL_CFG_ASPECT "aspect"
#define SDL_CFG_SHAPE_DEFAULT NV2A_WIDE_SHAPE_MATCH
int nv_window_pref_shape(void);
#endif

#endif
