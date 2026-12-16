/*
 * menu_window.cpp -- the in-game menu's rules over the game's window, with
 * no SDL in them (menu_window.h): F1 and a pad's Back open and shut it, the
 * events that are its own, a bind row's press, F9's box, the busy box, each
 * frame, and File's rows. The window's glue, menu_sdl.cpp, hands it SDL's
 * events and calls it with the window's lock held, but for what any thread
 * may ask. The menu fades in as it opens and out as it shuts (menu_fade);
 * nothing runs, and nothing is drawn, once it has faded out. The window's
 * own box, F9's (xbox_MenuBox), is drawn the same way, with no menu round
 * it.
 *
 * Built with -fno-exceptions -fno-rtti -fno-threadsafe-statics, as ImGui is:
 * nothing here may need the C++ runtime library (no new, no STL).
 */
#include "menu_window.h"
#include "menu.h"
#include "imgui.h"
#include "input/input_layout.h"   /* the inputs the rules take, by the input layer's numbers */
#include <stdio.h>
#include "platform/recomp_log.h"

/* The menu is sized as the game's own text is: by the window's height
 * against the Xbox's 480 lines. */
#define OV_GAME_LINES 480.0f

static volatile int g_open;         /* read by the input layer's thread: menu_window_up */
static int          g_just_opened;
static float        g_fade;         /* how far in it has faded: menu_fade */
static int          g_pad;          /* a pad's button was the last pressed, not a key */
static volatile int g_shown;        /* the last frame built has the menu in it:
                                     * read by whichever thread swaps */
static float        g_scale;
static ImGuiStyle   g_style;        /* before scaling */
static MENU_WINDOW  g_window;       /* File > About's details, File > Exit's close */
/* xbox_MenuBusy's box: set and built on the GL thread; the total is read by
 * whichever thread swaps, as g_open is. */
static const char  *g_busy_what;
static int          g_busy_done;
static volatile int g_busy_total;
/* xbox_MenuBox's box: put up, built and shut on the GL thread; whether it is
 * up is read by any thread, as g_open is. */
static XBOX_MENU_BOX g_box;
static volatile int  g_box_up;
static int           g_box_just;    /* its first frame is the next */

/* ---- File: About, Presets, Restart, Exit -------------------------------- */

/* The engine's version comes from the port (port/main.c), which is built
 * with it; the runtime is not. */
extern "C" const char *recomp_version(void) __attribute__((weak));

/* File > About, a section at a time: the build, the OS, the graphics card,
 * SDL, OpenGL, Dear ImGui. Every section is written the same way, and so is
 * any added later: its name on a line of its own, then each detail -- the
 * version first, where it has one -- on a line starting with "-", and a blank
 * line between one section and the next (docs/menu-format.md). The window's
 * details are as it said as the menu started (menu_window_start). */
static const char *about_text(void)
{
    static char buf[768];
    snprintf(buf, sizeof buf,
             "JSRF-PC\n"
             "-%s\n\n"
             "%s\n"
             "-Built with %s\n\n"
             "Graphics\n"
             "-%s\n\n"
             "SDL\n"
             "-%u.%u.%u\n"
             "-Built against %u.%u.%u\n"
             "-%s video\n\n"
             "OpenGL\n"
             "-%s\n\n"
             "Dear ImGui\n"
             "-%s",
             recomp_version ? recomp_version() : "dev",
             g_window.os,
#if defined(__GNUC__) && !defined(__clang__)
             "GCC " __VERSION__,        /* GCC's is the bare number; Clang's names it */
#elif defined(__VERSION__)
             __VERSION__,
#else
             "an unknown compiler",
#endif
             g_window.gpu ? g_window.gpu : "unknown",
             g_window.sdl[0], g_window.sdl[1], g_window.sdl[2],
             g_window.sdl_built[0], g_window.sdl_built[1], g_window.sdl_built[2],
             g_window.video ? g_window.video : "no",
             g_window.gl ? g_window.gl : "unknown",
             IMGUI_VERSION);
    return buf;
}

/* The game started again (nv2a_gl.c's sdl_restart): what waits for the next
 * start applies, Developer's switches among them. Not offered where the game
 * cannot start itself again (menu_window_file_rows). */
extern "C" void nv_window_restart(void);
/* File > Presets > Reset: the game started again at every setting's
 * default (nv2a_gl.c's nv_window_reset), where it can start itself again. */
extern "C" void nv_window_reset(void);

