/* The menus: the list menus and the keyboard, music info in pause, the
 * message boxes' and the menus' A and B, the graffiti editor's parts, and the
 * node functions the menus' models draw with. Moved from port/recomp_manual.c
 * as it was. */

#include "overrides.h"
#include "music_info.h"
#include "prompt_buttons.h"
#include "input_prompts.h"
#include "widescreen_menus.h"
#include "widescreen_hud.h"
#include "nv2a_wide.h"

/* ---- list menus and the keyboard -----------------------------------------
 *
 * The game's list menus move their cursor on either input: a new d-pad
 * press moves once (and the menu returns for that frame), and on a later
 * frame a stick that has just crossed its threshold moves once more. On a
 * pad those are two different hands. On the keyboard W/A/S/D drive the
 * d-pad and the left stick together -- the skater only reads the stick, the
 * menus mostly the d-pad -- so every tap moved the cursor twice. In a
 * two-item YES/NO that is no move at all: the save prompt sat on NO, A went
 * back a column, and the game could not be saved from the keyboard.
 *
 * While a d-pad direction is held, these menus now see the stick centred:
 * the d-pad has already said where to go. The pad driver's entries
 * (PAD_TABLE, one for each port and the main pad's copy): PAD_HELD the
 * buttons held, PAD_STICK_X and PAD_STICK_Y the stick. The skater reads the
 * angle and its size (PAD_ANGLE and the word after it), which are left alone.
 * Only the menus that read both inputs are wrapped. */
static void menu_stick_mute(uint32_t saved[PAD_ENTRIES][2], int *mask)
{
    uint8_t *m = (uint8_t *)g_xbox_mem_offset;
    int i;
    *mask = 0;
    for (i = 0; i < (int)PAD_ENTRIES; i++) {
        uint32_t b = PAD_TABLE + PAD_ENTRY_SIZE * (uint32_t)i;
        if (*(uint32_t *)(m + b + PAD_HELD) & PAD_DPAD) {
            saved[i][0] = *(uint32_t *)(m + b + PAD_STICK_X); saved[i][1] = *(uint32_t *)(m + b + PAD_STICK_Y);
            *(uint32_t *)(m + b + PAD_STICK_X) = 0; *(uint32_t *)(m + b + PAD_STICK_Y) = 0;
            *mask |= 1 << i;
        }
    }
}
static void menu_stick_restore(uint32_t saved[PAD_ENTRIES][2], int mask)
{
    uint8_t *m = (uint8_t *)g_xbox_mem_offset;
    int i;
    for (i = 0; i < (int)PAD_ENTRIES; i++)
        if (mask & (1 << i)) {
            uint32_t b = PAD_TABLE + PAD_ENTRY_SIZE * (uint32_t)i;
            *(uint32_t *)(m + b + PAD_STICK_X) = saved[i][0]; *(uint32_t *)(m + b + PAD_STICK_Y) = saved[i][1];
        }
}
#define MENU_NAV_WRAP(va) \
    extern void sub_##va##_gen(void); \
    void sub_##va(void) { uint32_t sv[PAD_ENTRIES][2]; int mk; menu_stick_mute(sv, &mk); \
                          sub_##va##_gen(); menu_stick_restore(sv, mk); }
/* One per line as well as inside the macro: the pipeline's manual_scan finds
 * wrapped functions by these declarations, and emits each body as sub_X_gen
 * only if it sees one. */
extern void sub_00069040_gen(void);
extern void sub_000689A0_gen(void);
extern void sub_00077000_gen(void);
extern void sub_00079740_gen(void);
extern void sub_0007A170_gen(void);
extern void sub_0011B680_gen(void);
extern void sub_000F9C40_gen(void);
extern void sub_000FA070_gen(void);
extern void sub_00074460_gen(void);
extern void sub_0007DAE0_gen(void);
MENU_NAV_WRAP(00069040)   /* save/load menu, active port */
MENU_NAV_WRAP(000689A0)   /* save/load menu, every port */
MENU_NAV_WRAP(00077000)
MENU_NAV_WRAP(00079740)
MENU_NAV_WRAP(0007A170)
MENU_NAV_WRAP(0011B680)
MENU_NAV_WRAP(000F9C40)
MENU_NAV_WRAP(000FA070)
MENU_NAV_WRAP(00074460)
MENU_NAV_WRAP(0007DAE0)

