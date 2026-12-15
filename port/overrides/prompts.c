/* The button prompts: the prompt's A, the game's lines naming the A or B
 * button, and the graffiti editor's ticker. Moved from port/recomp_manual.c
 * as it was. */

#include "overrides.h"
#include "cutscene_skip.h"
#include "playback.h"
#include "prompt_buttons.h"
#include "input_prompts.h"
#include "nv2a_prompts.h"
#include "prompt_text.h"
#include "input_remap.h"           /* the layouts now, for what a name's picture shows */
#include "widescreen_menus.h"
#include "widescreen_hud.h"
#include "nv2a_wide.h"

/* ---- The prompt's A: the game's own ----------------------------------------
 * The message box (class 0x1CC660, made by sub_0006F200 with the box's
 * flags) loads from the display set, through sub_00025700(10, 0, type, id):
 * its frame, model 0xFA, and two buttons, models 0x69 and 0x6A (type 1),
 * with animation 0x11 (type 2). A box that closes at A alone, as
 * sub_0006F6D0's do (flags 0x0B000000), shows model 0x69, the green A. The
 * box's draw, sub_0006EC80, at the frame's views' 0x13: the viewport the
 * whole 640 x 480 (the game's device +0x78, a RECT), the projection 0x222
 * across (3 degrees: a turn is 0x10000), near 1, far 4000 (+0x7C), a depth
 * offset of -28.5 (+0x84); a matrix of its own on the game's stack
 * (sub_001BAA00), moved to the box, 1220 deep, and the A's further to
 * 1201 deep (sub_001BAA60); the model's draw, sub_00047690 (this the
 * model, the animation and its frame); the matrix dropped (sub_001BAA50).
 * The box's update (sub_0006F3A0) steps the frame by 1, back to 0 at the
 * animation's last (its frame count, a short at +2).
 *
 * Here it is drawn the same way at the frame's end, where the font's cap
 * was, its middle at the cap's middle. The box draws its A beside text at
 * the font's scale 1; the prompt's text is at CUTSCENE_SKIP_SCALE times
 * the prompt's size, so the A is that much smaller: 1201 deep divided by
 * it. Its place is found from the projection the device has just been
 * given (its focal length, +0x50, and the height's share of it, +0x60).
 * The frame's own drawing is done, so the depth test passes always and
 * nothing is written to the depth (D3D's ZFUNC and ZWRITEENABLE, the
 * device's +0x134 and +0x130). Then all of it is put back: the depth
 * states, the depth offset, the viewport and the projection. The model
 * fades with no opacity of its own: it shows while the prompt is half in
 * or more. In a button prompts' style other than the game's own art, the models' draw draws it as a flat picture, as the boxes' A
 * (prompt_buttons.h).
 *
 * The set (D:\Media\Disp\SprNorm.bin, or SprNorm1 to 4 by sub_00043700's
 * answer, loaded by sub_000348A0 a step a frame) isn't always there: the
 * game lets it go for some story scenes (the flow's steps at 0x0007C020
 * and 0x0007D290, sub_00025740(10, 0)), as for the
 * garage's first scene after the tutorial, and loads it again where it's
 * wanted, as the garage's speech boxes want it (the step at 0x0007BFD0:
 * if sub_000256C0(10, 0) says it isn't loaded and the holder isn't serving
 * another (sub_00025680, its +0x44), sub_000256A0(10, 0) asks for it).
 * Where the prompt finds no set, it asks for it the same way, each frame
 * until it's there; the holder loads it in a few frames, and the cap's
 * place is left empty meanwhile. After A_WAIT seconds with no set,
 * the font's cap and A are drawn. The set is left loaded: the game's own
 * steps let it go where they would have, and its step that loads it finds
 * it there.
 *
 * The holder serves one command at a time, a step a frame from its update
 * (sub_00025310: the group's step, table 0x1EC0F0, until it answers 1),
 * and the game never lets the set go while it is loading it: its flow
 * asks, waits for it, and only later lets it go. The prompt's ask can be
 * loading when a scene ends and the flow's next step lets the set go
 * (sub_00025740(10, 0), which would free what the load is still filling).
 * So that letting go is held back while the set loads, and done as soon
 * as the holder is done: at the frame's end, or first thing when the game
 * next asks the holder anything (sub_000256A0, sub_000256C0), so that it
 * finds the set gone, as it left it.
 *
 * spriteice's notes of 13:04 and 13:16 UTC on 2026-11-16: the font's cap
 * at that first scene, and the speech boxes above the characters there
 * with their A. */
#define VIEW_NOW          0x00264ED0u /* the viewport now: x, y, width, height */
#define Z_ALWAYS          0x207u      /* D3DCMP_ALWAYS (the GPU's own) */
#define DISP_ASK_RA       0x0007BFF4u /* the flow's own ask's return (its call at 0x0007BFEF) */
#define DISP_LET_GO_RA    0x0007D29Cu /* the flow's own letting go's return (its call at 0x0007D297) */
#define A_WAIT            2.0         /* seconds the prompt waits for the set before the font's cap */
#define A_ANIM            0x11u
#define A_DEPTH           1201.0f     /* the box's A, beside text at scale 1 */
#define BOX_ANGLE         0x222u
#define BOX_NEAR          1.0f
#define BOX_FAR           4000.0f
#define BOX_OFFSET        (-28.5f)
#define BOX_VIEWPORT_RA   0x0006ECC7u /* the box's own calls' returns */
#define BOX_PROJECTION_RA 0x0006ECE1u
#define BOX_OFFSET_RA     0x0006ED1Au
#define BOX_PUSH_RA       0x0006ED1Fu
#define BOX_MOVE_RA       0x0006ED67u
#define BOX_DRAW_RA       0x0006ED87u
#define BOX_POP_RA        0x0006ED8Cu
#define BOX_ZERO_RA       0x0006EE5Cu
extern void sub_001BAA00(void);
extern void sub_001BAA60(void);
extern void sub_001BAA50(void);
extern void sub_00047690(void);
static uint32_t f32_bits(float f) { uint32_t u; memcpy(&u, &f, sizeof u); return u; }
static float bits_f32(uint32_t u) { float f; memcpy(&f, &u, sizeof f); return f; }
/* A call of the game's device's slot `slot`, D3D's way: the device the
 * first argument. 0 when the slot isn't the game's code. */
