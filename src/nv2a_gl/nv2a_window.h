#ifndef NV2A_WINDOW_H
#define NV2A_WINDOW_H

#include "nv2a_gl_platform.h"

#if defined(NV2A_GL_USE_SDL)
/* Full screen until the player chooses, and fullscreen= keeps their choice. */
#define SDL_CFG_FULLSCREEN_DEFAULT 1
#if defined(XBOXRECOMP_MENU)
void sdl_menu_display(void);
#endif
/* The keyboard and the mouse as a gamepad: which keys, by their place
 * (scancodes, so W A S D on QWERTY is Z Q S D on AZERTY), and which mouse
 * buttons are held, a bit each, for the input layer, whose keyboard layout
 * says what each presses (src/input/input_layout.h, nv_window_keys). Set
 * and cleared here, on the window's thread, and read on the game's.
 * F11 or Alt+Return: full screen. F10: 4:3 or Match screen. F9: resolution.
 * F1: the in-game menu. And the keys the game binds for itself
 * (nv_window_hotkey). None of those reaches the game (nv_window_key_reserved). */
#define NV_MOUSE_BUTTONS 5          /* left, middle, right, back, forward (SDL_BUTTON_LEFT to X2) */

#define NV_KEYS          (SDL_NUM_SCANCODES + NV_MOUSE_BUTTONS)
#define NV_KEY_WORDS     ((NV_KEYS + 31) / 32)

/* The mouse moved: counted while the window holds the pointer for it. The
 * menu takes the mouse as it opens, before the pointer is let go after the
 * events, so a move after F1 in the same pump is the menu's. A finger on a
 * touch screen, as the Ally X's, is no mouse: SDL's moves made from it
 * aren't counted. */
int nv_window_menu_open(void);

/* Display > Resolution and F9's box (nv2a_scale.h): the lines the game is
 * drawn at, asked for on this thread and taken at the next flip (res_take),
 * kept as resolution= ("default", "720", ... "match": nv2a_scale_key). */
#define SDL_CFG_RES "resolution"
void sdl_key(SDL_Scancode sc, int down);
void sdl_mouse_button(Uint8 button, int down);
int sdl_hotkey(SDL_Scancode k);
void sdl_mouse_moved(const SDL_MouseMotionEvent *m);
void sdl_mouse_hold(void);
void sdl_choose_fullscreen(void);
void sdl_wide_display(void);
void sdl_restart(int fs);
void sdl_keys_release(void);
int sdl_res_pref(const char **from);
#if defined(XBOXRECOMP_MENU)
int sdl_is_fullscreen(void);
void sdl_res_box(void);
void sdl_toggle_widescreen(void);
void sdl_menu_msaa(void);
void sdl_menu_smaa(void);
void sdl_menu_aniso(void);
void sdl_menu_seethru(void);
void sdl_menu_up(void);
void sdl_menu_upb(void);
void sdl_menu_up3(void);
void sdl_menu_upg(void);
void sdl_menu_up_sharp(void);
void sdl_menu_up_edge(void);
void sdl_menu_up_clean(void);
#endif
void sdl_fit(int sw, int sh, float shape, int ww, int wh, int *dw, int *dh);
int sdl_present(GLuint src_fbo, int sw, int sh, float shape);
#endif

#endif /* NV2A_WINDOW_H */