/* ---- music info in pause (music_info.h) --------------------------------------
 * The game has no display of the song that is playing, so a line for it
 * inside its own pause menus is added where those menus draw: each pause
 * menu's draw, below, calls music_info_draw after the menu's own text, on
 * the passes the menu draws on (once a frame). Nothing in these functions,
 * the recompiler or the runtime is wrong: this adds to what the menu draws,
 * with the game's own font call, so the lines get the font, its white and
 * the menu's 2D path, and in widescreen go to the left edge with CHANGE MAP
 * (the font call's override, while the menu's marks are open). A mix's play
 * position is ADXT_GetTime's. Both calls are made below the stack the menu
 * left, with MUSIC_SCRATCH bytes under it for ADXT_GetTime's two outputs
 * and the number's text: the guest's code keeps nothing below its stack
 * pointer, and the font call turns the text into glyphs as it is called.
 * tests/music_info checks the reading, the lookup and the lines; what they
 * look like needs the game, the test build's steps. */
extern void sub_0013A7D0(void);      /* ADXT_GetTime(adxt, int *ncount, int *tscale), cdecl */
void sub_0003D5D0(void);             /* the font call's override, below */
#define MUSIC_GET_TIME     0x0013A7D0u  /* ADXT_GetTime, as its own call's return address */
#define MUSIC_STREET_FONT  0x00112D5Cu  /* the street pause menu's first font call's return */
#define MUSIC_OTHER_FONT   0x00113643u  /* the other pause menu's font call's return */
#define PAUSE_PASS_DRAW    0u           /* the passes a pause menu's draw draws on */
#define PAUSE_PASS_DRAW_8  8u
#define MUSIC_SCRATCH      32u          /* the two outputs, then the number's text */
static void music_info_draw(int menu, uint32_t pass, uint32_t font_ret)
{
    uint8_t *m = (uint8_t *)g_xbox_mem_offset;
    uint32_t esp = g_esp, scratch;
    int32_t time[2] = { 0, 0 };
    MusicNow now;
    MusicLine line[MUSIC_INFO_LINES];
    int song, n, k;
    if (!music_info_on() || (pass != PAUSE_PASS_DRAW && pass != PAUSE_PASS_DRAW_8)) return;
    if (!music_info_now(m, xbox_guest_ram(), &now)) return;
    g_esp -= MUSIC_SCRATCH;
    scratch = g_esp;
    if (music_info_is_mix(now.id)) {
        uint32_t a[3] = { now.player, scratch, scratch + 4 };
        memset(m + scratch, 0, sizeof time);
        guest_call_cdecl(sub_0013A7D0, MUSIC_GET_TIME, 3, a);
        memcpy(time, m + scratch, sizeof time);
    }
    song = music_info_pick(menu, now.id, time[0], time[1], jsrf_now());
    n = song < 0 ? 0 : music_info_lines(m, xbox_guest_ram(), song, line,
                                        (char *)m + scratch + sizeof time,
                                        MUSIC_SCRATCH - sizeof time);
    for (k = 0; k < n; k++) {
        const float f[] = { line[k].x, line[k].y, MUSIC_INFO_SPACING, line[k].scale,
                            line[k].scale };
        uint32_t a[FONT_CALL_ARGS];
        memcpy(&a[0], &f[0], 4);
        memcpy(&a[1], &f[1], 4);
        memcpy(&a[2], &f[2], 4);
        a[3] = MUSIC_INFO_WHITE;
        memcpy(&a[4], &f[3], 4);
        memcpy(&a[5], &f[4], 4);
        a[6] = line[k].text ? line[k].text : scratch + (uint32_t)sizeof time;
        guest_call_cdecl(sub_0003D5D0, font_ret, (int)FONT_CALL_ARGS, a);
    }
    g_esp = esp;
}
/* sub_001129E0: the street pause menu's draw (class 0x1D2A00, slot +0x24,
 * this in ecx; one argument, the pass, ret 4), with the 3D map drawn
 * before it and the ticker after. The music's lines go after its own. */
extern void sub_001129E0_gen(void);
void sub_001129E0(void)
{
    uint32_t pass = GARG(1);
    int began = widescreen_menus_begin((uint8_t *)g_xbox_mem_offset, xbox_guest_ram(), WIDE_MENU_STREET_PAUSE,
                                       g_ecx, nv2a_wide_scene(), jsrf_now());
    sub_001129E0_gen();
    music_info_draw(MUSIC_MENU_STREET, pass, MUSIC_STREET_FONT);
    widescreen_menus_end(began);
}
/* sub_001133A0: the other pause menu's draw, a race's or a mission's (class
 * 0x1D2AA8, slot +0x24, as the street one), with its header drawn after it
 * as its child. The music's lines go after its own. */
extern void sub_001133A0_gen(void);
void sub_001133A0(void)
{
    uint32_t pass = GARG(1);
    int began = widescreen_menus_begin((uint8_t *)g_xbox_mem_offset, xbox_guest_ram(), WIDE_MENU_OTHER_PAUSE,
                                       g_ecx, nv2a_wide_scene(), jsrf_now());
    sub_001133A0_gen();
    music_info_draw(MUSIC_MENU_OTHER, pass, MUSIC_OTHER_FONT);
    widescreen_menus_end(began);
}
/* sub_00115030: the GG notebook's draw (class 0x1D2B68, slot +0x24, this in
 * ecx; one argument, the pass, ret 4), from the street pause menu. Its area
 * name, the map's sign, is drawn after it (sub_000FC370). */