int prompt_device(uint32_t dev, uint32_t slot, uint32_t ra, int nargs, const uint32_t *args)
{
    const uint32_t va = MEM32(MEM32(dev) + slot);
    recomp_func_t fn = recomp_lookup_manual(va);
    if (!fn) fn = recomp_lookup(va);
    if (!fn) return 0;
    guest_call_cdecl(fn, ra, nargs, args);
    return 1;
}
enum { A_NONE, A_THERE, A_WAITING };
static float s_a_frame;
static int s_a_logged;
static double s_a_since = -1.0;    /* when this showing of the prompt found no set; -1 not */
static double s_a_asked = -1.0;    /* when the game took the ask, for the set's line; -1 not */
static int s_a_gave_up;            /* this showing's line said */
static int s_let_go_held;          /* the game let the set go while it loaded */
static uint32_t prompt_actor(uint32_t slot)
{
    const uint32_t gm = xbox_guest_span(GAME_MANAGER, 4u) ? MEM32(GAME_MANAGER) : 0;
    return xbox_guest_span(gm, GM_ACTORS + (slot + 1u) * 4u) ? MEM32(gm + GM_ACTORS + slot * 4u) : 0;
}
uint32_t disp_holder(void)
{
    const uint32_t holder = prompt_actor(DISP_ACTOR);
    return xbox_guest_span(holder, DISP_SET + 4u) ? holder : 0;
}
uint32_t disp_models(void)
{
    const uint32_t holder = disp_holder();
    const uint32_t set = holder ? MEM32(holder + DISP_SET) : 0;
    return xbox_guest_span(set, DISP_MODELS + 4u) ? MEM32(set + DISP_MODELS) : 0;
}
/* The game's device's projection now, as prompt_a_draw reads it, for a
 * button drawn flat (sub_00047690, prompt_buttons_place): its focal length,
 * the height's share of it, and the viewport. */
#define VIEW_TALL_LEAST  0.5f    /* a height's share of the focal length believed: */
#define VIEW_TALL_MOST   2.0f    /*   more than this, or less, and it is taken as 1 */
#define SCREEN_W         640u    /* the screen the game draws for */
#define SCREEN_H         480u
void prompt_view(float *focal, float *tall, uint32_t view[4])
{
    const uint32_t dev = MEM32(GAME_DEVICE);
    *focal = dev ? bits_f32(MEM32(dev + DEV_FOCAL)) : 0.0f;
    *tall = dev ? bits_f32(MEM32(dev + DEV_TALL)) : 1.0f;
    if (!(*tall > VIEW_TALL_LEAST && *tall < VIEW_TALL_MOST)) *tall = 1.0f;
    view[0] = MEM32(VIEW_NOW);
    view[1] = MEM32(VIEW_NOW + 4u);
    view[2] = MEM32(VIEW_NOW + 8u);
    view[3] = MEM32(VIEW_NOW + 12u);
}
static int disp_loading(uint32_t holder)
{
    return holder && MEM32(holder + DISP_BUSY) && MEM32(holder + DISP_SERVING) == DISP_GROUP;
}
extern void sub_00025740_gen(void);
void disp_let_go_held(const char *where)
{
    uint32_t a[2];
    if (!s_let_go_held || disp_loading(disp_holder())) return;
    s_let_go_held = 0;
    a[0] = DISP_GROUP;
    a[1] = 0;
    guest_call_cdecl(sub_00025740_gen, DISP_LET_GO_RA, 2, a);
    recomp_log("[SKIP] t=%.2f the game's letting go of its display set, held while it loaded, done "
            "now (%s)\n", jsrf_now(), where);
}
/* sub_00025740(group, word): the holder lets a group go (table 0x1EC288).
 * cdecl: it ends in a plain `ret`, and its callers take the group and word
 * off. A letting go held back returns as the game's does, its return
 * address taken off: without it, the flow's step that called it (0x0007C020,
 * 0x0007C800, 0x0007D120, 0x0007D290) went back with the stack 4 bytes low
 * and its esi popped from the word's slot (known bug 87). */
void sub_00025740(void)
{
    if (GARG(1) == DISP_GROUP && disp_loading(disp_holder())) {
        if (!s_let_go_held)
            recomp_log("[SKIP] t=%.2f the game lets its display set go while it loads for the prompt's "
                    "A (from %08X): held until it's loaded\n", jsrf_now(), GARG(0));
        s_let_go_held = 1;
        g_esp += 4;   /* its `ret` */
        return;
    }
    sub_00025740_gen();
}
/* The display set's A (its model PROMPT_BUTTONS_A) and its
 * animation, asking the game for the set where it isn't loaded, as its
 * flow asks. A_THERE when there; A_WAITING while the set is asked for, up
 * to A_WAIT seconds into this showing; A_NONE when there is none to have. */
static int prompt_a_find(double now, uint32_t *model, uint32_t *anim)
{
    const uint32_t holder = disp_holder();
    const uint32_t set = holder ? MEM32(holder + DISP_SET) : 0;
    const uint32_t models = xbox_guest_span(set, DISP_MODELS + 4u) ? MEM32(set + DISP_MODELS) : 0;
    const uint32_t anims = xbox_guest_span(set, DISP_ANIMS + 4u) ? MEM32(set + DISP_ANIMS) : 0;
    static int s_no_model;
    *model = xbox_guest_span(models, (PROMPT_BUTTONS_A + 1u) * 4u) ? MEM32(models + PROMPT_BUTTONS_A * 4u) : 0;
    *anim = xbox_guest_span(anims, (A_ANIM + 1u) * 4u) ? MEM32(anims + A_ANIM * 4u) : 0;
    if (*model) {
        if (s_a_asked >= 0.0)
            recomp_log("[SKIP] t=%.2f the game's A: its display set loaded %.2f s after the ask (set "
                    "%08X)\n", now, now - s_a_asked, set);
        s_a_since = s_a_asked = -1.0;
        return A_THERE;
    }
    if (!holder || set) {
        if (!s_no_model++)
            recomp_log("[SKIP] t=%.2f the game's A not drawn: no model %X in the display set (holder "
                    "%08X, set %08X): the font's cap instead\n", now, PROMPT_BUTTONS_A, holder, set);
        return A_NONE;
    }
    /* No set: the flow's ask (sub_000256A0 answers 0 while the holder is
     * serving another), each frame until it's there. */
    if (s_a_since < 0.0) {
        s_a_since = now;
        s_a_gave_up = 0;
    }
    if (!MEM32(holder + DISP_BUSY) && !s_let_go_held) {
        uint32_t a[2];
        a[0] = DISP_GROUP;
        a[1] = 0;
        if (guest_call_cdecl(sub_000256A0, DISP_ASK_RA, 2, a) && s_a_asked < 0.0) {
            s_a_asked = now;
            recomp_log("[SKIP] t=%.2f the game's A: its display set isn't loaded (holder %08X): asked "
                    "the game for it, as its flow asks\n", now, holder);
        }
    }
    if (now - s_a_since < A_WAIT) return A_WAITING;
    if (!s_a_gave_up) {
        s_a_gave_up = 1;
        recomp_log("[SKIP] t=%.2f the game's A not drawn: its display set not loaded %.1f s on (holder "
                "%08X, %s): the font's cap instead\n", now, now - s_a_since, holder,
                MEM32(holder + DISP_BUSY) ? "serving a command" : s_a_asked >= 0.0 ? "asked" : "not asked");
    }
    return A_NONE;
}
/* The game's A, model and anim from prompt_a_find, its middle at cx, cy
 * on the 640 x 480, at the prompt's size. 1 when drawn. */
