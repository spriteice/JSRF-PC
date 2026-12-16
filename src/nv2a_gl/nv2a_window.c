/* The SDL window: the keyboard and mouse, the hotkeys, full screen,
 * Widescreen, the restart, the menu's display rows and the frame fitted into
 * the window. Moved from nv2a_gl.c as it was. */

#include "nv2a_window.h"
#include "nv2a_backend.h"
#include "nv2a_fit.h"
#include "nv2a_gl_internal.h"
#include "nv2a_gl_platform.h"
#include "nv2a_hud_scale.h"
#include "nv2a_latency.h"
#include "nv2a_pace.h"
#include "nv2a_present.h"
#include "nv2a_scale.h"
#include "nv2a_seethru.h"
#include "nv2a_settings.h"
#include "nv2a_tex_cache.h"
#include "nv2a_upscale.h"
#include "nv2a_wide.h"
#include "nv2a_widescreen.h"

#if defined(NV2A_GL_USE_SDL)
static uint32_t g_sdl_held[NV_KEY_WORDS];

static volatile double g_sdl_kb_at[NV_KEYS], g_sdl_kb_before[NV_KEYS];

/* A key or mouse button, by its place in g_sdl_held, down or let go. */
static void sdl_held(int k, int down)
{
    uint32_t bit, was;
    if (k < 0 || k >= NV_KEYS) return;
    bit = 1u << (k % 32);
    was = down ? __atomic_fetch_or(&g_sdl_held[k / 32], bit, __ATOMIC_RELAXED)
               : __atomic_fetch_and(&g_sdl_held[k / 32], ~bit, __ATOMIC_RELAXED);
    if (down && !(was & bit) && nv2a_lat_on()) {
        g_sdl_kb_at[k] = nv2a_pump_at();
        g_sdl_kb_before[k] = nv2a_pump_before();
    }
}

void sdl_key(SDL_Scancode sc, int down)
{
    if ((int)sc > SDL_SCANCODE_UNKNOWN && (int)sc < SDL_NUM_SCANCODES) sdl_held((int)sc, down);
}

void sdl_mouse_button(Uint8 button, int down)
{
    if (button >= SDL_BUTTON_LEFT && button < SDL_BUTTON_LEFT + NV_MOUSE_BUTTONS)
        sdl_held(SDL_NUM_SCANCODES + button - SDL_BUTTON_LEFT, down);
}

/* A key the game binds for itself (port/freecam.c's F8), by SDL's name for
 * it, at start, before the window opens. It runs on the window's thread, as
 * F9 to F11 do, after them, and the game does not see the key. A pad's
 * button for the free camera is the controller's layout's instead
 * (sdl_pad). */
#define NV_WINDOW_HOTKEYS 8     /* places for such keys */
static struct {
    SDL_Scancode key;
    void (*run)(void);
} g_sdl_hotkey[NV_WINDOW_HOTKEYS];
static int g_sdl_hotkeys;

void nv_window_hotkey(const char *name, void (*run)(void));
void nv_window_hotkey(const char *name, void (*run)(void))
{
    SDL_Scancode k = SDL_GetScancodeFromName(name);
    if (k == SDL_SCANCODE_UNKNOWN || g_sdl_hotkeys == NV_WINDOW_HOTKEYS) {
        recomp_log_i(RL_INFO, GL, " key %s not bound: %s\n", name,
                k == SDL_SCANCODE_UNKNOWN ? "SDL has no key by that name" : "no place left");
        return;
    }
    g_sdl_hotkey[g_sdl_hotkeys].key = k;
    g_sdl_hotkey[g_sdl_hotkeys].run = run;
    g_sdl_hotkeys++;
}

/* A key the game bound: runs it, and 1. */
int sdl_hotkey(SDL_Scancode k)
{
    int i;
    for (i = 0; i < g_sdl_hotkeys; i++)
        if (g_sdl_hotkey[i].key == k) {
            g_sdl_hotkey[i].run();
            return 1;
        }
    return 0;
}

/* Read by the input layer (xinput_device.c): the keys and mouse buttons
 * held, words of a bit each (g_sdl_held). 1 when one is. */
int nv_window_keys(uint32_t *held, int words);
int nv_window_keys(uint32_t *held, int words)
{
    int i, any = 0;
    for (i = 0; i < words; i++) {
        held[i] = i < NV_KEY_WORDS ? __atomic_load_n(&g_sdl_held[i], __ATOMIC_RELAXED) : 0;
        any |= held[i] != 0;
    }
    return any;
}

/* The mouse's look (port/freecam.c's and port/photo_mode.c's): while one
 * who asked wants it, the in-game menu is shut and the window has focus, the
 * window holds the pointer (SDL's relative mode: hidden, and kept in the
 * window), and counts how far the mouse moves for each who wants it then,
 * apart, until that one takes its own, so one taking doesn't take the
 * other's. Asked and held on the window's thread, as SDL wants; the counts
 * are taken on the game's. */
#define SDL_MOUSE_ASKERS 2
static int (*g_sdl_mouse_want[SDL_MOUSE_ASKERS])(void);
static volatile int g_sdl_mouse_held;
static SDL_atomic_t g_sdl_mouse_dx[SDL_MOUSE_ASKERS], g_sdl_mouse_dy[SDL_MOUSE_ASKERS];

/* At start, before the window opens: want says, each time the window's
 * events are pumped, whether the mouse's motion is wanted now. The asker's
 * number, for nv_window_mouse_take, or -1 when there are already
 * SDL_MOUSE_ASKERS. */
int nv_window_mouse_look(int (*want)(void));
int nv_window_mouse_look(int (*want)(void))
{
    int i;
    for (i = 0; i < SDL_MOUSE_ASKERS && g_sdl_mouse_want[i]; i++) {}
    if (i < SDL_MOUSE_ASKERS) {
        g_sdl_mouse_want[i] = want;
        return i;
    }
    recomp_log(RL_INFO, WIN, " more than %d ask for the mouse look; one left out\n", SDL_MOUSE_ASKERS);
    return -1;
}

/* Whether one who asked for the mouse's motion wants it now. */
static int sdl_mouse_wanted(void)
{
    int i;
    for (i = 0; i < SDL_MOUSE_ASKERS; i++)
        if (g_sdl_mouse_want[i] && g_sdl_mouse_want[i]()) return 1;
    return 0;
}

/* The mouse's motion since asker's last call, while it wanted it, in the
 * mouse's own counts, right and down as SDL gives them, each taken whole and
 * zeroed (none for an asker that isn't one); and 1 while the window holds the
 * pointer. On any thread. */