extern void sub_00115030_gen(void);
void sub_00115030(void)
{
    int began = widescreen_menus_begin((uint8_t *)g_xbox_mem_offset, xbox_guest_ram(), WIDE_MENU_NOTEBOOK,
                                       g_ecx, nv2a_wide_scene(), jsrf_now());
    sub_00115030_gen();
    widescreen_menus_end(began);
}
/* sub_00115A40: the draw of the character select that saving a graffiti
 * opens (class 0x1D2BB0, slot +0x24, this in ecx; one argument, the pass,
 * ret 4), which draws on its passes 0 and 8, laid out as the notebook. */
extern void sub_00115A40_gen(void);
void sub_00115A40(void)
{
    int began = widescreen_menus_begin((uint8_t *)g_xbox_mem_offset, xbox_guest_ram(), WIDE_MENU_CHARACTERS,
                                       g_ecx, nv2a_wide_scene(), jsrf_now());
    sub_00115A40_gen();
    widescreen_menus_end(began);
}
/* sub_00111320: the race preview's draw (class 0x1D2788, slot +0xC, this in
 * ecx; one argument, the pass, ret 4; its +0x24 comes back here), shown
 * before every race and chase mission, with its course map, its race's
 * name (a header), its area's name and its ticker drawn after it. */
extern void sub_00111320_gen(void);
void sub_00111320(void)
{
    int began = widescreen_menus_begin((uint8_t *)g_xbox_mem_offset, xbox_guest_ram(), WIDE_MENU_RACE_PREVIEW,
                                       g_ecx, nv2a_wide_scene(), jsrf_now());
    sub_00111320_gen();
    widescreen_menus_end(began);
}
/* sub_00114A80 and sub_001137B0: the pause menus' 3D map's draws, modes 0
 * and 1 (classes 0x1D2B28 and 0x1D2AE8, slot +0x24, this in ecx), in their
 * own viewport and camera, before the menu (widescreen-3b/menus/search-1,
 * section 5). The whole draw goes between marks of its own
 * (widescreen_menus_map), so that the renderer can keep the map off the
 * dark grid at the top and carry its yellow lines out to the wide screen's
 * edges (nv2a_wide_lines); the rest of the map is drawn as it was. */
extern void sub_00114A80_gen(void);
void sub_00114A80(void)
{
    int marked = widescreen_menus_map(0, nv2a_wide_scene())
              && wide_menu_mark(WIDE_MENU_PIECE_MAP, NV2A_WIDE_HUD_LINES);
    sub_00114A80_gen();
    wide_menu_unmark(WIDE_MENU_PIECE_MAP, marked);
}
extern void sub_001137B0_gen(void);
void sub_001137B0(void)
{
    int marked = widescreen_menus_map(1, nv2a_wide_scene())
              && wide_menu_mark(WIDE_MENU_PIECE_MAP, NV2A_WIDE_HUD_LINES);
    sub_001137B0_gen();
    wide_menu_unmark(WIDE_MENU_PIECE_MAP, marked);
}
/* sub_00112470: the race preview's course map's draw (class 0x1D27C8, slot
 * +0xC, this in ecx; it calls sub_00112150, which draws the course, its
 * route, arrow and flag), a child of the race preview drawn after it
 * (widescreen-3b/menus/search-6). Between marks of its own, as the pause
 * map's are, so that the renderer keeps it off the dark grid at the top. */
extern void sub_00112470_gen(void);
void sub_00112470(void)
{
    int marked = widescreen_menus_map(2, nv2a_wide_scene())
              && wide_menu_mark(WIDE_MENU_PIECE_COURSE, NV2A_WIDE_HUD_LINES);
    sub_00112470_gen();
    wide_menu_unmark(WIDE_MENU_PIECE_COURSE, marked);
}
/* sub_00047690: the models' draw (class 0x1CAA8C, slot +0x14, the model in
 * ecx, two arguments it passes on; it pops them), which every 3D model in
 * the game goes through. While a menu draws, a model that is one of its
 * parts is drawn between marks for its side. A model drawn while a part's
 * marks are open is left inside them.
 *
 * The backdrop (WIDE_MENU_EXTEND) is drawn twice, unstretched, where the
 * shape leaves room for a whole step of its grid (nv2a_wide_half_move):
 * first between marks for the screen's left half, through a call of its own
 * with a copy of the arguments, then between marks for the right half, as
 * the caller's own call. The renderer moves each copy out and shows it on
 * its half (nv2a_wide_half_shift); the game's draw is the same both times. */