static int prompt_a_draw(uint32_t model, uint32_t anim, float cx, float cy, float size, double now)
{
    const uint32_t dev = MEM32(GAME_DEVICE);
    uint32_t a[4], rect, zfunc, zwrite;
    uint32_t angle, near_z, far_z, offset, view[4];
    float focal, tall, depth, x, y;
    int ok;
    if (!dev) {
        if (!s_a_logged++)
            recomp_log("[SKIP] t=%.2f the game's A not drawn: no device: the font's cap instead\n", now);
        return 0;
    }
    /* As the device is now, to put back. */
    angle = MEM32(dev + DEV_ANGLE);
    near_z = MEM32(dev + DEV_NEAR);
    far_z = MEM32(dev + DEV_FAR);
    offset = MEM32(dev + DEV_OFFSET);
    view[0] = MEM32(VIEW_NOW);
    view[1] = MEM32(VIEW_NOW + 4u);
    view[2] = MEM32(VIEW_NOW + 8u);
    view[3] = MEM32(VIEW_NOW + 12u);
    zfunc = MEM32(RS_ZFUNC);
    zwrite = MEM32(RS_ZWRITE);
    /* The box's view of it. */
    g_esp -= 16u;
    rect = g_esp;
    MEM32(rect) = 0; MEM32(rect + 4u) = 0; MEM32(rect + 8u) = SCREEN_W; MEM32(rect + 12u) = SCREEN_H;
    a[0] = dev; a[1] = rect;
    ok = prompt_device(dev, DEV_VIEWPORT, BOX_VIEWPORT_RA, 2, a);
    a[1] = BOX_ANGLE; a[2] = f32_bits(BOX_NEAR); a[3] = f32_bits(BOX_FAR);
    ok = ok && prompt_device(dev, DEV_PROJECTION, BOX_PROJECTION_RA, 4, a);
    a[1] = f32_bits(BOX_OFFSET);
    ok = ok && prompt_device(dev, DEV_DEPTH_OFFSET, BOX_OFFSET_RA, 2, a);
    a[1] = Z_ALWAYS;
    ok = ok && prompt_device(dev, DEV_Z_FUNC, BOX_OFFSET_RA, 2, a);
    a[1] = 0;
    ok = ok && prompt_device(dev, DEV_Z_WRITE, BOX_OFFSET_RA, 2, a);
    focal = bits_f32(MEM32(dev + DEV_FOCAL));
    tall = bits_f32(MEM32(dev + DEV_TALL));
    if (!(tall > VIEW_TALL_LEAST && tall < VIEW_TALL_MOST)) tall = 1.0f;
    depth = A_DEPTH / (CUTSCENE_SKIP_SCALE * size);
    if (ok && focal > 0.0f) {
        x = (cx - SCREEN_W / 2.0f) * depth / focal;
        y = (SCREEN_H / 2.0f - cy) * depth / (focal * tall);
        guest_call_cdecl(sub_001BAA00, BOX_PUSH_RA, 0, NULL);
        a[0] = f32_bits(x); a[1] = f32_bits(y); a[2] = f32_bits(depth);
        guest_call_cdecl(sub_001BAA60, BOX_MOVE_RA, 3, a);
        {
            const uint32_t sv_ecx = g_ecx;
            g_ecx = model;
            a[0] = anim; a[1] = f32_bits(s_a_frame);
            guest_call_cdecl(sub_00047690, BOX_DRAW_RA, 2, a);
            g_ecx = sv_ecx;
        }
        guest_call_cdecl(sub_001BAA50, BOX_POP_RA, 0, NULL);
        if (!s_a_logged++)
            recomp_log("[SKIP] t=%.2f the game's A drawn: model %X at %08X, animation %08X (%d frames), "
                    "its middle at %.1f, %.1f, %.0f deep (focal %.1f, height %.3f)\n", now, PROMPT_BUTTONS_A, model,
                    anim, anim ? (int)(int16_t)MEM16(anim + 2u) : 0, cx, cy, depth, focal, tall);
    } else if (!s_a_logged++) {
        recomp_log("[SKIP] t=%.2f the game's A not drawn: the device's calls aren't the game's code\n", now);
    }
    /* Put back. */
    a[0] = dev;
    a[1] = zwrite;
    prompt_device(dev, DEV_Z_WRITE, BOX_ZERO_RA, 2, a);
    a[1] = zfunc;
    prompt_device(dev, DEV_Z_FUNC, BOX_ZERO_RA, 2, a);
    a[1] = offset;
    prompt_device(dev, DEV_DEPTH_OFFSET, BOX_ZERO_RA, 2, a);
    MEM32(rect) = view[0]; MEM32(rect + 4u) = view[1];
    MEM32(rect + 8u) = view[0] + view[2]; MEM32(rect + 12u) = view[1] + view[3];
    a[1] = rect;
    prompt_device(dev, DEV_VIEWPORT, BOX_VIEWPORT_RA, 2, a);
    a[1] = angle; a[2] = near_z; a[3] = far_z;
    prompt_device(dev, DEV_PROJECTION, BOX_PROJECTION_RA, 4, a);
    g_esp += 16u;
    /* The next frame's step of its animation. */
    if (xbox_guest_span(anim, WIDE_ANIM_FRAMES + 2u)) {
        const int frames = (int)(int16_t)MEM16(anim + WIDE_ANIM_FRAMES);
        s_a_frame += 1.0f;
        if (s_a_frame >= (float)frames - 1.0f) s_a_frame = 0.0f;
    }
    return ok && focal > 0.0f;
}
#define PROMPT_TRY_UNREAD (-2.0)   /* the switch not read yet (-1: no try) */
static void prompt_draw(void)
{
    uint8_t *m = (uint8_t *)g_xbox_mem_offset;
    CutsceneSkipPlace place[CUTSCENE_SKIP_PIECES];
    float alpha, size;
    uint32_t esp = g_esp, text, font, a_model, a_anim;
    int marked, k, font_cap, a_state;
    const double now = jsrf_now();
    static double try_at = PROMPT_TRY_UNREAD;
    /* JSRF_SKIP_PROMPT_AT=t: the prompt tried once at t seconds, with no
     * scene (cutscene_skip_try), so a test run sees it drawn. */
    if (try_at == PROMPT_TRY_UNREAD) {
        const char *e = sw_text(SW_JSRF_SKIP_PROMPT_AT);
        try_at = e && *e ? atof(e) : -1.0;
    }
    if (try_at >= 0.0 && now >= try_at) {
        try_at = -1.0;
        cutscene_skip_try(now);
    }
    disp_let_go_held("at the frame's end");
    if (!cutscene_skip_prompt(now, &alpha, &size)) {
        s_a_since = -1.0;
        return;
    }
    font = prompt_actor(FONT_ACTOR);
    if (!xbox_guest_span(font, FONT_PEN_X + 4u)) {
        if (!s_prompt_no_font++)
            recomp_log("[SKIP] t=%.2f the prompt not drawn: the game manager has no font\n", now);
        return;
    }
    if (!s_prompt_logged++)
        recomp_log("[SKIP] t=%.2f the prompt drawn at the frame's end, with the font at %08X\n",
                now, font);
    cutscene_skip_place(size, s_prompt_width, place);
    marked = wide_hud_begin(WIDE_HUD_SKIP);
    /* The game's A in the cap's place, while the prompt is half in or more
     * (its set asked for from the first frame, where it isn't loaded, and
     * the place left empty while it loads); the font's cap and A, fading
     * with the words, where the game has no A to draw. */
    a_state = prompt_a_find(now, &a_model, &a_anim);
    font_cap = a_state == A_NONE;
    if (a_state == A_THERE && alpha >= 0.5f)
        font_cap = !prompt_a_draw(a_model, a_anim,
                                  place[CUTSCENE_SKIP_CAP].x + s_prompt_width[CUTSCENE_SKIP_CAP] * size * 0.5f,
                                  CUTSCENE_SKIP_MIDDLE, size, now);
    g_esp -= PROMPT_SCRATCH;
    text = g_esp;
    for (k = 0; k < CUTSCENE_SKIP_PIECES; k++) {
        const float f[] = { place[k].x, place[k].y, FONT_SPACING, place[k].scale, place[k].scale };
        const uint32_t colour = cutscene_skip_colour[k];
        uint32_t a[FONT_CALL_ARGS];
        float pen;
        if ((k == CUTSCENE_SKIP_CAP || k == CUTSCENE_SKIP_A) && !font_cap) continue;
        snprintf((char *)m + text, PROMPT_SCRATCH, "%s", cutscene_skip_text[k]);
        memcpy(&a[0], &f[0], 4);
        memcpy(&a[1], &f[1], 4);
        memcpy(&a[2], &f[2], 4);
        a[3] = ((uint32_t)(alpha * (float)(colour >> 24)) << 24) | (colour & 0x00FFFFFFu);
        memcpy(&a[4], &f[3], 4);
        memcpy(&a[5], &f[4], 4);
        a[6] = text;
        guest_call_cdecl(sub_0003D610, PROMPT_FONT_RA, (int)FONT_CALL_ARGS, a);
        memcpy(&pen, m + font + FONT_PEN_X, sizeof pen);
        if (pen > place[k].x && size > 0.0f) s_prompt_width[k] = (pen - place[k].x) / size;
    }
    wide_hud_end(WIDE_HUD_SKIP, marked);
    g_esp = esp;
}