int nv_window_mouse_take(int asker, int *dx, int *dy);
int nv_window_mouse_take(int asker, int *dx, int *dy)
{
    *dx = *dy = 0;
    if (asker < 0 || asker >= SDL_MOUSE_ASKERS) return g_sdl_mouse_held;
    *dx = SDL_AtomicSet(&g_sdl_mouse_dx[asker], 0);
    *dy = SDL_AtomicSet(&g_sdl_mouse_dy[asker], 0);
    return g_sdl_mouse_held;
}

void sdl_mouse_moved(const SDL_MouseMotionEvent *m)
{
    int i;
    if (!g_sdl_mouse_held || nv_window_menu_open() > 0 || m->which == SDL_TOUCH_MOUSEID) return;
    for (i = 0; i < SDL_MOUSE_ASKERS; i++)
        if (g_sdl_mouse_want[i] && g_sdl_mouse_want[i]()) {
            SDL_AtomicAdd(&g_sdl_mouse_dx[i], m->xrel);
            SDL_AtomicAdd(&g_sdl_mouse_dy[i], m->yrel);
        }
}

/* After each pump's events: holds the pointer or lets it go, as wanted, and
 * the log says when and why. Nothing counted is carried across a change. */
void sdl_mouse_hold(void)
{
    static int told;
    int want = sdl_mouse_wanted(), i;
    int menu = nv_window_menu_open() > 0;
    int focus = (SDL_GetWindowFlags(nv2a_window()) & SDL_WINDOW_INPUT_FOCUS) != 0;
    int hold = want && !menu && focus;
    if (hold == g_sdl_mouse_held) return;
    if (SDL_SetRelativeMouseMode(hold ? SDL_TRUE : SDL_FALSE) != 0 && !told) {
        told = 1;
        recomp_log(RL_INFO, WIN, " the pointer can't be held for the mouse look: %s\n", SDL_GetError());
    }
    g_sdl_mouse_held = hold;
    for (i = 0; i < SDL_MOUSE_ASKERS; i++) {
        SDL_AtomicSet(&g_sdl_mouse_dx[i], 0);
        SDL_AtomicSet(&g_sdl_mouse_dy[i], 0);
    }
    recomp_log(RL_INFO, WIN, " pointer %s\n", hold ? "held for the mouse look"
            : !want ? "let go: the mouse look is off" : menu ? "let go: the menu is open"
            : "let go: the window lost focus");
}

/* A key the window keeps for itself, by its place, which the game never
 * sees and a layout can't have (src/input/input_remap.c): the menu's F1,
 * F9 to F11, and the keys the game bound (nv_window_hotkey). Alt+Return is
 * Return's, with Alt. */
int nv_window_key_reserved(int scancode);
int nv_window_key_reserved(int scancode)
{
    int i;
#if defined(XBOXRECOMP_MENU)
    if (scancode == SDL_SCANCODE_F1) return 1;
#endif
    if (scancode == SDL_SCANCODE_F9 || scancode == SDL_SCANCODE_F10 || scancode == SDL_SCANCODE_F11)
        return 1;
    for (i = 0; i < g_sdl_hotkeys; i++)
        if ((int)g_sdl_hotkey[i].key == scancode) return 1;
    return 0;
}

/* Asked by the input layer (xinput_device.c) at the game's read of the first
 * pad, for each press it saw there (src/input/input_press.h), named: one of
 * the pad's controls (key -1), or a key or mouse button, by its place in
 * nv_window_keys' bits. For the input latency log (nv2a_latency.h), with
 * when SDL had it and where the title's pushbuffer had got to. Defined on
 * every SDL build, as nv_window_keys is. */
void nv_window_latency_press(const char *what, int key, unsigned pass);
void nv_window_latency_press(const char *what, int key, unsigned pass)
{
    double now, sdl, before = 0.0;
    if (!nv2a_lat_on() || key >= NV_KEYS) return;
    now = sdl = mono_now();
    if (!what) what = "?";
    if (key >= 0) {
        sdl = g_sdl_kb_at[key];
        before = g_sdl_kb_before[key];
        if (sdl <= 0.0 || sdl > now) { sdl = now; before = 0.0; }
    }
    nv2a_lat_read(nv2a_latency(), what, key >= 0, pass, sdl, before, now, xbox_Nv2aDmaPut());
}

static void sdl_toggle_fullscreen(void)
{
    int fs = (SDL_GetWindowFlags(nv2a_window()) & SDL_WINDOW_FULLSCREEN_DESKTOP) != 0;
    SDL_SetWindowFullscreen(nv2a_window(), fs ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP);
    SDL_ShowCursor(fs ? SDL_ENABLE : SDL_DISABLE);
    recomp_log(RL_INFO, WIN, " full screen %s\n", fs ? "off" : "on");
}

/* F11 and the in-game menu's Fullscreen: the player's choice, kept as
 * "fullscreen" for the next start (gl_init). */
void sdl_choose_fullscreen(void)
{
    sdl_toggle_fullscreen();
    sdl_cfg_set("fullscreen", (SDL_GetWindowFlags(nv2a_window()) & SDL_WINDOW_FULLSCREEN_DESKTOP) != 0);
}

/* Match screen's shape: the display the window is on, at its desktop size
 * -- under gamescope, gamescope's output. */
void sdl_wide_display(void)
{
    SDL_DisplayMode m;
    int d = SDL_GetWindowDisplayIndex(nv2a_window());
    if (SDL_GetDesktopDisplayMode(d < 0 ? 0 : d, &m) == 0) nv2a_set_wide_display(m.w, m.h);
}

/* A window (not full screen, not maximised) takes the shape widescreen is
 * on at, or 4:3, at the same height; and the log says which. */
static void sdl_wide_window(void)
{
    int on = nv2a_widescreen();
    float a = on ? nv2a_wide_aspect() : NV2A_WIDE_4_3;
    if (!(SDL_GetWindowFlags(nv2a_window()) & (SDL_WINDOW_FULLSCREEN_DESKTOP | SDL_WINDOW_MAXIMIZED))) {
        int ww, wh;
        SDL_GetWindowSize(nv2a_window(), &ww, &wh);
        SDL_SetWindowSize(nv2a_window(), (int)((float)wh * a + 0.5f), wh);
    }
    recomp_log(RL_INFO, WIN, " widescreen %s (%s, %.3f:1)\n", on ? "on" : "off",
            on ? nv2a_wide_shape_names[nv2a_wide_shape()] : "4:3", (double)a);
}

