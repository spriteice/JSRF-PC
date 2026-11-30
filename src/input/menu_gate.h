/* The input layer's side of the in-game menu (src/menu): while it is open
 * the game sees a pad with nothing pressed, and a pad's Back is the menu's
 * whenever there is one. xinput_device.c asks both of each pad it reads.
 * No SDL in it, for tests/menu. */
#ifndef XBOX_MENU_GATE_H
#define XBOX_MENU_GATE_H

#include "xinput_xbox.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The window's nv_window_menu_open (nv2a_window.c), where there is one, is
 * declared weak in menu_gate.c and xinput_device.c, the files that ask it,
 * and not here: a definition that follows a weak declaration is weak too,
 * and llvm-mingw's link can resolve a weak reference to a weak definition
 * in another object as null, as tests/menu's own definition was. */

/* Whether a pad's Back is the game's: only with no menu. */
int pad_back_is_games(void);

/* A pad's state as the game is to see it: nothing while the menu is open,
 * and what was held as it shut unseen until let go. */
void menu_gate(DWORD port, WORD *out, unsigned char analog[8], short axes[4]);

#ifdef __cplusplus
}
#endif

#endif
