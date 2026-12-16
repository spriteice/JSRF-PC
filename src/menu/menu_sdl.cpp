/*
 * menu_sdl.cpp -- the in-game menu's window side: F1, or Back on a controller
 * (Game Mode on a handheld has no keyboard), open it over the SDL window.
 * Back is the menu's own button: the input layer keeps the pad's Back from
 * the game.
 *
 * The menu's rules have no SDL in them (menu_window.h, menu_window.cpp):
 * what opens and shuts it, which events are its own, a bind row's press,
 * F9's box, the busy box, each frame, and File's rows. This is the window's
 * glue (menu_sdl.h): Dear ImGui with its own SDL2 and OpenGL 3 backends, as
 * they come (third_party/imgui), SDL's events handed to the rules as theirs,
 * and the lock. The frame is built on the GL thread, which owns the window --
 * SDL's mouse and keyboard calls want that thread -- and drawn by whichever
 * thread swaps: the GL thread, or on Windows the presenter, with a context
 * of its own (nv2a_gl.c). One mutex keeps the two out of ImGui at the same
 * time: the rules are called with it held, but for what any thread may ask.
 *
 * Built with -fno-exceptions -fno-rtti -fno-threadsafe-statics, as ImGui is:
 * nothing here may need the C++ runtime library (no new, no STL).
 */
#include "menu_sdl.h"
#include "menu.h"
#include "menu_window.h"
#include "menu_style.h"
#include "imgui.h"
#include "backends/imgui_impl_sdl2.h"
#include "backends/imgui_impl_opengl3.h"
#include "input/input_layout.h"   /* the inputs the rules take, by the input layer's numbers */
#include "platform/recomp_log.h"

/* The GLSL ImGui's shaders are compiled as: the context the window asks for
 * (nv2a_gl.c's gl_init), not ImGui's default guess. */
#if defined(IMGUI_IMPL_OPENGL_ES3)
#  define OV_GLSL "#version 300 es"
#else
#  define OV_GLSL "#version 330 core"
#endif

static SDL_mutex   *g_mu;           /* the window's lock: the rules' calls with it held */
static volatile int g_ready;        /* read by the input layer's thread */

/* ---- the calls from the window (nv2a_gl.c) ------------------------------ */

/* File > Exit (MENU_WINDOW, quit): the window's close button, sdl_pump's
 * SDL_QUIT, which reports and exits. */
static void window_quit(void)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_QUIT;
    SDL_PushEvent(&e);
}

/* Where the game can start itself again: port/main.c's, where it is
 * built; File > Restart and Presets' Reset are offered only then. */
extern "C" void recomp_restart_self(void) __attribute__((weak));

extern "C" int xbox_MenuInit(SDL_Window *window, void *gl_context, const char *about_gpu,
                             const char *about_gl)
{
    MENU_WINDOW w = {};
    SDL_version built, running;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = NULL;              /* nothing written beside the game */
    io.LogFilename = NULL;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    /* The window keeps its own rule for the pointer (hidden in full screen). */
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    io.Fonts->AddFontDefaultVector();   /* the scalable one: menu_window.cpp's scale_to_window */
    menu_style_apply(&ImGui::GetStyle());
    SDL_VERSION(&built);
    SDL_GetVersion(&running);
    w.os = SDL_GetPlatform();
    w.sdl[0] = running.major; w.sdl[1] = running.minor; w.sdl[2] = running.patch;
    w.sdl_built[0] = built.major; w.sdl_built[1] = built.minor; w.sdl_built[2] = built.patch;
    w.video = SDL_GetCurrentVideoDriver();
    w.gpu = about_gpu;
    w.gl = about_gl;
    w.quit = window_quit;
    menu_window_start(&w);
    if (!ImGui_ImplSDL2_InitForOpenGL(window, gl_context) || !ImGui_ImplOpenGL3_Init(OV_GLSL)) {
        recomp_log(RL_INFO, MENU, " Dear ImGui did not start: no in-game menu\n");
        return 0;
    }
    g_mu = SDL_CreateMutex();
    if (!g_mu) return 0;
    {
        XBOX_MENU_ITEM rows[MENU_WINDOW_FILE_ROWS];
        xbox_MenuAdd(rows, menu_window_file_rows(rows, recomp_restart_self ? 1 : 0));
    }
    g_ready = 1;
    recomp_log(RL_INFO, MENU, " in-game menu: F1, or Back on a controller (Dear ImGui %s)\n",
            IMGUI_VERSION);
    return 1;
}