/* The engine started again (port/main.c's recomp_restart_self), in full
 * screen again if that is where it was, and minimized again if the window is
 * now (RECOMP_MINIMIZED, gl_init): for Graphics > Shader cache, Audio
 * effects and File > Restart. */
extern void recomp_restart_self(void) __attribute__((weak));
void sdl_restart(int fs)
{
    int minimized = (SDL_GetWindowFlags(nv2a_window()) & SDL_WINDOW_MINIMIZED) != 0;
#if defined(_WIN32)
    _putenv_s("RECOMP_FULLSCREEN", fs ? "1" : "0");
    _putenv_s("RECOMP_MINIMIZED", minimized ? "1" : "0");
#else
    setenv("RECOMP_FULLSCREEN", fs ? "1" : "0", 1);
    setenv("RECOMP_MINIMIZED", minimized ? "1" : "0", 1);
#endif
    recomp_restart_self();      /* does not return when it works */
}

/* Keys held when the window lost focus never see their release; nor do
 * mouse buttons. */
void sdl_keys_release(void)
{
    int i;
    for (i = 0; i < NV_KEY_WORDS; i++) __atomic_store_n(&g_sdl_held[i], 0, __ATOMIC_RELAXED);
}

/* Its key from before resolution=: 1x to 6x the Xbox's 640x480, as the
 * launchers, F9 and the menu kept it. */
#define SDL_CFG_OLD_SCALE "scale"

/* resolution='s last line as a choice; with none that is one, scale='s from
 * before it (nv2a_scale_of_old), so a player keeps the picture they had, or
 * a sharper one; and with neither, the engine's default. *from says which,
 * for the log. Read once, as the renderer starts (res_start). */
int sdl_res_pref(const char **from)
{
    char path[1024], line[1200];
    size_t rl = strlen(SDL_CFG_RES), ol = strlen(SDL_CFG_OLD_SCALE);
    int res = -1, old = -1;
    FILE *f;
    sdl_cfg_path(path, sizeof path);
    if (path[0] && (f = fopen(path, "r"))) {
        while (fgets(line, sizeof line, f)) {
            if (!strncmp(line, SDL_CFG_RES, rl) && line[rl] == '=')
                res = nv2a_scale_parse(line + rl + 1);
            else if (!strncmp(line, SDL_CFG_OLD_SCALE, ol) && line[ol] == '=')
                old = nv2a_scale_of_old(line + ol + 1);
        }
        fclose(f);
    }
    if (res >= 0) { *from = "the settings"; return res; }
    if (old >= 0) { *from = "the settings' scale=, from before resolution="; return old; }
    *from = "the engine's default";
    return NV2A_SCALE_DEFAULT;
}

#if defined(XBOXRECOMP_MENU)
/* The in-game menu's Display rows (menu.h): the switches F11, F10 and F9
 * are, so each setting still lives here, once, and is saved as before. */
int  sdl_is_fullscreen(void) { return (SDL_GetWindowFlags(nv2a_window()) & SDL_WINDOW_FULLSCREEN_DESKTOP) != 0; }

/* Display > Resolution and F9's box: the choice asked for, which the next
 * flip takes (res_take), and a choice asked for and kept. Match screen
 * looks at the display the window is on first, as Aspect ratio's does. */
static int sdl_res_now(void)
{
    struct Nv2aDisplayOptions *video = nv2a_display_options();
    gl_lines();                 /* the settings read, if nothing has yet */
    return video->res_want;
}
static void sdl_res_pick(int i)
{
    struct Nv2aDisplayOptions *video = nv2a_display_options();
    if (i < 0 || i >= NV2A_SCALE_CHOICES) return;
    if (i == NV2A_SCALE_MATCH) sdl_wide_display();
    video->res_want = i;
    sdl_cfg_put(SDL_CFG_RES, nv2a_scale_key(i));
}

/* F9's box (menu_sdl.h, xbox_MenuBox): laid out as the SDL message box
 * before it was -- the title, a few short lines with the choice asked for
 * and the frame it makes at the shape drawn now, then a button a choice and
 * Cancel -- in the in-game menu's style, and F9's alone (spriteice, 01:25
 * UTC on 2026-11-21). A choice is taken as the menu's row takes it. */
static const char *sdl_res_text(void)
{
    static char buf[256];
    int c = sdl_res_now();
    uint32_t pw, ph;
    float shape;
    nv2a_wide_raster(NV2A_SCALE_FRAME_W, NV2A_SCALE_FRAME_H, res_lines(c),
                     nv2a_widescreen() ? nv2a_wide_aspect() : NV2A_WIDE_4_3, &pw, &ph, &shape);
    snprintf(buf, sizeof buf,
             "The game is drawn at this height, then fitted to the window.\n"
             "Higher is sharper and asks more of the graphics card.\n"
             "Now: %s (%ux%u).", nv2a_scale_names[c], (unsigned)pw, (unsigned)ph);
    return buf;
}
void sdl_res_box(void)
{
    static const XBOX_MENU_BOX box = {
        .title = "Resolution", .text = sdl_res_text,
        .choices = nv2a_scale_names, .nchoices = NV2A_SCALE_CHOICES,
        .state = sdl_res_now, .pick = sdl_res_pick };
    xbox_MenuBox(&box);
}

/* Display > Aspect ratio: 4:3 is widescreen off, as F10 turns it off; any
 * other is widescreen on at that shape, kept as aspect= (with widescreen=,
 * as F10 keeps it). At once, the window taking the shape. */
static int sdl_aspect_now(void)
{
    return nv2a_widescreen() ? nv2a_wide_shape() : NV2A_WIDE_SHAPE_4_3;
}
static void sdl_aspect_pick(int i)
{
    int on = i != NV2A_WIDE_SHAPE_4_3;
    if (i < 0 || i >= NV2A_WIDE_SHAPES) return;
    if (on) {
        if (i == NV2A_WIDE_SHAPE_MATCH) sdl_wide_display();
        nv2a_set_wide_shape(i);
        sdl_cfg_put(SDL_CFG_ASPECT, nv2a_wide_shape_key(i));
    }
    nv2a_set_widescreen(on);
    sdl_cfg_set("widescreen", on);
    sdl_wide_window();
}

/* F10: 4:3, and Match screen from 4:3 (nv2a_wide_f10), each as Display >
 * Aspect ratio picks it, and kept as it keeps it. */
void sdl_toggle_widescreen(void)
{
    sdl_aspect_pick(nv2a_wide_f10(sdl_aspect_now()));
}

/* File > Restart (src/menu/menu_window.cpp): the game started again as it
 * is, for what waits for the next start, such as Developer's switches. */