/* ---- The game's lines naming the A or B button (prompt_text.h) --------------
 * sub_0003D610, the font's call that draws at once (x, y, depth, colour,
 * x scale, y scale, text; cdecl), wrapped: a text that is one of the
 * game's lines naming the A or B button by its letter (prompt_text_match),
 * or the game's loaded text, a talk's or a mission's, naming a control
 * (prompt_text_find, known bug 81), in any style but Default (the game's
 * own art), is drawn in pieces
 * through the call's own body, each letter's place left for its picture, a
 * mark in the push buffer (prompt_text_draw); any other text, and every
 * text in Default, is the call's own. The font call that queues,
 * sub_0003D5D0, hands such a line here (its override, above), as do the
 * widescreen menus'. The pieces go below the stack the caller left, with
 * room under it for each piece's text; the pen the font leaves gives where
 * each piece ended, and the game's measure (sub_0003D750, its float read
 * off the x87 stack) a letter's width. Then the call returns to its caller
 * as its own `ret` would. The first time each line is drawn so, the log
 * says where its first picture went; for loaded text, the first time each
 * font call draws some (loaded_text_told). tests/prompt_text checks the table,
 * the matching and the pieces; how the lines look needs the game, the test
 * build's steps. */
extern void sub_0003D610_gen(void);
extern void sub_0003D750_gen(void);
/* guest_call, for a function returning a float on the x87 stack. */
static float guest_call_float(void (*fn)(void), uint32_t ra, int nargs, const uint32_t *args)
{
    double f;
    guest_call(fn, ra, nargs, args, &f);
    return (float)f;
}
/* A call's arguments and what its pieces need. */
typedef struct {
    uint32_t a[FONT_CALL_ARGS], ra, font;
    int art, marks;
    float first[3];
} TextCall;
static int text_draw(void *ctx, uint32_t va, float x, float y, float *pen_x, float *pen_y)
{
    TextCall *t = (TextCall *)ctx;
    uint8_t *m = (uint8_t *)g_xbox_mem_offset;
    uint32_t a[FONT_CALL_ARGS];
    memcpy(a, t->a, sizeof a);
    memcpy(&a[0], &x, sizeof x);
    memcpy(&a[1], &y, sizeof y);
    a[6] = va;
    guest_call_cdecl(sub_0003D610_gen, t->ra, (int)FONT_CALL_ARGS, a);
    memcpy(pen_x, m + t->font + FONT_PEN_X, sizeof *pen_x);
    memcpy(pen_y, m + t->font + FONT_PEN_Y, sizeof *pen_y);
    return 1;
}
static float text_measure(void *ctx, uint32_t va, float scale)
{
    const TextCall *t = (const TextCall *)ctx;
    uint32_t a[2];
    memcpy(&a[0], &scale, sizeof scale);
    a[1] = va;
    return guest_call_float(sub_0003D750_gen, t->ra, 2, a);
}
static void text_mark(void *ctx, PromptTextPicture pic, float x, float y, float half)
{
    TextCall *t = (TextCall *)ctx;
    uint32_t words[NV2A_PROMPT_MARK_WORDS];
    const uint32_t device = MEM32(D3D_DEVICE);
    words[0] = nv2a_prompts_mark_alpha(nv2a_prompts_mark(pic.show, 0, pic.art), t->a[3] >> 24);
    memcpy(&words[1], &x, sizeof x);
    memcpy(&words[2], &y, sizeof y);
    memcpy(&words[3], &half, sizeof half);
    if (!t->marks++) {
        t->first[0] = x;
        t->first[1] = y;
        t->first[2] = half;
    }
    if (device) prompt_buttons_push((uint8_t *)g_xbox_mem_offset, device, words, d3d_make_space);
}
static PromptTextMatch s_text;        /* the line text_line_now found */
/* Whether the text at text is a line, in a style that draws it: one of the
 * table's, or the game's loaded text with names in it (more, if not 0,
 * where it goes on: prompt_text_find). *m then holds it, each name with the
 * pictures of what is on its control now. */
static int text_line_more(uint32_t text, uint32_t more, PromptTextMatch *m)
{
    const uint8_t *mem = (const uint8_t *)g_xbox_mem_offset;
    const int art = input_prompts_art_now();
    InputLayout pad, keys;
    if (art == PROMPT_ART_GAME) return 0;
    if (!prompt_text_match(prompt_text_lines, prompt_text_nlines, mem, xbox_guest_ram(), text, m)
     && !prompt_text_find(prompt_text_names, prompt_text_nnames, mem, xbox_guest_ram(), text, more, m))
        return 0;
    input_remap_layouts(&pad, &keys);
    prompt_text_show(m, art, &pad, &keys);
    return 1;
}
static int text_line(uint32_t text, PromptTextMatch *m)
{
    return text_line_more(text, 0u, m);
}
/* The talk window (class 0x1D07B0, made by the talk display's manager,
 * actor 0x1165) types a page of a talk out: each frame sub_000F8360 copies
 * the next character of its page (its pages at +0x50, 0x114 bytes each, the
 * one it types at +0x15C, how far into it at +0x16C) to its own text at
 * +0x54, a colour code over whole and the codes that play a sound or wait
 * acted on, not copied; and its draw, sub_000F8130, hands that text as
 * typed so far to the font's queuing call, by one of two calls. For those
 * calls the rest of the page is where the text goes on (prompt_text_find),
 * so a name's picture comes in as the typing reaches it (known bug 81).
 * Taken only while the window is the class, its page is one of its pages,
 * and the text's last byte is the page's last one read: otherwise 0, and a
 * name is drawn once it is typed whole. */