extern void sub_00047690_gen(void);
#define WIDE_MENU_MODEL_DRAW 0x00047690u  /* the models' draw, as its own call's return address */
static void wide_menu_extend(unsigned piece)
{
    uint32_t args[2];
    int marked = nv2a_wide_half_move(nv2a_wide_squeeze()) > 0.0f
              && wide_menu_mark(piece, NV2A_WIDE_HUD_LEFT_HALF);
    if (!marked) { sub_00047690_gen(); return; }
    memcpy(args, (uint8_t *)g_xbox_mem_offset + g_esp + 4, sizeof args);
    guest_call_cdecl(sub_00047690_gen, WIDE_MENU_MODEL_DRAW, 2, args);
    wide_menu_unmark(piece, marked);
    marked = wide_menu_mark(piece, NV2A_WIDE_HUD_RIGHT_HALF);
    sub_00047690_gen();
    wide_menu_unmark(piece, marked);
}
static void wide_menu_model_draw(void)
{
    static int open;
    unsigned piece;
    int side, marked;
    if (open) { sub_00047690_gen(); return; }
    side = widescreen_menus_part((uint8_t *)g_xbox_mem_offset, xbox_guest_ram(), g_ecx, &piece);
    if (side == NV2A_WIDE_HUD_NONE) {
        /* A plain menu's animated model: its moving rectangles, marked node
         * by node in sub_0005BD80. The animation is the first argument. */
        int sliders = widescreen_menus_sliders_begin((const uint8_t *)g_xbox_mem_offset,
                                                     xbox_guest_ram(), g_ecx, MEM32(g_esp + 4));
        sub_00047690_gen();
        widescreen_menus_sliders_end(sliders);
        return;
    }
    open = 1;
    if (side == WIDE_MENU_EXTEND) {
        wide_menu_extend(piece);
    } else {
        marked = wide_menu_mark(piece, side);
        sub_00047690_gen();
        wide_menu_unmark(piece, marked);
    }
    open = 0;
}
/* The message boxes' A and B, drawn flat in the button prompts' styles
 * (prompt_buttons.h). In any art but the game's own, the display set's A or
 * B (disp_models, with the skip prompt's A, below) is posed by the game's
 * own draw, but its nodes are handed to prompt_buttons_node by the node
 * functions (model_node, below) and not drawn; its mark goes into the push
 * buffer after, placed through the game's device's projection then
 * (prompt_view, below). Any other model is drawn as the widescreen menus
 * have it. Nothing in the game's code is wrong: a feature's hook. */
static PromptButtonsWalk s_flat = { .button = -1 };
static int s_in_box;                  /* the message box's draw is running */
/* The menus' 3D A and B (spriteice, 12:19 to 12:36 UTC on 21 November 2026:
 * the graffiti picker's and the VS menu's B, the graffiti editor's A and B;
 * 23:44 UTC: still tilted in prompts6, and a quarter larger wanted, as the
 * message box's were made). They aren't group 0x12's models: prompts6's
 * log (button-prompts/p12-rework/logs/ in the shared folder) has none of
 * those at their places. A menu may take the A and B from the display set
 * (group 10) for a set of its own, through the holder's getter,
 * sub_00025700(10, set, 1, id). So the getter's override notes every model
 * it hands out of group 10 as the A (0x69) or the B (0x6A), with the first
 * words of the model's object, and the models' draw (below) draws a model
 * so noted flat, as the message box's (prompt_buttons_open), the words
 * checked first so a model the game has since freed, and another put at
 * its address, isn't taken for the button. The message box's own come
 * through disp_models, as before. Model 0x6B, which the pause menus and
 * the graffiti picker fetch and pose by animation 0x12 (at 0x111025,
 * 0x112779, 0x113156, 0x11569E and 0x115896), is no button: it is the
 * bands, their lines and marks behind the menus (widescreen_menus.c's
 * table), 12 nodes, and prompts7, which took it for a B, drew a B picture
 * 1,072 of the title's pixels across over the whole menu
 * (prompts7's log, button-prompts/p12-rework/logs/prompts7-allyx-last-run-1.log
 * in the shared folder, and spriteice's screenshots, 00:29 UTC on 22
 * November). The picker's and the VS menu's B were already flat.
 *
 * The graffiti editor's A and B, still tilted in prompts6, are some other
 * model. So the next build can name them, the getter also notes everything else it
 * hands out, of any group, with its group, set, type and id; the first
 * draw of each is walked as the flat buttons are, but drawn as it is, its
 * nodes' spheres only watched (model_node, s_watch), and when it is small
 * on the title's screen, under MENU_SMALL pixels across as a button is, the
 * log says where and how big, up to MENU_TELLS lines for group 10, group
 * 0x12 and the rest each. */