/* File > Exit: the window's close button (MENU_WINDOW, quit). */
static void exit_game(void)
{
    if (g_window.quit) g_window.quit();
}

/* File > Presets, a submenu (docs/menu-format.md): a row for each preset,
 * every row the preset sets (menu.h) put at its value, each by its owner's
 * own function (menu_preset_apply), and ticked while the settings are its.
 * Xbox and Modern, gameplay as well as visuals, then a line; Performance,
 * Balanced and Quality, the visuals alone, the heavy ones at their least,
 * between, or at their most; then a line, and Reset (Restart) (spriteice,
 * 23 November 2026). Performance, Balanced and Quality apply at once, with
 * no box, as Display > Resolution does, and set no (Restart) row: Shader
 * cache and Audio effects are left to the player (spriteice's card, 02:00
 * UTC on 2026-11-21). Xbox and Modern also turn Audio effects (Restart) on,
 * as the Xbox's own sound has them (spriteice, 23 November 2026), so each
 * row is a (Restart) row, "Xbox (Restart)" and "Modern (Restart)", which
 * asks first, and OK applies it, keeping Audio effects for the next start,
 * and restarts the game once, as any (Restart) row's OK does
 * (docs/menu-format.md, (Restart)). */
#define FILE_PRESETS "Presets"
static const char *const k_preset_names[] = { "Xbox", "Modern", "Performance", "Balanced", "Quality" };
static_assert(sizeof k_preset_names / sizeof k_preset_names[0] == XBOX_PRESETS, "a name for each preset in menu.h");
/* Each preset's row: its label, and the question a (Restart) row asks. */
static const char *const k_preset_rows[] = {
    "Xbox (Restart)", "Modern (Restart)", "Performance", "Balanced", "Quality" };
static const char *const k_preset_asks[] = {
    "Apply Xbox and restart, losing unsaved progress?", "Apply Modern and restart, losing unsaved progress?",
    NULL, NULL, NULL };
static_assert(sizeof k_preset_rows / sizeof k_preset_rows[0] == XBOX_PRESETS
              && sizeof k_preset_asks / sizeof k_preset_asks[0] == XBOX_PRESETS, "a row for each preset in menu.h");

static void preset_pick(int i)
{
    recomp_log(RL_INFO, MENU, " preset %s chosen\n", k_preset_names[i]);
    /* A (Restart) row the preset set was kept, or its own row asked first:
     * the game starts again (returns only where it can't). */
    if (menu_preset_apply(i) || k_preset_asks[i]) nv_window_restart();
}
/* A preset's row: ticked while it is the one the settings are at, and
 * applied when chosen, ticked or not (nothing then differs). */
template <int P> static int  preset_ticked(void) { return menu_preset_now() == P; }
template <int P> static void preset_chosen(void) { preset_pick(P); }

/* Every field, in order: C++11 has no designated initializers. */
#define FILE_NO_PRESETS XBOX_PRESETS_UNSAID, { 0, 0, 0, 0, 0 }, NULL
#define FILE_NO_BIND    XBOX_BIND_NONE, NULL, NULL, NULL, 0, NULL, NULL   /* takes to tick_presets */
/* A preset's row in File > Presets, by its label and question in
 * k_preset_rows and k_preset_asks. */
#define FILE_PRESET(p, hint) \
    { XBOX_MENU_FILE, XBOX_ITEM_TOGGLE, k_preset_rows[p], preset_ticked<p>, preset_chosen<p>, NULL, NULL, 0, \
      NULL, k_preset_asks[p], NULL, NULL, 0, 0, 0, NULL, 0, NULL, hint, FILE_NO_PRESETS, FILE_PRESETS, NULL, NULL, \
      FILE_NO_BIND }