#define TALK_WINDOW_CLASS    0x001D07B0u /* its class: the first word of the window */
#define TALK_WINDOW_DRAW_AT  0x000F8181u /* its draw's font call's return, at the window's own x and y */
#define TALK_WINDOW_DRAW_ROW 0x000F81AAu /*   the other's, at its page's y */
#define TALK_WINDOW_PAGES    0x50u       /* its pages */
#define TALK_WINDOW_TEXT     0x54u       /* its text, as typed so far */
#define TALK_WINDOW_NPAGES   0x158u      /* how many pages */
#define TALK_WINDOW_PAGE     0x15Cu      /* the page it types */
#define TALK_WINDOW_READ     0x16Cu      /* how far into it */
#define TALK_WINDOW_PAGE_SIZE 0x114u     /* a page's bytes */
#define TALK_WINDOW_PAGE_TEXT 0x100u     /* ... its text's room */
static uint32_t talk_window_rest(uint32_t ra, uint32_t text)
{
    const uint32_t w = text - TALK_WINDOW_TEXT;
    uint32_t pages, page, read, at, typed;
    if (ra != TALK_WINDOW_DRAW_AT && ra != TALK_WINDOW_DRAW_ROW) return 0;
    if (!xbox_guest_span(w, TALK_WINDOW_READ + 4u) || adx_word(w) != TALK_WINDOW_CLASS) return 0;
    pages = adx_word(w + TALK_WINDOW_PAGES);
    page = adx_word(w + TALK_WINDOW_PAGE);
    read = adx_word(w + TALK_WINDOW_READ);
    if (!pages || page >= adx_word(w + TALK_WINDOW_NPAGES) || !read || read >= TALK_WINDOW_PAGE_TEXT) return 0;
    if (!xbox_guest_span_in(xbox_guest_ram(), pages, (page + 1ull) * TALK_WINDOW_PAGE_SIZE)) return 0;
    at = pages + page * TALK_WINDOW_PAGE_SIZE;
    for (typed = 0; typed < TALK_WINDOW_PAGE_TEXT && MEM8(text + typed); typed++) {}
    if (!typed || MEM8(text + typed - 1u) != MEM8(at + read - 1u)) return 0;
    return at + read;
}
/* ... the font call's own text (its seventh argument), into s_text. */
int text_line_now(void)
{
    const uint32_t text = MEM32(g_esp + 4u * FONT_CALL_ARGS);
    return text_line_more(text, talk_window_rest(MEM32(g_esp), text), &s_text);
}
/* ---- The graffiti editor's ticker (widescreen_menus.h, prompt_text.h) --------
 * sub_001284F0, the editor's ticker's draw (this in ecx; one argument, the
 * editor's mode, ret 4): it sets a viewport round the bar of static at the
 * top of the screen (80 to 560 across by 38 to 68 down, through the game's
 * device), measures the mode's help line (sub_0003D750, returning to
 * EDITOR_TICKER_MEASURE), moves its scroll on a pixel and starts it again
 * past the line's width, draws the line at once at EDITOR_TICKER_START
 * less the scroll (sub_0003D610, returning to EDITOR_TICKER_FIRST) and,
 * while that copy's end is in the window, again a width on (returning to
 * EDITOR_TICKER_SECOND); then it takes the viewport off. Nothing in it is
 * wrong: it was laid out for the console's screen, and names the console's
 * controls. Three things are done round it.
 *
 * In a widened scene its text is drawn between marks of its own for the
 * whole width in its own viewport (WIDE_MENU_PIECE_EDITOR_TICKER), so every
 * page of the font is squeezed alike, in the window where the game put it,
 * over the bar drawn across (editor_part_draw, above; known bug 77). The
 * squeezed line no longer reaches the window's ends, so the first copy's
 * call draws every copy that shows in the wider window, from its right end
 * as the game's comes on from its own (widescreen_menus_editor_copies, by
 * the line's turns, widescreen_menus_editor_turns), each through the font
 * call again, and the game's second copy's call draws nothing.
 *
 * In any style but Default the line is drawn with its controls' pictures
 * (the font call's override, below), which are wider than the names they
 * stand for. The game spaces its copies and starts again by the width it
 * measured, so its measure's call is given the line's width with its
 * pictures (prompt_text_width): each copy follows the last with the gap
 * the game left, and the scroll starts again as the next copy reaches the
 * first's place.
 *
 * The game's viewport cuts its text at the window's ends, but not a
 * picture, which the renderer draws over the frame: the window is marked
 * for the pictures before the line (nv2a_prompts.h, NV2A_PROMPT_WINDOW_TAG)
 * and none after the ticker. */
#define EDITOR_TICKER_MEASURE 0x00128582u  /* the ticker's measure's call's return address */
#define EDITOR_TICKER_FIRST   0x00128600u  /* its first copy's font call's */
#define EDITOR_TICKER_SECOND  0x0012865Eu  /* its second copy's */
#define EDITOR_TICKER_PIECE   0x001284F0u  /* a piece's measure, as a call of the ticker's own */
#define EDITOR_TICKER_START   0x001DA394u  /* the float the line starts at: 78 */
static struct {
    int on;                    /* the ticker's draw is running */
    int wide;                  /* ... between its marks, in a widened scene */
    int windowed;              /* a window is marked for its pictures */
    int copying;               /* its copies are being drawn: the font call is the ticker's own again */
    int copied;                /* the first copy's call drew them all: */
    int copies, turns;         /* ... how many, and the line's turns then */
    float x, at;               /* ... the game's x, and the first copy's */
    float width;               /* the line's width as its measure's call gave it */
} s_ticker;
static void editor_ticker_window(float left, float right)
{
    uint32_t words[NV2A_PROMPT_MARK_WORDS] = { NV2A_PROMPT_WINDOW_TAG, 0u, 0u, 0u };
    const uint32_t device = MEM32(D3D_DEVICE);
    memcpy(&words[1], &left, sizeof left);
    memcpy(&words[2], &right, sizeof right);
    if (device && prompt_buttons_push((uint8_t *)g_xbox_mem_offset, device, words, d3d_make_space))
        s_ticker.windowed = right > left;
}
/* sub_0003D750: the font's measure (scale, text; cdecl, the width a float
 * on the x87 stack). The ticker's call of it, for a line drawn with
 * pictures, is given the width so drawn, as is any measure of the game's
 * loaded text with names in it (prompt_text_find), such as the talk
 * window's of a line it centres; any other is the game's own. The pieces
 * are measured below the stack the caller left, as the font call's
 * override draws them. */
