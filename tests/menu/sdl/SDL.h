/* A stand-in for SDL.h, for tests/menu (run.py puts this folder before the
 * others on the include path): what src/menu/menu_sdl.cpp takes of SDL,
 * with SDL's own numbers for its events, buttons, axes and keys
 * (SDL_events.h, SDL_gamecontroller.h, SDL_scancode.h, SDL_mouse.h), and its
 * calls done here, with no window or SDL, counted where the tests check
 * them. For one translation unit: a test that includes menu_sdl.cpp whole
 * (test_window.cpp, test_file.cpp).
 */
#ifndef MENU_TEST_SDL_H
#define MENU_TEST_SDL_H

#include <string.h>

typedef unsigned char Uint8;
typedef struct SDL_Window SDL_Window;

/* One thread here, so a mutex is only counted: s_held, those held now. */
typedef struct SDL_mutex SDL_mutex;
static int s_held;
static SDL_mutex *SDL_CreateMutex(void) { static int one; return (SDL_mutex *)&one; }
static int SDL_LockMutex(SDL_mutex *)   { s_held++; return 0; }
static int SDL_UnlockMutex(SDL_mutex *) { s_held--; return 0; }

/* The pointer: shown. */
#define SDL_QUERY   (-1)
#define SDL_DISABLE 0
static int SDL_ShowCursor(int) { return 1; }

/* What File > About asks. */
typedef struct { Uint8 major, minor, patch; } SDL_version;
#define SDL_VERSION(v) ((v)->major = 2, (v)->minor = 30, (v)->patch = 12)
static void SDL_GetVersion(SDL_version *v) { SDL_VERSION(v); }
static const char *SDL_GetPlatform(void) { return "Linux"; }
static const char *SDL_GetCurrentVideoDriver(void) { return "x11"; }

/* Events: the fields xbox_MenuEvent reads. */
enum { SDL_QUIT = 0x100, SDL_KEYDOWN = 0x300, SDL_KEYUP, SDL_TEXTINPUT = 0x303,
       SDL_MOUSEBUTTONDOWN = 0x401, SDL_MOUSEBUTTONUP, SDL_MOUSEWHEEL,
       SDL_CONTROLLERAXISMOTION = 0x650, SDL_CONTROLLERBUTTONDOWN, SDL_CONTROLLERBUTTONUP };
enum { SDL_CONTROLLER_BUTTON_A, SDL_CONTROLLER_BUTTON_B, SDL_CONTROLLER_BUTTON_BACK = 4,
       SDL_CONTROLLER_BUTTON_GUIDE, SDL_CONTROLLER_BUTTON_MAX = 21 };
enum { SDL_CONTROLLER_AXIS_LEFTX, SDL_CONTROLLER_AXIS_TRIGGERLEFT = 4, SDL_CONTROLLER_AXIS_TRIGGERRIGHT };
enum { SDL_SCANCODE_J = 13, SDL_SCANCODE_W = 26, SDL_SCANCODE_ESCAPE = 41, SDL_SCANCODE_SPACE = 44,
       SDL_SCANCODE_F1 = 58, SDL_SCANCODE_F9 = 66, SDL_NUM_SCANCODES = 512 };
enum { SDL_BUTTON_LEFT = 1, SDL_BUTTON_RIGHT = 3 };
typedef struct { unsigned type; unsigned char repeat; struct { int scancode; } keysym; } SDL_KeyboardEvent;
typedef struct { unsigned type; int which; unsigned char button; } SDL_ControllerButtonEvent;
typedef struct { unsigned type; int which; unsigned char axis; short value; } SDL_ControllerAxisEvent;
typedef struct { unsigned type; unsigned char button; } SDL_MouseButtonEvent;
typedef union SDL_Event {
    unsigned                  type;
    SDL_KeyboardEvent         key;
    SDL_ControllerButtonEvent cbutton;
    SDL_ControllerAxisEvent   caxis;
    SDL_MouseButtonEvent      button;
    Uint8                     padding[56];
} SDL_Event;
#define SDL_zero(x) memset(&(x), 0, sizeof(x))

/* File > Exit's event: s_quits, the SDL_QUITs pushed. */
static int s_quits;
static int SDL_PushEvent(SDL_Event *e) { s_quits += e->type == SDL_QUIT; return 1; }

#endif
