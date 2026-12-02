/*
 * menu_window.h -- the in-game menu over the game's window, without the
 * window: its rules. F1 and a pad's Back open and shut it; each event is the
 * menu's, Dear ImGui's or the game's; a bind row's box takes the next press;
 * F9's box comes up over the game and goes; the busy box shows while the
 * game waits; each frame fades the menu in or out, scales it to the window
 * and builds it; and File's rows. The window's own side -- SDL's events, the
 * lock, and Dear ImGui's SDL and OpenGL backends -- is menu_sdl.cpp's, which
 * hands each event over as a MENU_WINDOW_EVENT and calls the rest as said
 * below. No SDL in it, for tests/menu.
 *
 * Plain C, as menu.h; built with Dear ImGui's core, as menu.cpp is.
 */
#ifndef XBOX_MENU_WINDOW_H
#define XBOX_MENU_WINDOW_H

#include "menu.h"   /* XBOX_MENU_ITEM, XBOX_MENU_BOX */

#ifdef __cplusplus
extern "C" {
#endif

/* An event, as the window hands it over: what it is, and the input it
 * presses by the input layer's numbers (input/input_layout.h, which are
 * SDL's): a key by its place, INPUT_KEY_*; a mouse button, INPUT_KEY_MOUSE
 * and on; a pad's button, INPUT_PAD_*; or a pad's trigger,
 * INPUT_PAD_LTRIGGER or INPUT_PAD_RTRIGGER. */
typedef enum {
    MENU_IN_OTHER,          /* none the menu acts on: a key or a button let
                             * go, the mouse or a stick moved, the window's
                             * own                                           */
    MENU_IN_KEY,            /* a key pressed: input, and repeat              */
    MENU_IN_TEXT,           /* text typed                                    */
    MENU_IN_MOUSE,          /* a mouse button pressed: input                 */
    MENU_IN_WHEEL,          /* the mouse's wheel turned                      */
    MENU_IN_PAD,            /* a pad's button pressed: input and pad         */
    MENU_IN_TRIGGER         /* a pad's trigger moved: input, pad and value   */
} MENU_IN;

/* The event itself: MENU_WINDOW_EVENT, as MENU_EVENT is a macro of Windows'
 * console header (wincontypes.h), which SDL.h brings in on Windows. */
typedef struct MENU_WINDOW_EVENT {
    MENU_IN kind;
    int     input;          /* the input layer's number for what it presses */
    int     repeat;         /* MENU_IN_KEY: nonzero for a key held, repeating */
    int     pad;            /* which pad, by the window's own id for it      */
    int     value;          /* MENU_IN_TRIGGER: how far it is pressed, 0 to
                             * 32767                                         */
} MENU_WINDOW_EVENT;

/* What became of an event (menu_window_event): these bits, or 0 for the
 * game's alone. */
#define MENU_EVENT_TAKEN  1     /* the menu's: the game must not see it      */
#define MENU_EVENT_IMGUI  2     /* Dear ImGui's: the window hands it to its
                                 * backend                                   */
#define MENU_EVENT_OPENED 4     /* it opened the menu: the window looks again
                                 * for pads plugged in while it was shut     */

/* Each event, before the game's own handling, on the window's thread with
 * its lock held. F1 and a pad's Back are the menu's: they open and shut it,
 * or shut F9's box without opening it. So is a press a bind row's box takes
 * (menu.h, XBOX_ITEM_BIND), with the pad's Back and F1 its none. While the
 * menu or a box is up, Dear ImGui has the rest, and a key or a mouse button
 * pressed, text typed and the wheel are the menu's; what is let go reaches
 * the game too, so nothing it saw pressed stays held. While both are shut,
 * the rest is the game's alone. */
int menu_window_event(const MENU_WINDOW_EVENT *e);

/* The window, as the menu starts over it (menu_window_start): what File >
 * About says of it, and how File > Exit closes it. */
typedef struct MENU_WINDOW {
    const char   *os;               /* the OS, as SDL names it               */
    unsigned char sdl[3];           /* SDL's version: major, minor, patch    */
    unsigned char sdl_built[3];     /* the version it was built against      */
    const char   *video;            /* SDL's video driver, or NULL: none     */
    const char   *gpu;              /* the graphics card, or NULL: unknown   */
    const char   *gl;               /* the OpenGL version, or NULL: unknown  */
    void        (*quit)(void);      /* closes the game, as the window's
                                     * close button does                     */
} MENU_WINDOW;

/* Once, on the window's thread, with Dear ImGui's context made and in the
 * menu's style (menu_style.h): that style kept as it is, as each frame
 * scales it to the window, and the window kept, a copy (its strings are
 * kept, not copied). */
void menu_window_start(const MENU_WINDOW *window);

/* File's rows (About, Presets, Restart and Exit, docs/menu-format.md) into
 * rows, for xbox_MenuAdd, and how many: MENU_WINDOW_FILE_ROWS at most.
 * Restart, and Presets' Reset with the line above it, only where restarts is
 * nonzero: where the game can start itself again. */
#define MENU_WINDOW_FILE_ROWS 14
int menu_window_file_rows(XBOX_MENU_ITEM *rows, int restarts);

/* Whether a frame is to be built: the menu is open or fading, a box is up,
 * or the busy box is. When none is, nothing is drawn again
 * (menu_window_drawn). On the window's thread. */
int menu_window_frame_due(void);

/* One frame, on the window's thread with its lock held, once the window's
 * backend has begun it (the window's size, the time since the last frame,
 * the pointer and the pads): the menu scaled to the window, faded in or out
 * (menu_fade) and built, or F9's box, with the busy box over either; then
 * rendered (ImGui::Render). */
void menu_window_frame(void);

/* Whether the last frame built is to be drawn (ImGui::GetDrawData): the
 * menu or a box is in it, or the busy box lasts. Any thread. */
int menu_window_drawn(void);

/* The busy box (menu_sdl.h, xbox_MenuBusy): what, done of total, from the
 * next frame until total is 0. On the window's thread. */
void menu_window_busy(const char *what, int done, int total);

/* F9's box (menu_sdl.h, xbox_MenuBox), a copy, put up from the next frame,
 * on the window's thread with its lock held: 1, or 0 when the menu or a box
 * is up already. Once it is up, the window looks again for pads, as it does
 * as the menu opens. */
int menu_window_box(const XBOX_MENU_BOX *box);

/* What has the controls: the menu while it is open, MENU_WINDOW_OPEN, or F9's
 * box while it is up, MENU_WINDOW_BOX, never both; 0 while both are shut. Any
 * thread. */
#define MENU_WINDOW_OPEN 1
#define MENU_WINDOW_BOX  2
int menu_window_up(void);

#ifdef __cplusplus
}
#endif

#endif /* XBOX_MENU_WINDOW_H */