static const XBOX_MENU_ITEM k_file[] = {
    { XBOX_MENU_FILE, XBOX_ITEM_INFO,      "About", NULL, NULL,      NULL, NULL, 0, about_text, NULL, NULL, NULL, 0, 0, 0, NULL, 0, NULL,
      "Shows the engine version and relevant system details.", FILE_NO_PRESETS, NULL, NULL, NULL, FILE_NO_BIND },
    { XBOX_MENU_FILE, XBOX_ITEM_SEPARATOR, NULL,    NULL, NULL,      NULL, NULL, 0, NULL,       NULL, NULL, NULL, 0, 0, 0, NULL, 0, NULL,
      NULL, FILE_NO_PRESETS, NULL, NULL, NULL, FILE_NO_BIND },
    { XBOX_MENU_FILE, XBOX_ITEM_GROUP,     FILE_PRESETS, NULL, NULL, NULL, NULL, 0, NULL,
      NULL, NULL, NULL, 0, 0, 0, NULL, 0, NULL,
      "Sets many settings at once, or resets them all.", FILE_NO_PRESETS, NULL, NULL, NULL, FILE_NO_BIND },
    /* The hints: what each changes, gameplay and visuals or the visuals
     * alone (spriteice, 23 November 2026). */
    FILE_PRESET(XBOX_PRESET_XBOX,        "Changes gameplay and visuals to the Xbox's: 640x480, 4:3, no extras."),
    FILE_PRESET(XBOX_PRESET_MODERN,      "Changes gameplay and visuals to the author's preferred way to play."),
    { XBOX_MENU_FILE, XBOX_ITEM_SEPARATOR, NULL,    NULL, NULL,      NULL, NULL, 0, NULL,       NULL, NULL, NULL, 0, 0, 0, NULL, 0, NULL,
      NULL, FILE_NO_PRESETS, FILE_PRESETS, NULL, NULL, FILE_NO_BIND },
    FILE_PRESET(XBOX_PRESET_PERFORMANCE, "Changes only visuals, lowering the heavy ones for weaker PCs."),
    FILE_PRESET(XBOX_PRESET_BALANCED,    "Changes only visuals: further and sharper than Performance."),
    FILE_PRESET(XBOX_PRESET_QUALITY,     "Changes only visuals, putting each at its most."),
    { XBOX_MENU_FILE, XBOX_ITEM_SEPARATOR, NULL,    NULL, NULL,      NULL, NULL, 0, NULL,       NULL, NULL, NULL, 0, 0, 0, NULL, 0, NULL,
      NULL, FILE_NO_PRESETS, FILE_PRESETS, NULL, NULL, FILE_NO_BIND },
    { XBOX_MENU_FILE, XBOX_ITEM_ACTION,    "Reset (Restart)", NULL, nv_window_reset, NULL, NULL, 0, NULL,
      "Reset every setting to its default and restart, losing unsaved progress?", NULL, NULL, 0, 0, 0, NULL, 0, NULL,
      "Puts every setting back to its default, then restarts the game.", FILE_NO_PRESETS, FILE_PRESETS, NULL, NULL,
      FILE_NO_BIND },
    { XBOX_MENU_FILE, XBOX_ITEM_SEPARATOR, NULL,    NULL, NULL,      NULL, NULL, 0, NULL,       NULL, NULL, NULL, 0, 0, 0, NULL, 0, NULL,
      NULL, FILE_NO_PRESETS, NULL, NULL, NULL, FILE_NO_BIND },
    { XBOX_MENU_FILE, XBOX_ITEM_ACTION,    "Restart", NULL, nv_window_restart, NULL, NULL, 0, NULL,
      "Restart the game, losing unsaved progress?", NULL, NULL, 0, 0, 0, NULL, 0, NULL,
      "Restarts the game, losing unsaved progress.", FILE_NO_PRESETS, NULL, NULL, NULL, FILE_NO_BIND },
    { XBOX_MENU_FILE, XBOX_ITEM_ACTION,    "Exit",  NULL, exit_game, NULL, NULL, 0, NULL,
      "Close the game, losing unsaved progress?", NULL, NULL, 0, 0, 0, NULL, 0, NULL,
      "Closes the game, losing unsaved progress.", FILE_NO_PRESETS, NULL, NULL, NULL, FILE_NO_BIND },
};
#define FILE_ROWS (int)(sizeof k_file / sizeof k_file[0])
static_assert(FILE_ROWS == MENU_WINDOW_FILE_ROWS, "menu_window.h's count of File's rows");

extern "C" int menu_window_file_rows(XBOX_MENU_ITEM *rows, int restarts)
{
    int n = 0;
    for (int i = 0; i < FILE_ROWS; i++) {
        const XBOX_MENU_ITEM &it = k_file[i];
        int resets_next = it.kind == XBOX_ITEM_SEPARATOR && it.group && i + 1 < FILE_ROWS
                       && k_file[i + 1].run == nv_window_reset;     /* Reset's line */
        int restarting = it.run == nv_window_restart || it.run == nv_window_reset || resets_next;
        if (!restarting || restarts) rows[n++] = it;
    }
    return n;
}

/* ---- opening and closing ------------------------------------------------ */