void nv_window_restart(void);
void nv_window_restart(void)
{
    if (!recomp_restart_self) return;
    recomp_log(RL_INFO, WIN, " restart chosen; restarting\n");
    sdl_restart(sdl_is_fullscreen());
}

/* File > Presets > Reset (src/menu/menu_window.cpp): the game started again at
 * every setting's default, full screen as a new install starts. The new
 * start is told by SDL_RESET_ENV, as it is told full screen, and clears the
 * settings before anything reads one (nv_window_reset_at_start, which
 * port/main.c calls first). Not offered where the game can't start itself
 * again. */
#define SDL_RESET_ENV "RECOMP_RESET_SETTINGS"
static void sdl_reset_env(const char *v)
{
#if defined(_WIN32)
    _putenv_s(SDL_RESET_ENV, v);
#else
    setenv(SDL_RESET_ENV, v, 1);
#endif
}
void nv_window_reset(void);
void nv_window_reset(void)
{
    if (!recomp_restart_self) return;
    recomp_log(RL_INFO, WIN, " reset chosen; restarting at the defaults\n");
    sdl_reset_env("1");
    sdl_restart(SDL_CFG_FULLSCREEN_DEFAULT);
    sdl_reset_env("");          /* it couldn't: no reset at a later restart */
}
void nv_window_reset_at_start(void);
void nv_window_reset_at_start(void)
{
    const char *e = sw_text(SW_RECOMP_RESET_SETTINGS);   /* SDL_RESET_ENV */
    if (!e || strcmp(e, "1")) return;
    sdl_reset_env("");          /* this start's alone, not File > Restart's after it */
    nv_window_settings_reset();
}

/* Display > HUD (nv2a_hud_scale.h), a submenu right under Aspect ratio
 * (spriteice, 12 November 2026: "can we have HUD scaling as it's own submenu
 * under aspect ratio", at 09:37 UTC, and its name on the card at 09:43 UTC,
 * "HUD"): HUD scale, the HUD's pieces at 0.5x to 1.5x their size, a tenth a
 * step with - and + as Input's free camera sensitivity has, kept as
 * hudscale= (0.5 to 1.5); then Disable HUD, which draws none of them, kept
 * as hudoff= (1, or 0). Each is taken by the next piece drawn. Draw
 * distance's rows go under the submenu (port/draw_distance.c). */
#define SDL_HUD_GROUP "HUD"
static double sdl_hud_scale(void) {
    struct Nv2aDisplayOptions *video = nv2a_display_options();
    return video->hud_tenths / 10.0;
}
static void sdl_hud_scale_set(double v)
{
    struct Nv2aDisplayOptions *video = nv2a_display_options();
    char key[16];
    int t = nv2a_hud_parse(v);
    if (t < 0) return;
    video->hud_tenths = t;
    recomp_log_i(RL_INFO, HUD, " HUD scale %.1fx (the menu)\n", t / 10.0);
    snprintf(key, sizeof key, "%g", t / 10.0);
    sdl_cfg_put("hudscale", key);
}
static int  sdl_hud_off(void)
{
    struct Nv2aDisplayOptions *video = nv2a_display_options();
    return video->hud_off;
}
static void sdl_hud_off_flip(void)
{
    struct Nv2aDisplayOptions *video = nv2a_display_options();
    video->hud_off = !video->hud_off;
    recomp_log_i(RL_INFO, HUD, " HUD %s (the menu)\n", video->hud_off ? "disabled" : "shown");
    sdl_cfg_set("hudoff", video->hud_off);
}

void sdl_menu_display(void)
{
    /* Fullscreen, Resolution, Aspect ratio, then the HUD submenu
     * (spriteice, 12 November 2026: "Render scale up", on the card at 06:19
     * UTC, and the submenu under Aspect ratio, at 09:37 UTC; Render scale
     * became Resolution, applied at once, on 21 November 2026). The presets
     * (File > Presets) set every row: full screen in each, as the console
     * filled the TV and a new install starts; Xbox is the console's 4:3 at
     * its 640x480, and the others Match screen (spriteice, 01:29 UTC on
     * 2026-11-21: "For Xbox mode, "Default" is the default, For JSRF-PC
     * defaults and Max quality, "Match Screen" is default."; and Performance
     * too, 2026-11-23). */
    const XBOX_MENU_ITEM fullscreen = {
        .menu = XBOX_MENU_DISPLAY, .kind = XBOX_ITEM_TOGGLE, .label = "Fullscreen",
        .state = sdl_is_fullscreen, .run = sdl_choose_fullscreen,
        .presets = XBOX_PRESETS_SET,
        .preset = { 1, 1, SDL_CFG_FULLSCREEN_DEFAULT, SDL_CFG_FULLSCREEN_DEFAULT, SDL_CFG_FULLSCREEN_DEFAULT },
        .hint = "The window becomes fullscreen." };
    const XBOX_MENU_ITEM res = {
        .menu = XBOX_MENU_DISPLAY, .kind = XBOX_ITEM_CHOICE, .label = "Resolution",
        .state = sdl_res_now, .pick = sdl_res_pick,
        .choices = nv2a_scale_names, .nchoices = NV2A_SCALE_CHOICES,
        .presets = XBOX_PRESETS_SET,
        .preset = { NV2A_SCALE_XBOX, NV2A_SCALE_MATCH, NV2A_SCALE_DEFAULT, NV2A_SCALE_DEFAULT, NV2A_SCALE_DEFAULT },
        .hint = "Sets the height the game is drawn at. GPU heavy." };
    const XBOX_MENU_ITEM rows[] = {
        { .menu = XBOX_MENU_DISPLAY, .kind = XBOX_ITEM_CHOICE, .label = "Aspect ratio",
          .state = sdl_aspect_now, .pick = sdl_aspect_pick,
          .choices = nv2a_wide_shape_names, .nchoices = NV2A_WIDE_SHAPES,
          .presets = XBOX_PRESETS_SET,
          .preset = { NV2A_WIDE_SHAPE_4_3, NV2A_WIDE_SHAPE_MATCH, SDL_CFG_SHAPE_DEFAULT, SDL_CFG_SHAPE_DEFAULT,
                      SDL_CFG_SHAPE_DEFAULT },
          .hint = "Adjusts the aspect ratio. Menus, HUD, and effects adjust to match." },
        { .menu = XBOX_MENU_DISPLAY, .kind = XBOX_ITEM_GROUP, .label = SDL_HUD_GROUP,
          .hint = "Resizes the HUD or turns it off." },
        /* The HUD at its own size, and shown, in every preset. */
        { .menu = XBOX_MENU_DISPLAY, .kind = XBOX_ITEM_NUMBER, .label = "HUD scale",
          .group = SDL_HUD_GROUP, .value = sdl_hud_scale, .set = sdl_hud_scale_set,
          .min = NV2A_HUD_SCALE_MIN, .max = NV2A_HUD_SCALE_MAX, .step = NV2A_HUD_SCALE_STEP,
          .format = "%.1fx", .presets = XBOX_PRESETS_SET,
          .preset = { NV2A_HUD_SCALE_DEFAULT, 0.8, NV2A_HUD_SCALE_DEFAULT, NV2A_HUD_SCALE_DEFAULT,
                      NV2A_HUD_SCALE_DEFAULT },
          .hint = "Resizes the HUD from 0.5x to 1.5x." },
        { .menu = XBOX_MENU_DISPLAY, .kind = XBOX_ITEM_TOGGLE, .label = "Disable HUD",
          .group = SDL_HUD_GROUP, .state = sdl_hud_off, .run = sdl_hud_off_flip,
          .presets = XBOX_PRESETS_SET, .preset = { 0, 0, 0, 0, 0 },
          .hint = "Hides the HUD." },
    };
    /* Display's submenu, at its foot whatever is added later (menu.h,
     * last), for rows from elsewhere: Enhancements. Then Gameplay's, for
     * rows from elsewhere too, added here so they keep their order
     * whichever module adds its rows first: Skips, at the top (spriteice,
     * 11:52 UTC on 2026-11-15: "The "Skips" sub menu from display will also
     * move here, to go at the top"), then Graffiti, for
     * port/random_graffiti_menu.c's rows (spriteice, 28 November 2026:
     * "order graffiti above graffiti souls"), then Graffiti souls. */
    static const XBOX_MENU_ITEM groups[] = {
        { .menu = XBOX_MENU_DISPLAY, .kind = XBOX_ITEM_GROUP, .label = XBOX_GROUP_ENHANCEMENTS, .last = 1,
          .hint = "Improves the game beyond the original Xbox version." },
        { .menu = XBOX_MENU_GAMEPLAY, .kind = XBOX_ITEM_GROUP, .label = XBOX_GROUP_SKIPS,
          .hint = "Time-saving skips." },
        { .menu = XBOX_MENU_GAMEPLAY, .kind = XBOX_ITEM_GROUP, .label = XBOX_GROUP_GRAFFITI,
          .hint = "Sets random graffiti, its designs and when they change." },
        { .menu = XBOX_MENU_GAMEPLAY, .kind = XBOX_ITEM_GROUP, .label = XBOX_GROUP_SOULS,
          .hint = "Helps with the graffiti soul challenges." },
    };
    xbox_MenuAdd(&fullscreen, 1);
    xbox_MenuAdd(&res, 1);
    xbox_MenuAdd(rows, (int)(sizeof rows / sizeof rows[0]));
    xbox_MenuAdd(groups, (int)(sizeof groups / sizeof groups[0]));
}