#define MENU_GROUP    0x12u
#define BUTTON_GROUP  10u             /* the display set's (DISP_GROUP, below) */
#define BUTTON_TYPE   1u              /* its models */
#define BUTTON_NOTED  16              /* the buttons' notes: a few sets' A and B */
#define BUTTON_WORDS  8u              /* the model object's first words, checked before each draw */
#define MENU_NOTED    4096            /* a power of two: the notes' slots, by model */
#define MENU_PROBES   32              /* the slots looked at for one (every draw looks) */
#define MENU_TELLS    128
#define MENU_SMALL    80.0f           /* told only under this many of the title's pixels across */
static struct { uint32_t model, group, set, type, id; uint8_t told; } s_menu_note[MENU_NOTED];
static int s_menu_tells[3];           /* told: group 0x12's, group 10's, the rest's */
static int menu_bucket(uint32_t group) { return group == MENU_GROUP ? 0 : group == BUTTON_GROUP ? 1 : 2; }
static PromptButtonsWalk s_watch = { .button = -1 };
static struct { uint32_t model, id, words[BUTTON_WORDS]; } s_button_note[BUTTON_NOTED];
static unsigned s_button_next;
static uint32_t menu_slot(uint32_t model)
{
    uint32_t i = (model >> 4) & (MENU_NOTED - 1u), n;
    for (n = 0; n < MENU_PROBES; n++, i = (i + 1u) & (MENU_NOTED - 1u))
        if (!s_menu_note[i].model || s_menu_note[i].model == model) return i;
    return MENU_NOTED;
}
static int button_words(uint32_t model, uint32_t words[BUTTON_WORDS])
{
    if (!xbox_guest_span(model, BUTTON_WORDS * 4u)) return 0;
    memcpy(words, (const uint8_t *)g_xbox_mem_offset + model, BUTTON_WORDS * 4u);
    return 1;
}
static void button_note(uint32_t model, uint32_t id)
{
    uint32_t words[BUTTON_WORDS];
    unsigned i;
    if (!button_words(model, words)) return;
    for (i = 0; i < BUTTON_NOTED; i++)
        if (s_button_note[i].model == model) break;
    if (i == BUTTON_NOTED) i = s_button_next++ % BUTTON_NOTED;
    s_button_note[i].model = model;
    s_button_note[i].id = id;
    memcpy(s_button_note[i].words, words, sizeof words);
}
/* The display set's id of a noted button at model, still the same object,
 * or 0. */
static uint32_t button_noted(uint32_t model)
{
    uint32_t words[BUTTON_WORDS];
    unsigned i;
    if (!model) return 0;
    for (i = 0; i < BUTTON_NOTED; i++)
        if (s_button_note[i].model == model)
            return button_words(model, words) && !memcmp(words, s_button_note[i].words, sizeof words)
                 ? s_button_note[i].id : 0;
    return 0;
}
extern void sub_00025700_gen(void);
void sub_00025700(void)
{
    const uint32_t group = MEM32(g_esp + 4u), set = MEM32(g_esp + 8u), type = MEM32(g_esp + 12u),
                   id = MEM32(g_esp + 16u);
    uint32_t i;
    sub_00025700_gen();
    if (!g_eax) return;
    if (group == BUTTON_GROUP && type == BUTTON_TYPE && prompt_buttons_id(id) >= 0) {
        button_note(g_eax, id);
        return;
    }
    i = menu_slot(g_eax);
    if (i >= MENU_NOTED || s_menu_note[i].model) return;
    s_menu_note[i].model = g_eax;
    s_menu_note[i].group = group;
    s_menu_note[i].set = set;
    s_menu_note[i].type = type;
    s_menu_note[i].id = id;
}
/* Whether model is one noted and not yet told of: its walk watched. */
static uint32_t menu_watch(uint32_t model)
{
    uint32_t i;
    if (s_watch.button >= 0 || !model) return MENU_NOTED;
    i = menu_slot(model);
    if (i >= MENU_NOTED || s_menu_note[i].model != model || s_menu_note[i].told
        || s_menu_tells[menu_bucket(s_menu_note[i].group)] >= MENU_TELLS)
        return MENU_NOTED;
    memset(&s_watch, 0, sizeof s_watch);
    s_watch.model = model;
    return i;
}
static void menu_told(uint32_t i)
{
    float focal, tall, x = 0.0f, y = 0.0f, half = 0.0f;
    uint32_t view[4];
    int placed, *tells = &s_menu_tells[menu_bucket(s_menu_note[i].group)];
    prompt_view(&focal, &tall, view);
    placed = prompt_buttons_place(&s_watch, focal, tall, view, &x, &y, &half);
    s_menu_note[i].told = 1;
    s_watch.button = -1;
    if (placed && !(2.0f * half < MENU_SMALL)) return;
    ++*tells;
    if (placed)
        recomp_log("[INPUT] button prompts: a model of group 0x%X's set %u, type %u, id 0x%X (at %08X): "
                "node %u of %u, sphere %.2f, scale %.3f, on screen at %.1f, %.1f, %.1f pixels across, in art "
                "%d\n", (unsigned)s_menu_note[i].group, (unsigned)s_menu_note[i].set,
                (unsigned)s_menu_note[i].type, (unsigned)s_menu_note[i].id, (unsigned)s_watch.model,
                s_watch.node, s_watch.nodes, (double)s_watch.r, (double)s_watch.scale, (double)x, (double)y,
                (double)(2.0f * half), input_prompts_art_now());
    else
        recomp_log("[INPUT] button prompts: a model of group 0x%X's set %u, type %u, id 0x%X (at %08X): "
                "%u nodes, none in front\n", (unsigned)s_menu_note[i].group, (unsigned)s_menu_note[i].set,
                (unsigned)s_menu_note[i].type, (unsigned)s_menu_note[i].id, (unsigned)s_watch.model,
                s_watch.nodes);
    if (*tells == MENU_TELLS)
        recomp_log("[INPUT] button prompts: %d small models told of (group 0x%X's bucket); no more\n",
                MENU_TELLS, (unsigned)s_menu_note[i].group);
}
/* A model the getter noted as a button (above), opened as one. */
static int button_begin(uint32_t model)
{
    const uint32_t id = button_noted(model);
    return id && prompt_buttons_open(&s_flat, model, id, input_prompts_art_now(), s_in_box > 0);
}
/* The graffiti editor's parts (widescreen_menus.h, "The graffiti editor"),
 * while its parts' draw runs in a widened scene (sub_0012A640, below): the
 * bar of static behind its ticker is drawn between marks for across the
 * width, as the pause menus' top bar is, all of it stretched. 1 when the
 * draw was done here. */