/* With the window's lock held. */
static void set_open(int on)
{
    ImGuiIO &io = ImGui::GetIO();
    if (on == g_open) return;
    if (on) {
        g_just_opened = 1;
    } else {
        /* What was held when it shut is let go of, not remembered. */
        io.ClearInputKeys();
        io.ClearInputMouse();
    }
    g_open = on;
    recomp_log(RL_INFO, MENU, " %s\n", on ? "open" : "closed");
}

/* With the window's lock held: F9's box shut, what was held let go of, as
 * the menu's is as it shuts; and gone from the next swap, which would draw
 * the last frame built, with the box in it (menu_window_drawn). */
static void box_shut(const char *how)
{
    ImGuiIO &io = ImGui::GetIO();
    io.ClearInputKeys();
    io.ClearInputMouse();
    g_box_up = 0;
    g_shown = 0;
    recomp_log(RL_INFO, MENU, " %s box closed%s\n", g_box.title, how);
}

/* With the window's lock held, between ImGui::NewFrame() and
 * ImGui::Render(): a frame of F9's box, and a choice handed to its pick as it
 * shuts. */
static void box_frame(void)
{
    int r = menu_build_box(&g_box, g_box_just);
    g_box_just = 0;
    if (r == MENU_BOX_UP) return;
    if (r >= 0) {
        recomp_log(RL_INFO, MENU, " %s: %s chosen\n", g_box.title, g_box.choices[r]);
        g_box.pick(r);
    }
    box_shut(r >= 0 ? "" : ", nothing chosen");
}

extern "C" void menu_window_start(const MENU_WINDOW *window)
{
    g_style = ImGui::GetStyle();
    g_window = *window;
}

/* ---- a bind row's press (menu.h, XBOX_ITEM_BIND) ------------------------- */

/* A trigger is pressed past half way, as the input layer presses a button
 * with one (src/input/input_layout.h, INPUT_LAYOUT_DOWN); each pad's two
 * as they were at their last events, by the window's id for the pad, so a
 * press is a trigger going past it, not one held there already. */
#define OV_TRIGGER_DOWN 16384
#define OV_TRIGGER_PADS 8           /* pads told apart: their ids, modulo this */
static unsigned char g_trigger_down[OV_TRIGGER_PADS][2];

/* A trigger's event: 1 when it goes past half way, kept for the next. */
static int trigger_pressed(const MENU_WINDOW_EVENT *e)
{
    unsigned char *was;
    int down;
    was = &g_trigger_down[(unsigned)e->pad % OV_TRIGGER_PADS][e->input == INPUT_PAD_RTRIGGER];
    down = e->value >= OV_TRIGGER_DOWN;
    if (down == *was) return 0;
    *was = (unsigned char)down;
    return down;
}

/* While a bind row waits for a press (menu_bind_waiting): the next it takes,
 * handed to it, and the pad's Back or F1 handing it none (menu_bind_none).
 * 1: the event was the wait's, and neither the menu nor the game sees it:
 * every pad button, and every key and mouse button while it waits for
 * keys. While it waits for a pad, the keys and the mouse are the box's, as
 * any box's are: Esc cancels it there (menu_build). */
static int bind_event(const MENU_WINDOW_EVENT *e, int takes, int trigger)
{
    switch (e->kind) {
    case MENU_IN_PAD:
        if (e->input == INPUT_PAD_BACK) menu_bind_none();
        else if (takes == XBOX_BIND_PAD) menu_bind_press(e->input);
        return 1;
    case MENU_IN_TRIGGER:
        if (trigger && takes == XBOX_BIND_PAD) menu_bind_press(e->input);
        return 0;
    case MENU_IN_KEY:
        if (e->input == INPUT_KEY_F1) {
            if (!e->repeat) menu_bind_none();
            return 1;
        }
        if (takes != XBOX_BIND_KEYS) return 0;
        if (!e->repeat) menu_bind_press(e->input);
        return 1;
    case MENU_IN_MOUSE:
        if (takes != XBOX_BIND_KEYS) return 0;
        menu_bind_press(e->input);
        return 1;
    default:
        return 0;
    }
}

/* ---- each event (menu_window.h) ----------------------------------------- */