void sub_0003D750(void)
{
    uint8_t *m = (uint8_t *)g_xbox_mem_offset;
    const uint32_t esp = g_esp, ra = MEM32(esp), text = MEM32(esp + 8u);
    const float scale = bits_f32(MEM32(esp + 4u));
    const int ticker = s_ticker.on && ra == EDITOR_TICKER_MEASURE;
    PromptTextCalls c = { text_draw, text_measure, text_mark, NULL };
    PromptTextMatch line;
    TextCall t;
    uint32_t left;
    float width;
    sub_0003D750_gen();
    if (ticker) s_ticker.width = (float)g_fp_stack[g_fp_top & 7];
    if (!text_line(text, &line) || (!ticker && line.line != PROMPT_TEXT_FOUND)) return;
    memset(&t, 0, sizeof t);
    t.ra = ticker ? EDITOR_TICKER_PIECE : ra;
    c.ctx = &t;
    left = g_esp;
    g_esp = (esp - (line.len + 16u)) & ~15u;
    width = prompt_text_width(&line, m, xbox_guest_ram(), text, g_esp, scale, scale, &c);
    g_esp = left;
    if (!(width > 0.0f)) return;
    g_fp_stack[g_fp_top & 7] = (double)width;
    if (ticker) s_ticker.width = width;
}
/* The ticker's own font calls (above): 1 when the call was done here, its
 * `ret` with it; 0 for the font call's override to draw it. */
static int editor_ticker_text(void)
{
    const uint32_t esp = g_esp, ra = MEM32(esp);
    const float left = (float)MEM32(VIEW_NOW), right = left + (float)MEM32(VIEW_NOW + 8u);
    uint32_t a[FONT_CALL_ARGS];
    float at[WIDE_EDITOR_COPIES];
    int i, n, turns;
    if (ra != EDITOR_TICKER_FIRST && ra != EDITOR_TICKER_SECOND) return 0;
    if (ra == EDITOR_TICKER_SECOND) {
        if (!s_ticker.copied) return 0;
        g_esp = esp + 4u;
        return 1;
    }
    /* The window the game's viewport is now, for the line's pictures. */
    if (right > left && text_line_now()) editor_ticker_window(left, right);
    /* The line's turns are followed in 4:3 too, for a change of shape (F10)
     * while it scrolls. */
    turns = widescreen_menus_editor_turns(bits_f32(MEM32(esp + 4u)), bits_f32(MEM32(EDITOR_TICKER_START)));
    if (!s_ticker.wide) return 0;
    for (i = 0; i < (int)FONT_CALL_ARGS; i++) a[i] = MEM32(esp + 4u + 4u * (uint32_t)i);
    n = widescreen_menus_editor_copies(bits_f32(a[0]), s_ticker.width, left, right, nv2a_wide_squeeze(), turns,
                                       at);
    if (n < 0) return 0;
    s_ticker.copying = 1;
    for (i = 0; i < n; i++) {
        memcpy(&a[0], &at[i], sizeof at[i]);
        guest_call_cdecl(sub_0003D610, ra, (int)FONT_CALL_ARGS, a);
    }
    s_ticker.copying = 0;
    s_ticker.copied = 1;
    s_ticker.copies = n;
    s_ticker.turns = turns;
    s_ticker.x = bits_f32(MEM32(esp + 4u));
    s_ticker.at = n ? at[0] : 0.0f;
    g_esp = esp + 4u;   /* the call's `ret` */
    return 1;
}
extern void sub_001284F0_gen(void);
void sub_001284F0(void)
{
    static unsigned char told[2];   /* a line coming on, and one that has turned */
    int marked = nv2a_wide_scene() && wide_menu_mark(WIDE_MENU_PIECE_EDITOR_TICKER, NV2A_WIDE_HUD_WHOLE);
    memset(&s_ticker, 0, sizeof s_ticker);
    s_ticker.on = 1;
    s_ticker.wide = marked;
    sub_001284F0_gen();
    if (s_ticker.windowed) editor_ticker_window(0.0f, 0.0f);
    if (s_ticker.copied && s_ticker.copies && !told[s_ticker.turns > 0]) {
        told[s_ticker.turns > 0] = 1;
        recomp_log("[WIDE] the graffiti editor's ticker: its line, %.1f wide, %s: the game's at %.1f, "
                "drawn in %d %s from %.1f in the widened window (squeeze %.3f)\n", (double)s_ticker.width,
                s_ticker.turns > 0 ? "after its scroll started again" : "coming on", (double)s_ticker.x,
                s_ticker.copies, s_ticker.copies == 1 ? "copy" : "copies", (double)s_ticker.at,
                (double)nv2a_wide_squeeze());
    }
    wide_menu_unmark(WIDE_MENU_PIECE_EDITOR_TICKER, marked);
    s_ticker.on = 0;
}
/* sub_0012A640: the graffiti editor's parts' draw (called by its draw's
 * sub_0012B180), which draws each of the holder's 128 models that is shown
 * through the models' draw: while it runs in a widened scene, that draw
 * knows the editor's parts (editor_part_draw). Nothing in it is wrong: the
 * editor was laid out for the console's screen. */
extern void sub_0012A640_gen(void);
void sub_0012A640(void)
{
    const uint32_t holder = prompt_actor(WIDE_EDITOR_HOLDER);
    int began = widescreen_menus_editor_begin((const uint8_t *)g_xbox_mem_offset, xbox_guest_ram(), holder,
                                              nv2a_wide_scene());
    sub_0012A640_gen();
    widescreen_menus_editor_end(began);
}
/* The log's line for the game's loaded text drawn with pictures
 * (prompt_text_find): once for each font call that draws it, by its
 * return address, with what its names were the first time. */