/* Graphics > Anti-aliasing (MSAA): none, then each count the device can draw
 * with, taken at the next flip and kept as msaa= (0 for none), as F10 keeps
 * widescreen=. Added once the device is up (gfx_init), the last of the
 * rows, after SMAA's, which it can be used with. */
static const char *const sdl_msaa_names[] = { "Off", "2x", "4x", "8x" };
#define SDL_MSAA_N ((int)(sizeof sdl_msaa_names / sizeof sdl_msaa_names[0]))
/* The choice for a count of samples: the most at or below it. */
static int sdl_msaa_index(int samples)
{
    int i = 0;
    while (i + 1 < SDL_MSAA_N && (2 << i) <= samples) i++;
    return i;
}
static int sdl_msaa_now(void)
{
    struct Nv2aDisplayOptions *video = nv2a_display_options();
    return sdl_msaa_index(video->msaa_want);
}
static void sdl_msaa_pick(int i)
{
    struct Nv2aDisplayOptions *video = nv2a_display_options();
    video->msaa_want = 1 << i;
    sdl_cfg_set("msaa", i ? 1 << i : 0);
}
void sdl_menu_msaa(void)
{
    struct Nv2aDisplayOptions *video = nv2a_display_options();
    int n = 1;
    while (n < SDL_MSAA_N && (1 << n) <= video->msaa_max) n++;
    if (n > 1) {
        const XBOX_MENU_ITEM row = {
            .menu = XBOX_MENU_GRAPHICS, .kind = XBOX_ITEM_CHOICE, .label = "Anti-aliasing (MSAA)",
            .state = sdl_msaa_now, .pick = sdl_msaa_pick, .choices = sdl_msaa_names, .nchoices = n,
            .presets = XBOX_PRESETS_SET,
            .preset = { sdl_msaa_index(MSAA_DEFAULT), sdl_msaa_index(4), sdl_msaa_index(MSAA_DEFAULT),
                        sdl_msaa_index(MSAA_BALANCED), XBOX_PRESET_MOST },
            .hint = "Smooths jagged edges, more effective than SMAA. GPU heavy." };
        xbox_MenuAdd(&row, 1);
    }
}

/* Graphics > Anti-aliasing (SMAA): taken at the next flip and kept as smaa=,
 * as F10 keeps widescreen=. Added once the device is up (gfx_init), after
 * Anisotropic filtering's row, where the backend has it. */
static int  sdl_smaa_on(void)   {
    struct Nv2aDisplayOptions *video = nv2a_display_options();
    return video->smaa_want;
}
static void sdl_smaa_flip(void)
{
    struct Nv2aDisplayOptions *video = nv2a_display_options();
    video->smaa_want = !video->smaa_want;
    sdl_cfg_set("smaa", video->smaa_want);
}
void sdl_menu_smaa(void)
{
    const Nv2aGfx *gfx = nv2a_gl_device();
    const XBOX_MENU_ITEM row = {
        .menu = XBOX_MENU_GRAPHICS, .kind = XBOX_ITEM_TOGGLE, .label = "Anti-aliasing (SMAA)",
        .state = sdl_smaa_on, .run = sdl_smaa_flip,
        /* File > Presets: off in Xbox, in Performance, as the default is,
         * and in Balanced, which has MSAA in its place (spriteice,
         * 2026-11-23). */
        .presets = XBOX_PRESETS_SET, .preset = { 0, 0, SMAA_DEFAULT, 0, 1 },
        .hint = "Smooths some jagged edges, less effective than MSAA. Light on the GPU." };
    if (gfx->target_smaa) xbox_MenuAdd(&row, 1);
}