static int editor_part_draw(void)
{
    int marked;
    if (!widescreen_menus_editor_bar(widescreen_menus_editor_part((const uint8_t *)g_xbox_mem_offset, xbox_guest_ram(), g_ecx)))
        return 0;
    marked = wide_menu_mark(WIDE_MENU_PIECE_EDITOR_BAR, NV2A_WIDE_HUD_ACROSS);
    sub_00047690_gen();
    wide_menu_unmark(WIDE_MENU_PIECE_EDITOR_BAR, marked);
    return 1;
}
void sub_00047690(void)
{
    uint8_t *mem = (uint8_t *)g_xbox_mem_offset;
    const uint32_t esp = g_esp;
    float focal, tall;
    uint32_t view[4];
    if (s_flat.button >= 0
        || !(prompt_buttons_begin(&s_flat, mem, xbox_guest_ram(), disp_models(), g_ecx,
                                  input_prompts_art_now(), s_in_box > 0)
             || button_begin(g_ecx))) {
        uint32_t watch;
        if (s_flat.button < 0 && editor_part_draw()) return;
        watch = s_flat.button < 0 ? menu_watch(g_ecx) : MENU_NOTED;
        if (watch < MENU_NOTED) s_watch.button = 0;
        wide_menu_model_draw();
        if (watch < MENU_NOTED) menu_told(watch);
        return;
    }
    sub_00047690_gen();
    /* Its `ret 8`: the walk, with a node skipped or drawn, leaves the stack
     * as the draw found it. */
    RECOMP_CHECK(g_esp == esp + 12u, "the flat button's walk left esp at %08X, not %08X", g_esp, esp + 12u);
    prompt_view(&focal, &tall, view);
    prompt_buttons_end(&s_flat, mem, MEM32(D3D_DEVICE), focal, tall, view, d3d_make_space);
}
/* sub_0006EC80: the message box's draw (class 0x1CC660, slot +0xC, this in
 * ecx), which draws its frame and its A and B through the models' draw:
 * while it runs, a button drawn flat is the box's (prompt_buttons.h).
 * Nothing in it is wrong: a feature's hook. */
extern void sub_0006EC80_gen(void);
void sub_0006EC80(void)
{
    s_in_box++;
    sub_0006EC80_gen();
    s_in_box--;
}
/* The node functions, one for each way the models' draw can draw a node
 * (the table at 0x1FA1B0, by the model's mode: sub_0005BE50 for 0,
 * sub_0005BD80 for 1, the fixed-function pass, sub_0005BF00 for 3,
 * sub_0005C840 for 4, sub_0005C990 for 5, a vertex program's, and
 * sub_0005CB90 for 6; 2's is empty), all cdecl, ret, with the model at +4
 * and the node at +8, which the pose's walk calls for each node with a
 * mesh, its matrix on top, nothing drawn between. While a plain menu's
 * animated model draws, a node that its animation slides along x
 * (widescreen_menus_slider), one of the moving rectangles, is drawn between
 * marks of its own: stretched across the whole width, over the filled
 * sides. menus5 had only the fixed-function pass's, which Roboy's menu
 * uses. */