#define LOADED_TEXT_CALLS 32
static void loaded_text_told(uint32_t ra, const PromptTextMatch *s, int marks, int art, const float f[4],
                             const float first[3])
{
    static uint32_t told[LOADED_TEXT_CALLS];
    static const char *const what[PROMPT_TEXT_WHATS] = {
        [PROMPT_TEXT_A] = "A", [PROMPT_TEXT_B] = "B", [PROMPT_TEXT_X] = "X", [PROMPT_TEXT_Y] = "Y",
        [PROMPT_TEXT_LTRIGGER] = "left trigger", [PROMPT_TEXT_RTRIGGER] = "right trigger",
        [PROMPT_TEXT_DPAD] = "D-pad", [PROMPT_TEXT_DPAD_ACROSS] = "D-pad across",
        [PROMPT_TEXT_DPAD_UPDOWN] = "D-pad up and down", [PROMPT_TEXT_LSTICK] = "left stick",
        [PROMPT_TEXT_LSTICK_ACROSS] = "left stick across", [PROMPT_TEXT_LSTICK_UPDOWN] = "left stick up and down",
    };
    char names[160];
    int i, k, len = 0;
    for (i = 0; i < LOADED_TEXT_CALLS && told[i] && told[i] != ra; i++) {}
    if (i == LOADED_TEXT_CALLS || told[i]) return;
    told[i] = ra;
    names[0] = 0;
    for (k = 0; k < s->n && len < (int)sizeof names; k++)
        len += snprintf(names + len, sizeof names - (size_t)len, "%s%s at byte %u", k ? ", " : "",
                        s->name[k].what < PROMPT_TEXT_WHATS && what[s->name[k].what] ? what[s->name[k].what] : "?",
                        (unsigned)s->name[k].at);
    recomp_log("[INPUT] button prompts: the game's loaded text, by the font call returning to %08X%s, "
            "drawn with %d picture%s in art %d (%s; %u bytes), from %.1f, %.1f at scale %.2f: the first at "
            "%.1f, %.1f, %.1f pixels across\n", (unsigned)ra,
            ra == TALK_WINDOW_DRAW_AT || ra == TALK_WINDOW_DRAW_ROW ? " (the talk window)" : "", marks,
            marks == 1 ? "" : "s", art, names, (unsigned)s->len, (double)f[0], (double)f[1], (double)f[3],
            (double)first[0], (double)first[1], (double)(2.0f * first[2]));
}
void sub_0003D610(void)
{
    static unsigned char told[256];
    uint8_t *m = (uint8_t *)g_xbox_mem_offset;
    const uint32_t esp = g_esp;
    PromptTextCalls c = { text_draw, text_measure, text_mark, NULL };
    TextCall t;
    float f[4];
    uint32_t i, text;
    int line;
    if (s_ticker.on && !s_ticker.copying && editor_ticker_text()) return;
    if (!text_line_now()) {
        sub_0003D610_gen();
        return;
    }
    memset(&t, 0, sizeof t);
    t.font = prompt_actor(FONT_ACTOR);
    if (!xbox_guest_span(t.font, FONT_PEN_Y + 4u)) {
        sub_0003D610_gen();
        return;
    }
    t.art = input_prompts_art_now();
    t.ra = MEM32(esp);
    for (i = 0; i < FONT_CALL_ARGS; i++) t.a[i] = MEM32(esp + 4u + 4u * i);
    memcpy(&f[0], &t.a[0], sizeof f[0]);
    memcpy(&f[1], &t.a[1], sizeof f[1]);
    memcpy(&f[2], &t.a[4], sizeof f[2]);
    memcpy(&f[3], &t.a[5], sizeof f[3]);
    text = t.a[6];
    line = s_text.line;
    c.ctx = &t;
    g_esp = (esp - (s_text.len + 16u)) & ~15u;
    /* Marked round its letters and pictures, which come after its last
     * piece: the renderer draws them at the letters' depth (prompt_text.h). */
    if (MEM32(D3D_DEVICE))
        prompt_buttons_line(m, MEM32(D3D_DEVICE), 1, d3d_make_space);
    prompt_text_draw(&s_text, m, xbox_guest_ram(), text, g_esp, f[0], f[1], f[2], f[3], &c);
    if (MEM32(D3D_DEVICE))
        prompt_buttons_line(m, MEM32(D3D_DEVICE), 0, d3d_make_space);
    if (line >= 0 && line < (int)sizeof told && !told[line] && t.marks) {
        told[line] = 1;
        recomp_log("[INPUT] button prompts: the game's line at %08X drawn with %d picture%s in art %d, "
                "from %.1f, %.1f at scale %.2f: the first at %.1f, %.1f, %.1f pixels across\n",
                (unsigned)prompt_text_lines[line].va, t.marks, t.marks == 1 ? "" : "s", t.art, (double)f[0],
                (double)f[1], (double)f[3], (double)t.first[0], (double)t.first[1],
                (double)(2.0f * t.first[2]));
    }
    if (line == PROMPT_TEXT_FOUND && t.marks) loaded_text_told(t.ra, &s_text, t.marks, t.art, f, t.first);
    g_esp = esp + 4u;   /* its `ret`: the caller takes its arguments off */
}
void sub_000131F0(void)
{
    uint32_t sv_eax, sv_ecx, sv_edx;
    photo_draw();               /* the game's draw, as in play while photo mode holds */
    sv_eax = g_eax;
    sv_ecx = g_ecx;
    sv_edx = g_edx;
    prompt_draw();
    g_eax = sv_eax;
    g_ecx = sv_ecx;
    g_edx = sv_edx;
}
/* The plain menus (widescreen_menus.h): each one's draw, its class's slot
 * +0xC with this in ecx, marks its frame for the side fill before the menu
 * draws, and its moving rectangles are found while it draws, until
 * widescreen_menus_fill_end. Each is the only draw of its class, entered
 * only through it, but the loading screen's two (+0xC, and +0x3C held
 * under a message box). pass is the draw's one argument, for the graffiti
 * menu. Playback is told of each draw, widened or not, for its steps'
 * waits (playback_menu_drew). */
static int wide_menu_fill(int plain, uint32_t pass)
{
    uint8_t *mem = (uint8_t *)g_xbox_mem_offset;
    if (widescreen_menus_plain_draws(mem, xbox_guest_ram(), plain, g_ecx, pass))
        playback_menu_drew(widescreen_menus_plain[plain].name, g_ecx);
    return widescreen_menus_fill(mem, xbox_guest_ram(), MEM32(D3D_DEVICE), plain, g_ecx, pass, nv2a_wide_scene(),
                                 d3d_make_space);
}
/* sub_0011DD10: the save and load menu's draw (class 0x1D8CD0). */
extern void sub_0011DD10_gen(void);
void sub_0011DD10(void)
{
    int began = wide_menu_fill(WIDE_PLAIN_SAVE, 0);
    sub_0011DD10_gen();
    widescreen_menus_fill_end(began);
}
/* sub_0011C070: Roboy's garage menu's draw (class 0x1D8638). */
extern void sub_0011C070_gen(void);
void sub_0011C070(void)
{
    int began = wide_menu_fill(WIDE_PLAIN_GARAGE, 0);
    sub_0011C070_gen();
    widescreen_menus_fill_end(began);
}
/* sub_0011FEB0: the garage's system menu's draw (class 0x1D9090). */
extern void sub_0011FEB0_gen(void);
void sub_0011FEB0(void)
{
    int began = wide_menu_fill(WIDE_PLAIN_SYSTEM, 0);
    sub_0011FEB0_gen();
    widescreen_menus_fill_end(began);
}
/* sub_0011CF10: the garage's options menu's draw (class 0x1D8898). */
extern void sub_0011CF10_gen(void);
void sub_0011CF10(void)
{
    int began = wide_menu_fill(WIDE_PLAIN_OPTIONS, 0);
    sub_0011CF10_gen();
    widescreen_menus_fill_end(began);
}
/* sub_0011D740: the garage's practice menu's draw (class 0x1D8C90). */
extern void sub_0011D740_gen(void);
void sub_0011D740(void)
{
    int began = wide_menu_fill(WIDE_PLAIN_PRACTICE, 0);
    sub_0011D740_gen();
    widescreen_menus_fill_end(began);
}
/* sub_0011F7D0: the garage's music menu's draw (class 0x1D8F88). */
extern void sub_0011F7D0_gen(void);
void sub_0011F7D0(void)
{
    int began = wide_menu_fill(WIDE_PLAIN_MUSIC, 0);
    sub_0011F7D0_gen();
    widescreen_menus_fill_end(began);
}
/* sub_0011C750: the garage's test run menu's draw (class 0x1D8798). */
extern void sub_0011C750_gen(void);
void sub_0011C750(void)
{
    int began = wide_menu_fill(WIDE_PLAIN_TEST_RUN, 0);
    sub_0011C750_gen();
    widescreen_menus_fill_end(began);
}
/* sub_0011A490: the test run's course screen's draw (class 0x1D7C20). */
extern void sub_0011A490_gen(void);
void sub_0011A490(void)
{
    int began = wide_menu_fill(WIDE_PLAIN_COURSE, 0);
    sub_0011A490_gen();
    widescreen_menus_fill_end(began);
}
/* sub_0011AC50: the garage's character select's draw (class 0x1D7D00). */
extern void sub_0011AC50_gen(void);
void sub_0011AC50(void)
{
    int began = wide_menu_fill(WIDE_PLAIN_CHARACTERS, 0);
    sub_0011AC50_gen();
    widescreen_menus_fill_end(began);
}
/* sub_00127080: the garage's graffiti menu's draw (class 0x1DA300, slot
 * +0xC; one argument, the pass, ret 4), filled on its pass 9 in its
 * states 4 and 8. */