extern "C" int menu_window_event(const MENU_WINDOW_EVENT *e)
{
    int trigger = 0;
    /* Which the player has in hand, for the buttons the menu shows: the
     * last pressed, in the game or the menu. The mouse leaves it be. */
    if (e->kind == MENU_IN_PAD) g_pad = 1;
    else if (e->kind == MENU_IN_KEY) g_pad = 0;
    if (e->kind == MENU_IN_TRIGGER) trigger = trigger_pressed(e);
    if (g_open) {
        int takes = menu_bind_waiting();
        if (takes && bind_event(e, takes, trigger)) return MENU_EVENT_TAKEN;
    }
    /* F9's box: F9, F1 and the pad's Back shut it, with nothing chosen, and
     * don't open the menu. */
    if (g_box_up && ((e->kind == MENU_IN_KEY && !e->repeat
                      && (e->input == INPUT_KEY_F9 || e->input == INPUT_KEY_F1))
                  || (e->kind == MENU_IN_PAD && e->input == INPUT_PAD_BACK))) {
        box_shut(", by its key");
        return MENU_EVENT_TAKEN;
    }
    if ((e->kind == MENU_IN_KEY && e->input == INPUT_KEY_F1 && !e->repeat)
     || (e->kind == MENU_IN_PAD && e->input == INPUT_PAD_BACK)) {
        set_open(!g_open);
        return MENU_EVENT_TAKEN | (g_open ? MENU_EVENT_OPENED : 0);
    }
    if (!g_open && !g_box_up) return 0; /* shut: ImGui sees nothing, queues nothing */
    /* A key or a mouse button let go still reaches the game, so nothing it
     * saw pressed stays held (a mouse button can press a control,
     * src/input/input_layout.h); a key pressed, typed text, clicks and the
     * wheel are the menu's. Closing the window, focus and the rest go on to
     * sdl_pump as before. */
    if (e->kind == MENU_IN_KEY || e->kind == MENU_IN_TEXT
     || e->kind == MENU_IN_MOUSE || e->kind == MENU_IN_WHEEL)
        return MENU_EVENT_IMGUI | MENU_EVENT_TAKEN;
    return MENU_EVENT_IMGUI;
}

/* ---- each frame (menu_window.h) ----------------------------------------- */

static void scale_to_window(void)
{
    float s = ImGui::GetIO().DisplaySize.y / OV_GAME_LINES;
    if (s < 1.0f) s = 1.0f;
    if (s == g_scale) return;
    ImGuiStyle &st = ImGui::GetStyle();
    st = g_style;
    st.ScaleAllSizes(s);
    st.FontScaleMain = s;
    g_scale = s;
}

extern "C" int menu_window_frame_due(void)
{
    if (!g_open && g_fade <= 0.0f && !g_busy_total && !g_box_up) {
        g_shown = 0;                    /* nothing built: nothing drawn again */
        return 0;
    }
    return 1;
}

extern "C" void menu_window_frame(void)
{
    ImGuiIO &io = ImGui::GetIO();
    scale_to_window();
    /* Just opened, the time since the last frame is how long it was shut,
     * with no frames: the fade starts from where it was. F9's box, up only
     * while the menu is shut, puts out at once what is left of its fade,
     * and is drawn whole: the box has the controls from its first frame. */
    if (g_box_up) g_fade = 0.0f;
    else g_fade = menu_fade(g_fade, g_open, g_just_opened ? 0.0f : io.DeltaTime);
    ImGui::GetStyle().Alpha = g_box_up ? 1.0f : g_fade;  /* the menu, its boxes and the dim behind */
    ImGui::NewFrame();
    if (g_box_up) box_frame();
    else if (g_open || g_fade > 0.0f) menu_build(g_just_opened, g_pad);
    g_just_opened = 0;
    if (g_busy_total) {
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 1.0f);    /* not the menu's to fade */
        menu_build_busy(g_busy_what, g_busy_done, g_busy_total);
        ImGui::PopStyleVar();
    }
    ImGui::Render();
    g_shown = g_open || g_fade > 0.0f || g_box_up;
}

/* The menu while it is in the last frame built; the busy box only while it
 * lasts, not once more after it ends (menu_window_busy). */
extern "C" int menu_window_drawn(void)
{
    return g_shown || g_busy_total;
}

extern "C" void menu_window_busy(const char *what, int done, int total)
{
    g_busy_what = what;
    g_busy_done = done;
    g_busy_total = total;
}

extern "C" int menu_window_box(const XBOX_MENU_BOX *box)
{
    if (g_open || g_box_up) return 0;
    g_box = *box;
    g_box_just = 1;
    g_box_up = 1;
    recomp_log(RL_INFO, MENU, " %s box open\n", box->title);
    return 1;
}

extern "C" int menu_window_up(void)
{
    return (g_open ? MENU_WINDOW_OPEN : 0) | (g_box_up ? MENU_WINDOW_BOX : 0);
}