/* Graphics > Anisotropic filtering: none, then each level the device can
 * sample with, taken at the next flip and kept as aniso= (0 for none), as
 * F10 keeps widescreen=. Added once the device is up (aniso_start), after
 * Shader cache's row. */
static const char *const sdl_aniso_names[] = { "Off", "2x", "4x", "8x", "16x" };
#define SDL_ANISO_N ((int)(sizeof sdl_aniso_names / sizeof sdl_aniso_names[0]))
/* The choice for a count of samples: the most at or below it. */
static int sdl_aniso_index(int samples)
{
    int i = 0;
    while (i + 1 < SDL_ANISO_N && (2 << i) <= samples) i++;
    return i;
}
static int sdl_aniso_now(void)
{
    struct Nv2aTextureOptions *tex_opts = nv2a_texture_options();
    return sdl_aniso_index(tex_opts->aniso_want);
}
static void sdl_aniso_pick(int i)
{
    struct Nv2aTextureOptions *tex_opts = nv2a_texture_options();
    tex_opts->aniso_want = 1 << i;
    sdl_cfg_set("aniso", i ? 1 << i : 0);
}
void sdl_menu_aniso(void)
{
    const Nv2aGfx *gfx = nv2a_gl_device();
    int n = 1;
    while (n < SDL_ANISO_N && (1 << n) <= gfx->aniso_max()) n++;
    if (n > 1) {
        const XBOX_MENU_ITEM row = {
            .menu = XBOX_MENU_GRAPHICS, .kind = XBOX_ITEM_CHOICE, .label = "Anisotropic filtering",
            .state = sdl_aniso_now, .pick = sdl_aniso_pick, .choices = sdl_aniso_names, .nchoices = n,
            .presets = XBOX_PRESETS_SET,
            .preset = { sdl_aniso_index(ANISO_NONE), sdl_aniso_index(16), sdl_aniso_index(ANISO_DEFAULT),
                        sdl_aniso_index(ANISO_BALANCED), XBOX_PRESET_MOST },
            .hint = "Keeps textures sharp when seen at an angle. Light on the GPU." };
        xbox_MenuAdd(&row, 1);
    }
}

/* Display > Enhancements > See through fix (nv2a_seethru.h): taken at the
 * next draw and kept as seethru=. Added once the device is up (seethru_start),
 * after Music info in pause, added at the start. */
static void sdl_seethru_flip(void)
{
    nv2a_seethru_set(!nv2a_seethru_on());
    recomp_log_i(RL_INFO, SEETHRU, " see through fix %s (the menu)\n", nv2a_seethru_on() ? "on" : "off");
    sdl_cfg_set("seethru", nv2a_seethru_on());
}
void sdl_menu_seethru(void)
{
    const XBOX_MENU_ITEM row = {
        .menu = XBOX_MENU_DISPLAY, .kind = XBOX_ITEM_TOGGLE, .label = "See through fix",
        .state = nv2a_seethru_on, .run = sdl_seethru_flip, .group = XBOX_GROUP_ENHANCEMENTS,
        /* File > Presets: off in Xbox, as on the Xbox. */
        .presets = XBOX_PRESETS_SET, .preset = { 0, 1, NV2A_SEE_DEFAULT, NV2A_SEE_DEFAULT, NV2A_SEE_DEFAULT },
        .hint = "See characters and dynamic world objects through glass and water." };
    xbox_MenuAdd(&row, 1);
}

/* Graphics > Upscaling, a submenu at Graphics' foot whatever is added later
 * (menu.h, last), with its first row, Menus and HUD (2D upscaling): Off, 2x,
 * 4x or 8x, taken at the next flip and kept as upscale_2d= (0, 2, 4 or 8),
 * as F10 keeps widescreen=. Added once the device is up (gfx_init), after
 * the anti-aliasing rows and before Textures, where the backend can make the
 * copies. */
static const char *const sdl_up_names[NV2A_UP_CHOICES] = { "Off", "2x", "4x", "8x" };
static int  sdl_up_now(void)   {
    struct Nv2aTextureOptions *tex_opts = nv2a_texture_options();
    return nv2a_up_choice(tex_opts->up_want);
}
static void sdl_up_pick(int i)
{
    struct Nv2aTextureOptions *tex_opts = nv2a_texture_options();
    tex_opts->up_want = nv2a_up_choice_factor(i);
    sdl_cfg_set("upscale_2d", tex_opts->up_want);
}
void sdl_menu_up(void)
{
    const Nv2aGfx *gfx = nv2a_gl_device();
    /* The presets (File > Presets): off in Xbox, 4x in Performance and
     * Balanced, and 8x in Quality. */
    const XBOX_MENU_ITEM rows[] = {
        { .menu = XBOX_MENU_GRAPHICS, .kind = XBOX_ITEM_GROUP, .label = XBOX_GROUP_UPSCALING, .last = 1,
          .hint = "Sharpens textures subtly with Super-xBR. Can cause minor hitching." },
        { .menu = XBOX_MENU_GRAPHICS, .kind = XBOX_ITEM_CHOICE, .label = "Menus and HUD",
          .state = sdl_up_now, .pick = sdl_up_pick, .choices = sdl_up_names,
          .nchoices = NV2A_UP_CHOICES,
          .presets = XBOX_PRESETS_SET,
          .preset = { nv2a_up_choice(0), nv2a_up_choice(8), nv2a_up_choice(NV2A_UP_DEFAULT),
                      nv2a_up_choice(NV2A_UP_DEFAULT), nv2a_up_choice(8) },
          .group = XBOX_GROUP_UPSCALING,
          .hint = "Sharpens menus, text and the HUD at higher resolutions." },
    };
    if (gfx->tex_upscale) xbox_MenuAdd(rows, (int)(sizeof rows / sizeof rows[0]));
}

/* Graphics > Upscaling > Buttons (buttons upscaling): Off, 2x, 4x or 8x,
 * taken at the next flip and kept as upscale_buttons= (0, 2, 4 or 8). Added
 * after Menus and HUD (gfx_init), so it is the submenu's row below it. */