extern void sub_00127080_gen(void);
void sub_00127080(void)
{
    int began = wide_menu_fill(WIDE_PLAIN_GRAFFITI, MEM32(g_esp + 4));
    sub_00127080_gen();
    widescreen_menus_fill_end(began);
}
/* sub_00066550: the loading screen's draw (class 0x1CB0A8; one argument,
 * ret 4), with the blue moving rectangles, filled while it's shown. */
extern void sub_00066550_gen(void);
void sub_00066550(void)
{
    int began = wide_menu_fill(WIDE_PLAIN_LOADING, 0);
    sub_00066550_gen();
    widescreen_menus_fill_end(began);
}
/* sub_00066660: the loading screen's other draw (class 0x1CB0A8, slot
 * +0x3C; one argument, ret 4), the one the task manager calls in its mode
 * +0x4C, set when loading ends with a message box up (a save's graffiti
 * that won't load): the screen held under the box, with its rectangles,
 * filled while its flag 0x08 is set (widescreen_menus.h). */
extern void sub_00066660_gen(void);
void sub_00066660(void)
{
    int began = wide_menu_fill(WIDE_PLAIN_LOADING_HELD, 0);
    sub_00066660_gen();
    widescreen_menus_fill_end(began);
}
/* sub_00071100: VS mode's setup screen's draw, its object's (class
 * 0x1CCA80, slot +0xC; one argument, the pass, ret 4). The screen's layout,
 * one full-screen picture, is fitted into the 4:3 screen with its panels'
 * shades, and its teal carried out to the screen's edges. Its draw (through
 * sub_0006FE40 or sub_00070060, which it jumps to) is flat quads and text
 * only: its 3D models, the Back among them, are its objects', each drawn
 * on its own from the game's list of objects. */
extern void sub_00071100_gen(void);
void sub_00071100(void)
{
    int began = wide_menu_fill(WIDE_PLAIN_VS, 0);
    sub_00071100_gen();
    widescreen_menus_fill_end(began);
}
/* The result screens (widescreen_menus.h): the choice's draw, its class's
 * slot +0xC (this in ecx; one argument, the pass, ret 4), marked whole for
 * the right edge on the passes it draws on. The race time's is marked the
 * same way, only in the result screen's modes, with its places moved
 * (below). Their banner is a sign (sub_000FC370). */
static void wide_result(int which, void (*gen)(void))
{
    unsigned piece = widescreen_menus_results[which].piece;
    int began = widescreen_menus_result((uint8_t *)g_xbox_mem_offset, xbox_guest_ram(), which, g_ecx,
                                        MEM32(g_esp + 4), nv2a_wide_scene());
    int marked = began && wide_menu_mark(piece, NV2A_WIDE_HUD_RIGHT);
    gen();
    wide_menu_unmark(piece, marked);
    widescreen_menus_result_end(which, began);
}
/* sub_0010F670: the result screen's choice's draw (class 0x1D24F0): the
 * return to title and restart icons, the grey static bar and its label. */
extern void sub_0010F670_gen(void);
void sub_0010F670(void)
{
    wide_result(WIDE_RESULT_CHOICE, sub_0010F670_gen);
}
/* sub_0010EC10: the race time's draw (class 0x1D23F0), the result screen's
 * under the banner (modes 4 and 6) and the race HUD's timer (modes 2 and 3),
 * which isn't moved. The result screen's is marked as the choice is and,
 * for its draw only, its mode's places moved right so its right end comes
 * under the banner's (widescreen_menus_result_time_begin), then put back as
 * they were. */
extern void sub_0010EC10_gen(void);
void sub_0010EC10(void)
{
    uint8_t *mem = (uint8_t *)g_xbox_mem_offset;
    uint32_t self = g_ecx;
    WideTimePlaces places;
    int began = widescreen_menus_result(mem, xbox_guest_ram(), WIDE_RESULT_TIME, self, MEM32(g_esp + 4),
                                        nv2a_wide_scene());
    int marked = began && wide_menu_mark(WIDE_MENU_PIECE_TIME, NV2A_WIDE_HUD_RIGHT);
    int moved = began && widescreen_menus_result_time_begin(mem, xbox_guest_ram(), self, &places);
    sub_0010EC10_gen();
    widescreen_menus_result_time_end(mem, xbox_guest_ram(), &places, moved);
    wide_menu_unmark(WIDE_MENU_PIECE_TIME, marked);
    widescreen_menus_result_end(WIDE_RESULT_TIME, began);
}
/* sub_0007DA30: the title's draw (class 0x1CCEF8; one argument, ret 4),
 * by its state (+0x44): the scene is widened from its first frame (the
 * flow's scene, above; with JSRF_WIDE_TITLE=0, from its first "please press
 * start" on). Widened, in every state but the
 * city's, the bars it draws go across, between marks
 * (widescreen_menus_title_bars): its opening parks its tall bars just past
 * the 4:3 edges and sweeps them in, so stretched across they come in from
 * the screen's edges; the rest is drawn as it is, and the city, another
 * object's, fills the sides. */
extern void sub_0007DA30_gen(void);
void sub_0007DA30(void)
{
    int bars;
    widescreen_menus_title((uint8_t *)g_xbox_mem_offset, xbox_guest_ram(), g_ecx, jsrf_now());
    bars = widescreen_menus_title_bars((uint8_t *)g_xbox_mem_offset, xbox_guest_ram(), g_ecx, nv2a_wide_scene())
        && wide_menu_mark(WIDE_MENU_PIECE_BARS, NV2A_WIDE_HUD_BARS);
    sub_0007DA30_gen();
    wide_menu_unmark(WIDE_MENU_PIECE_BARS, bars);
}
/* sub_0007D8B0: the title's state 6 draw (this in ecx, ret), the city with
 * the top-left "please press start", its pack's model 1, which goes to the
 * left edge, and the logo at the bottom right, its pack's model 0, which
 * goes to the right edge (widescreen_menus_part). */
extern void sub_0007D8B0_gen(void);
void sub_0007D8B0(void)
{
    int began = widescreen_menus_title_press_begin((uint8_t *)g_xbox_mem_offset, xbox_guest_ram(),
                                                   g_ecx, nv2a_wide_scene());
    sub_0007D8B0_gen();
    widescreen_menus_title_press_end(began);
}