/* SDL's event as the menu takes it (menu_window.h, MENU_WINDOW_EVENT): the
 * input it presses by the input layer's numbers, which are SDL's
 * (xinput_device.c checks them), and only what the rules act on; the rest
 * is MENU_IN_OTHER. */
static MENU_WINDOW_EVENT menu_event(const SDL_Event *ev)
{
    MENU_WINDOW_EVENT e = {};
    switch (ev->type) {
    case SDL_KEYDOWN:
        e.kind = MENU_IN_KEY;
        e.input = ev->key.keysym.scancode;
        e.repeat = ev->key.repeat;
        break;
    case SDL_TEXTINPUT:
        e.kind = MENU_IN_TEXT;
        break;
    case SDL_MOUSEBUTTONDOWN:
        e.kind = MENU_IN_MOUSE;
        e.input = INPUT_KEY_MOUSE + ev->button.button - SDL_BUTTON_LEFT;
        break;
    case SDL_MOUSEWHEEL:
        e.kind = MENU_IN_WHEEL;
        break;
    case SDL_CONTROLLERBUTTONDOWN:
        e.kind = MENU_IN_PAD;
        e.input = ev->cbutton.button;
        e.pad = ev->cbutton.which;
        break;
    case SDL_CONTROLLERAXISMOTION:
        if (ev->caxis.axis != SDL_CONTROLLER_AXIS_TRIGGERLEFT && ev->caxis.axis != SDL_CONTROLLER_AXIS_TRIGGERRIGHT)
            break;
        e.kind = MENU_IN_TRIGGER;
        e.input = ev->caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT ? INPUT_PAD_RTRIGGER : INPUT_PAD_LTRIGGER;
        e.pad = ev->caxis.which;
        e.value = ev->caxis.value;
        break;
    default:
        break;
    }
    return e;
}

extern "C" int xbox_MenuEvent(const SDL_Event *ev)
{
    MENU_WINDOW_EVENT e;
    int r;
    if (!g_ready) return 0;
    e = menu_event(ev);
    SDL_LockMutex(g_mu);
    r = menu_window_event(&e);
    /* Pads plugged in while the menu was shut were not seen: look again. */
    if (r & MENU_EVENT_OPENED) ImGui_ImplSDL2_SetGamepadMode(ImGui_ImplSDL2_GamepadMode_AutoAll);
    if (r & MENU_EVENT_IMGUI) ImGui_ImplSDL2_ProcessEvent(ev);
    SDL_UnlockMutex(g_mu);
    return r & MENU_EVENT_TAKEN;
}

extern "C" void xbox_MenuFrame(void)
{
    if (!g_ready || !menu_window_frame_due()) return;
    SDL_LockMutex(g_mu);
    /* Full screen hides the pointer (nv2a_gl.c), and the menu can switch it:
     * ImGui draws its own then, which shows only once a mouse moves. */
    ImGui::GetIO().MouseDrawCursor = menu_window_up() && SDL_ShowCursor(SDL_QUERY) == SDL_DISABLE;
    ImGui_ImplSDL2_NewFrame();
    menu_window_frame();
    SDL_UnlockMutex(g_mu);
}

extern "C" void xbox_MenuDraw(void)
{
    ImDrawData *dd;
    if (!g_ready || !menu_window_drawn()) return;
    SDL_LockMutex(g_mu);
    dd = ImGui::GetDrawData();
    if (dd) {
        /* The renderer's GL objects are made (the first time) and used here,
         * in the context of the thread that swaps: the GL thread never
         * touches them, so nothing crosses between the two contexts. */
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplOpenGL3_RenderDrawData(dd);
    }
    SDL_UnlockMutex(g_mu);
}

extern "C" void xbox_MenuBusy(const char *what, int done, int total)
{
    menu_window_busy(what, done, total);
}

extern "C" void xbox_MenuBox(const XBOX_MENU_BOX *box)
{
    if (!g_ready) return;
    SDL_LockMutex(g_mu);
    /* Pads plugged in while it was down were not seen: look again, as the
     * menu does as it opens (xbox_MenuEvent). */
    if (menu_window_box(box)) ImGui_ImplSDL2_SetGamepadMode(ImGui_ImplSDL2_GamepadMode_AutoAll);
    SDL_UnlockMutex(g_mu);
}

extern "C" int xbox_MenuIsOpen(void)
{
    return g_ready ? menu_window_up() != 0 : -1;
}