static int  sdl_upb_now(void)   {
    struct Nv2aTextureOptions *tex_opts = nv2a_texture_options();
    return nv2a_up_choice(tex_opts->upb_want);
}
static void sdl_upb_pick(int i)
{
    struct Nv2aTextureOptions *tex_opts = nv2a_texture_options();
    tex_opts->upb_want = nv2a_up_choice_factor(i);
    sdl_cfg_set("upscale_buttons", tex_opts->upb_want);
}
void sdl_menu_upb(void)
{
    const Nv2aGfx *gfx = nv2a_gl_device();
    /* The presets (File > Presets): off in Xbox, Performance and Balanced,
     * and 8x in Quality. */
    const XBOX_MENU_ITEM row = {
        .menu = XBOX_MENU_GRAPHICS, .kind = XBOX_ITEM_CHOICE, .label = "Buttons",
        .state = sdl_upb_now, .pick = sdl_upb_pick, .choices = sdl_up_names,
        .nchoices = NV2A_UP_CHOICES,
        .presets = XBOX_PRESETS_SET,
        .preset = { nv2a_up_choice(0), nv2a_up_choice(0), nv2a_up_choice(NV2A_UPB_DEFAULT),
                    nv2a_up_choice(NV2A_UPB_DEFAULT), nv2a_up_choice(8) },
        .group = XBOX_GROUP_UPSCALING,
        .hint = "Smooths the button prompts' pictures with Super-xBR." };
    if (gfx->tex_upscale) xbox_MenuAdd(&row, 1);
}

/* Graphics > Upscaling > Textures (3D upscaling): Off, 2x, 4x or 8x, taken
 * at the next flip and kept as upscale_3d= (0, 2, 4 or 8). Added after
 * Buttons (gfx_init), so it is the submenu's row below it. */
static int  sdl_up3_now(void)   {
    struct Nv2aTextureOptions *tex_opts = nv2a_texture_options();
    return nv2a_up_choice(tex_opts->up3_want);
}
static void sdl_up3_pick(int i)
{
    struct Nv2aTextureOptions *tex_opts = nv2a_texture_options();
    tex_opts->up3_want = nv2a_up_choice_factor(i);
    sdl_cfg_set("upscale_3d", tex_opts->up3_want);
}
void sdl_menu_up3(void)
{
    const Nv2aGfx *gfx = nv2a_gl_device();
    /* The presets (File > Presets): off in Xbox and, as the default is, in
     * Performance, 4x in Balanced, and 8x in Quality. */
    const XBOX_MENU_ITEM row = {
        .menu = XBOX_MENU_GRAPHICS, .kind = XBOX_ITEM_CHOICE, .label = "Textures",
        .state = sdl_up3_now, .pick = sdl_up3_pick, .choices = sdl_up_names,
        .nchoices = NV2A_UP_CHOICES,
        .presets = XBOX_PRESETS_SET,
        .preset = { nv2a_up_choice(0), nv2a_up_choice(8), nv2a_up_choice(NV2A_UP3_DEFAULT),
                    nv2a_up_choice(NV2A_UP3_BALANCED), nv2a_up_choice(8) },
        .group = XBOX_GROUP_UPSCALING,
        .hint = "Sharpens textures in the 3D world at higher resolutions." };
    if (gfx->tex_upscale) xbox_MenuAdd(&row, 1);
}

/* Graphics > Upscaling > Graffiti (graffiti upscaling): Off, 2x, 4x or 8x,
 * taken at the next flip and kept as upscale_graffiti= (0, 2, 4 or 8). Added
 * after Textures (gfx_init), so it is the submenu's row below it. */
static int  sdl_upg_now(void)   {
    struct Nv2aTextureOptions *tex_opts = nv2a_texture_options();
    return nv2a_up_choice(tex_opts->upg_want);
}
static void sdl_upg_pick(int i)
{
    struct Nv2aTextureOptions *tex_opts = nv2a_texture_options();
    tex_opts->upg_want = nv2a_up_choice_factor(i);
    sdl_cfg_set("upscale_graffiti", tex_opts->upg_want);
}
void sdl_menu_upg(void)
{
    const Nv2aGfx *gfx = nv2a_gl_device();
    /* The presets (File > Presets): off in Xbox and, as the default is, in
     * Performance, 4x in Balanced, and 8x in Quality. */
    const XBOX_MENU_ITEM row = {
        .menu = XBOX_MENU_GRAPHICS, .kind = XBOX_ITEM_CHOICE, .label = "Graffiti",
        .state = sdl_upg_now, .pick = sdl_upg_pick, .choices = sdl_up_names,
        .nchoices = NV2A_UP_CHOICES,
        .presets = XBOX_PRESETS_SET,
        .preset = { nv2a_up_choice(0), nv2a_up_choice(4), nv2a_up_choice(NV2A_UPG_DEFAULT),
                    nv2a_up_choice(NV2A_UPG_BALANCED), nv2a_up_choice(8) },
        .group = XBOX_GROUP_UPSCALING,
        .hint = "Sharpens the graffiti tags at higher resolutions." };
    if (gfx->tex_upscale) xbox_MenuAdd(&row, 1);
}

/* Graphics > Upscaling > Sharpness: Soft, Normal or Sharp, for the three
 * rows' copies, taken at the next flip and kept as upscale_sharpness= (0, 1
 * or 2). Added after Graffiti (gfx_init), so it is the submenu's row below it. */
static int  sdl_up_sharp_now(void)   {
    struct Nv2aTextureOptions *tex_opts = nv2a_texture_options();
    return nv2a_up_sharp(tex_opts->up_sharp_want);
}
static void sdl_up_sharp_pick(int i)
{
    struct Nv2aTextureOptions *tex_opts = nv2a_texture_options();
    tex_opts->up_sharp_want = nv2a_up_sharp(i);
    sdl_cfg_set("upscale_sharpness", tex_opts->up_sharp_want);
}
void sdl_menu_up_sharp(void)
{
    const Nv2aGfx *gfx = nv2a_gl_device();
    /* The presets (File > Presets): Normal in Xbox, Sharp in Modern, and
     * left by the others, as Edge strength and Cleanup are (spriteice, 23
     * November 2026). */
    const XBOX_MENU_ITEM row = {
        .menu = XBOX_MENU_GRAPHICS, .kind = XBOX_ITEM_CHOICE, .label = "Sharpness",
        .state = sdl_up_sharp_now, .pick = sdl_up_sharp_pick, .choices = nv2a_up_sharp_names,
        .nchoices = NV2A_UP_SHARP_CHOICES,
        .presets = XBOX_PRESETS_SET,
        .preset = { NV2A_UP_SHARP_DEFAULT, 2, 0, 0, 0 }, .leave = XBOX_PRESETS_LEVELS,
        .group = XBOX_GROUP_UPSCALING,
        .hint = "How crisp the upscaled edges are." };
    if (gfx->tex_upscale) xbox_MenuAdd(&row, 1);
}

/* Graphics > Upscaling > Edge strength: Soft, Normal or Strong, for the
 * three rows' copies, taken at the next flip and kept as
 * upscale_edge_strength= (0, 1 or 2). Added after Sharpness (gfx_init), so it
 * is the submenu's row below it. */