static void wide_menu_node(void (*body)(void), uint32_t via)
{
    unsigned piece;
    int marked = 0;
    if (widescreen_menus_slider(MEM32(g_esp + 4), MEM32(g_esp + 8), via, &piece)
        == NV2A_WIDE_HUD_OVER)
        marked = wide_menu_mark(piece, NV2A_WIDE_HUD_OVER);
    body();
    wide_menu_unmark(WIDE_MENU_PIECE_SLIDERS, marked);
}
/* While a button is drawn flat (sub_00047690, above), its node is handed
 * in with its matrix on top, and not drawn. The pose's walks never read
 * what a node function returns (sub_000479D0, sub_00047BE0, sub_0005E9B0's
 * loop). With the body skipped, its `ret` is done here: the esp it would
 * leave comes back from prompt_buttons_node_ret. A node of the button's
 * model that isn't the button's (the save point's bubble round the Start's ball,
 * prompt_buttons_takes) is counted and drawn as the game draws it. */
static void model_node(void (*body)(void), uint32_t via)
{
    if (s_flat.button >= 0) {
        const uint8_t *mem = (const uint8_t *)g_xbox_mem_offset;
        if (prompt_buttons_takes(&s_flat)) {
            g_esp = prompt_buttons_node_ret(&s_flat, mem, xbox_guest_ram(), g_esp);
            return;
        }
        prompt_buttons_pass(&s_flat, mem, xbox_guest_ram(), MEM32(g_esp + 8u));
        wide_menu_node(body, via);
        return;
    }
    /* A menu's model watched (menu_watch, above): its node taken, and drawn. */
    if (s_watch.button >= 0)
        prompt_buttons_node(&s_watch, (const uint8_t *)g_xbox_mem_offset, xbox_guest_ram(), MEM32(g_esp + 8u));
    wide_menu_node(body, via);
}
/* One per line as well, for manual_scan (as MENU_NAV_WRAP's). */
#define MODEL_NODE_WRAP(va) void sub_##va(void) { model_node(sub_##va##_gen, 0x##va##u); }
extern void sub_0005BE50_gen(void);
MODEL_NODE_WRAP(0005BE50)
extern void sub_0005BD80_gen(void);
MODEL_NODE_WRAP(0005BD80)
extern void sub_0005BF00_gen(void);
MODEL_NODE_WRAP(0005BF00)
extern void sub_0005C840_gen(void);
MODEL_NODE_WRAP(0005C840)
extern void sub_0005C990_gen(void);
MODEL_NODE_WRAP(0005C990)
extern void sub_0005CB90_gen(void);
MODEL_NODE_WRAP(0005CB90)
/* sub_000FC370: the HUD signs' draw (class 0x1D1B68, this in ecx). The map
 * makes one too, an area's name: the strip at the top left of the street
 * pause menu, which goes to the left edge with that menu's left-hand parts.
 * The banner with an area's name under the arrow as the player nears
 * another area, a sign of the arrow's object's, goes there too, the arrow
 * staying where it is. So does the word FLAG under the same arrow in a
 * flag chase, its x (+WIDE_MENU_SIGN_X) moved further left for its draw,
 * to the banner's gap (widescreen_menus_sign_x), and put back after, word
 * for word: only the sign's maker writes it. The result screens' banners,
 * YOU WIN, CLEARED, GAME OVER and YOU LOSE, are signs the result flow
 * makes, and go to the right edge. The HUD's own signs, such as the stop
 * sign, stay in the middle, marked there for HUD scale
 * (widescreen_hud_sign, WIDE_HUD_SIGN). */
extern void sub_000FC370_gen(void);
void sub_000FC370(void)
{
    uint8_t *mem = (uint8_t *)g_xbox_mem_offset;
    uint32_t sign = g_ecx, x = 0;
    unsigned piece = 0;
    int side = nv2a_wide_scene()
        ? widescreen_menus_sign(mem, xbox_guest_ram(), sign, jsrf_now(), &piece)
        : NV2A_WIDE_HUD_NONE;
    int marked = side != NV2A_WIDE_HUD_NONE && wide_menu_mark(piece, side);
    float move = marked && piece == WIDE_MENU_PIECE_FLAG
               ? widescreen_menus_sign_x(mem, xbox_guest_ram(), sign) : 0.0f;
    int hud = side == NV2A_WIDE_HUD_NONE
           && widescreen_hud_sign(mem, sign)
           && wide_hud_begin(WIDE_HUD_SIGN);
    if (move != 0.0f) {
        float f;
        memcpy(&x, mem + sign + WIDE_MENU_SIGN_X, sizeof x);
        memcpy(&f, &x, sizeof f);
        f += move;
        memcpy(mem + sign + WIDE_MENU_SIGN_X, &f, sizeof f);
    }
    sub_000FC370_gen();
    if (move != 0.0f) memcpy(mem + sign + WIDE_MENU_SIGN_X, &x, sizeof x);
    wide_hud_end(WIDE_HUD_SIGN, hud);
    wide_menu_unmark(piece, marked);
}
/* sub_000F7F00: the draw of a header (class 0x1D0770, this in ecx), which
 * other screens use too. The other pause menu's header, the menu's first
 * child, goes to the left edge with that menu's left-hand parts, and so
 * does the race preview's, the race's name; every other header stays as it
 * is. */