static int  sdl_up_edge_now(void)   {
    struct Nv2aTextureOptions *tex_opts = nv2a_texture_options();
    return nv2a_up_edge(tex_opts->up_edge_want);
}
static void sdl_up_edge_pick(int i)
{
    struct Nv2aTextureOptions *tex_opts = nv2a_texture_options();
    tex_opts->up_edge_want = nv2a_up_edge(i);
    sdl_cfg_set("upscale_edge_strength", tex_opts->up_edge_want);
}
void sdl_menu_up_edge(void)
{
    const Nv2aGfx *gfx = nv2a_gl_device();
    /* The presets (File > Presets): Normal in Xbox, Strong in Modern, and
     * left by the others. */
    const XBOX_MENU_ITEM row = {
        .menu = XBOX_MENU_GRAPHICS, .kind = XBOX_ITEM_CHOICE, .label = "Edge strength",
        .state = sdl_up_edge_now, .pick = sdl_up_edge_pick, .choices = nv2a_up_edge_names,
        .nchoices = NV2A_UP_EDGE_CHOICES,
        .presets = XBOX_PRESETS_SET,
        .preset = { NV2A_UP_EDGE_DEFAULT, 2, 0, 0, 0 }, .leave = XBOX_PRESETS_LEVELS,
        .group = XBOX_GROUP_UPSCALING,
        .hint = "How faint a diagonal the upscaling follows." };
    if (gfx->tex_upscale) xbox_MenuAdd(&row, 1);
}

/* Graphics > Upscaling > Cleanup: DXT deblock and De-dither, each ticked on
 * or off, for the three rows' copies, taken at the next flip and kept as
 * upscale_deblock= and upscale_dedither= (0 or 1). Added after Edge strength
 * (gfx_init), so it is the submenu's last row. */
static int  sdl_up_clean_now(void)
{
    struct Nv2aTextureOptions *tex_opts = nv2a_texture_options();
    return (int)tex_opts->up_clean_want;
}
static void sdl_up_clean_pick(int i)
{
    struct Nv2aTextureOptions *tex_opts = nv2a_texture_options();
    unsigned bit = i == 0 ? NV2A_UP_DEBLOCK : NV2A_UP_DEDITHER;
    unsigned want = tex_opts->up_clean_want ^ bit;
    tex_opts->up_clean_want = want;
    sdl_cfg_set(i == 0 ? "upscale_deblock" : "upscale_dedither", (want & bit) != 0);
}
void sdl_menu_up_clean(void)
{
    const Nv2aGfx *gfx = nv2a_gl_device();
    /* The presets (File > Presets): both off in Xbox, which has no copies
     * to clean, both on in Modern, and left by the others. */
    const XBOX_MENU_ITEM row = {
        .menu = XBOX_MENU_GRAPHICS, .kind = XBOX_ITEM_TOGGLES, .label = "Cleanup",
        .state = sdl_up_clean_now, .pick = sdl_up_clean_pick, .choices = nv2a_up_clean_names,
        .nchoices = NV2A_UP_CLEANS,
        .presets = XBOX_PRESETS_SET,
        .preset = { 0, NV2A_UP_DEBLOCK | NV2A_UP_DEDITHER, 0, 0, 0 }, .leave = XBOX_PRESETS_LEVELS,
        .group = XBOX_GROUP_UPSCALING,
        .hint = "Cleans upscaled textures slightly." };
    if (gfx->tex_upscale) xbox_MenuAdd(&row, 1);
}
#endif

/* Asked by the input layer (xinput_device.c): does the in-game menu have the
 * controls? 1 open, 0 shut, -1 no menu (and so the pad's Back is the game's).
 * Defined on every SDL build, as nv_window_keys is, so the weak reference
 * there resolves the same way on each platform. */
int nv_window_menu_open(void);
int nv_window_menu_open(void)
{
#if defined(XBOXRECOMP_MENU)
    return xbox_MenuIsOpen();
#else
    return -1;
#endif
}

/* Where a frame goes in a ww x wh window: a widened one (shape, from the
 * raster it was drawn at: nv2a_wide_raster) at that shape, so it fills a
 * window of that shape exactly, and any other at its own (sw x sh). */
void sdl_fit(int sw, int sh, float shape, int ww, int wh, int *dw, int *dh)
{
    if (shape > 0.0f) nv2a_wide_fit(shape, ww, wh, dw, dh);
    else              nv2a_scale_fit(sw, sh, ww, wh, dw, dh);
}

/* The frame, fitted into the window between black bars (sdl_fit). One
 * blit, after halving the frame where it is more than twice the size it is
 * shown at (nv2a_fit.h); every piece of GL state the renderer caches is put
 * back the way it was. 1 once it is swapped, 0 with nothing to show it in. */
int sdl_present(GLuint src_fbo, int sw, int sh, float shape)
{
    static Nv2aFit fit;                 /* this context's: the GPU thread's */
    GLint vp[4], sbox[4], rfb = 0, dfb = 0;
    GLboolean sc = glIsEnabled(GL_SCISSOR_TEST), cm[4];
    int ww = 0, wh = 0, dw, dh;
    if (sw <= 0 || sh <= 0) return 0;
    glGetIntegerv(GL_VIEWPORT, vp);
    glGetIntegerv(GL_SCISSOR_BOX, sbox);
    glGetBooleanv(GL_COLOR_WRITEMASK, cm);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &rfb);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &dfb);
    SDL_GL_GetDrawableSize(nv2a_window(), &ww, &wh);
    if (ww <= 0 || wh <= 0) return 0;
    sdl_fit(sw, sh, shape, ww, wh, &dw, &dh);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glViewport(0, 0, ww, wh);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    nv2a_fit_blit(&fit, src_fbo, sw, sh, 0, (ww - dw) / 2, (wh - dh) / 2, dw, dh);
#if defined(XBOXRECOMP_MENU)
    xbox_MenuDraw();
#endif
    SDL_GL_SwapWindow(nv2a_window());
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)rfb);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)dfb);
    glViewport(vp[0], vp[1], vp[2], vp[3]);
    glScissor(sbox[0], sbox[1], sbox[2], sbox[3]);
    if (sc) glEnable(GL_SCISSOR_TEST);
    glColorMask(cm[0], cm[1], cm[2], cm[3]);
    { static int said;
      if (said < 3) {
          said++;
          recomp_log(RL_INFO, WIN, " presented #%d: %dx%d frame into %dx%d (%dx%d)\n",
                  said, sw, sh, ww, wh, dw, dh);
      } }
    return 1;
}
#endif