extern void sub_000F7F00_gen(void);
void sub_000F7F00(void)
{
    int marked = nv2a_wide_scene()
              && widescreen_menus_child((uint8_t *)g_xbox_mem_offset, xbox_guest_ram(), g_ecx, jsrf_now())
              && wide_menu_mark(WIDE_MENU_PIECE_CHILD, NV2A_WIDE_HUD_LEFT);
    sub_000F7F00_gen();
    wide_menu_unmark(WIDE_MENU_PIECE_CHILD, marked);
}
/* sub_00115F40: the ticker's draw (class 0x1D3770, or the race preview's
 * 0x1D07F8; this in ecx), a line of text that scrolls in from the right
 * along a pause menu's top bar in a mission, or the race preview's, drawn
 * after the menu. Its text runs the whole width, through the font call's
 * override. */
extern void sub_00115F40_gen(void);
void sub_00115F40(void)
{
    int began = widescreen_menus_ticker_begin((uint8_t *)g_xbox_mem_offset, xbox_guest_ram(), g_ecx,
                                              nv2a_wide_scene(), jsrf_now());
    sub_00115F40_gen();
    widescreen_menus_ticker_end(began);
}
/* sub_0003D5D0: the game's font call (x, y, depth, colour, x scale, y scale,
 * text; cdecl), which queues the text for the font's one draw late in the
 * frame, with every other piece of text. While a piece with text runs,
 * marked, its text goes instead through sub_0003D610, the font's call that
 * takes the same arguments and draws at once, through the font's own
 * batch: so it is drawn between the piece's marks, and moves and is clipped
 * with it, as the piece's digits are. Called in its place, with the stack
 * as the caller left it, it returns to the caller as sub_0003D5D0 would.
 * While a menu draws, its text is drawn at once the same way, between marks
 * of its own for the side its x is on (widescreen_menus_text_side): the
 * float at +4. While the ticker draws, its text is drawn at once across the
 * whole width, its x spread out from the middle (widescreen_menus_ticker_x)
 * and put back after. Any other text that is one of the game's lines
 * naming the A or B button by its letter, or the game's loaded text naming
 * a control, in a style that draws those (prompt_text.h, below), is drawn
 * at once too, through sub_0003D610's override, so its pictures are drawn
 * with it. */
extern void sub_0003D5D0_gen(void);
extern void sub_0003D610(void);
void sub_0003D5D0(void)
{
    uint8_t *arg_x = (uint8_t *)g_xbox_mem_offset + g_esp + 4;
    unsigned piece;
    float x, wide_x;
    int side;
    if (widescreen_hud_text_now()) {
        sub_0003D610();
        return;
    }
    /* A result screen's choice drawing: its label, between its marks. */
    if (widescreen_menus_result_text()) {
        sub_0003D610();
        return;
    }
    memcpy(&x, arg_x, sizeof x);
    side = widescreen_menus_ticker_x(x, nv2a_wide_squeeze(), &wide_x, &piece);
    if (side != NV2A_WIDE_HUD_NONE) {
        int marked = wide_menu_mark(piece, side);
        if (marked) memcpy(arg_x, &wide_x, sizeof wide_x);
        sub_0003D610();
        memcpy(arg_x, &x, sizeof x);    /* sub_0003D610 has returned: x is no longer at +4 */
        wide_menu_unmark(piece, marked);
        return;
    }
    {
        float y;
        memcpy(&y, arg_x + 4, sizeof y);
        side = widescreen_menus_text_side(x, y, &piece);
    }
    if (side != NV2A_WIDE_HUD_NONE) {
        int marked = wide_menu_mark(piece, side);
        sub_0003D610();
        wide_menu_unmark(piece, marked);
        return;
    }
    /* A line naming the A or B by its letter, or loaded text naming a
     * control, in a style that draws it: at once, with its pictures
     * (prompt_text.h, below). */
    if (text_line_now()) {
        sub_0003D610();
        return;
    }
    sub_0003D5D0_gen();
}
