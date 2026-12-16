/* The HUD pieces drawn with the game's own calls: the graffiti soul
 * indicator's badge, and the mark that a recording plays. Moved from
 * port/recomp_manual.c as it was. */

#include "overrides.h"
#include "playback_mark.h"
#include "soul_indicator.h"
#include "pad.h"
#include "widescreen_hud.h"

/* ---- the graffiti soul indicator's badge (soul_indicator.h) -----------------
 * The game has no badge to show while a soul challenge is on track, so the
 * gauge's override, above, draws one after the gauge: nothing in the
 * gauge's function, the recompiler or the runtime is wrong, and this adds
 * to what the HUD draws, as Music info in pause adds to the pause menus.
 * soul_indicator_frame gives the quad (its place, size, fade and red); this
 * draws it the way the gauge draws its own 1-quad batch, with the game's
 * calls: its states (alpha test off, blending on, no texture on stage 1,
 * the badge's texture on stage 0, each set only when the game's cache of
 * it differs, and the cache written), one quad through a batch, at the
 * gauge's z, and the states put back. The badge is drawn white (spriteice,
 * 11:21 UTC on 2026-11-17): stage 0's colour is the dot product of the
 * texture's and the diffuse's, each taken as -1 to 1, with the diffuse
 * green alone, which gives twice the texture's green less one. The badge
 * is cyan, its red near nothing, so its green is its brightness: white
 * where it is cyan, its outlines and figure dark. Its alpha is the
 * texture's times the diffuse's, the fade. While it is red, the same quad
 * again through a second batch, with stage 0's colour the diffuse (red) and
 * its alpha the texture's times the diffuse's, so the badge blends to red,
 * the white showing through. Stage 0's six states are read from D3D's copy
 * before and put back after, so the game's cache of the mode it set them
 * with stays true. Its own two batches, made once from the game's factory
 * as the HUD's pieces make theirs, so the gauge's vertex buffer isn't
 * locked a second time in a frame, and the red's begin doesn't lock the
 * buffer the white's draw still uses. It is a HUD piece of its own (WIDE_HUD_SOUL), so
 * widescreen takes it to the left edge, Display > HUD scale sizes it, and
 * Disable HUD hides it. Once a pass of the game's loop (soul_indicator_once),
 * as the gauge can draw on more than one of the walk's passes. Every call is
 * through a vtable, stdcall with the object first, the callee popping; the
 * scratch for the quad, the six states and the factory's out is below the
 * stack the gauge left, as music_info_draw takes its. tests/soul_indicator
 * checks the quad and its vertices; what it looks like needs the game, the
 * test build's steps. */
#define HUD_BLEND_SET      0x001FA1D0u  /* the blending last set through DEV_BLEND */
#define HUD_NO_TEXTURE     0xFFFFFFFFu
#define HUD_FACTORY        0x00251D74u  /* -> the quad batches' factory (vtable 0x1E13F0) */
#define HUD_FACTORY_MAKE   0x24u        /* (factory, quads, 0, -> the batch made): < 0 failed */
#define HUD_BATCH_BEGIN    0x0Cu        /* (batch): locks its vertices, < 0 when it can't */
#define HUD_BATCH_END      0x10u        /* (batch): unlocks them, and gives the count */
#define HUD_BATCH_ADD      0x14u        /* (batch, -> the vertices, mode) */
#define HUD_BATCH_ADD_QUAD 0u           /* the add's mode: a whole quad, four vertices */
#define HUD_BATCH_Z        0x20u        /* (batch, z, step): the z its adds take */
#define HUD_BATCH_DRAW     0x28u        /* (batch, count) */
#define HUD_TEXTURE_NONE   0xFFFFFFFFu  /* what its lookup gives for a hash it hasn't */
#define D3D_STAGE_STATES   0x0019DEE0u  /* D3D's copy of stage 0's states, a dword each */
#define D3D_STAGE_OPS      6            /* the states set through DEV_STAGE_OPS: D3D_COLORARG1 to D3D_ALPHAOP */
#define D3D_COLOROP        0x30u
#define D3D_COLORARG1      0x38u
#define D3D_COLORARG2      0x3Cu
#define D3D_ALPHAOP        0x40u
#define D3D_ALPHAARG1      0x48u
#define D3D_ALPHAARG2      0x4Cu
#define D3D_TA_DIFFUSE     0u
#define D3D_TA_TEXTURE     2u
#define D3D_OP_SELECTARG2  3u
#define D3D_OP_MODULATE    4u
/* The Xbox's own numbering: its two bump map ops are at the end (25 and 26,
 * as SetTextureStageState at 0x18F2B3 and the game's stage modes at
 * 0x14FFDE take them), so the dot product is 22, where the PC's is 24. */
#define D3D_OP_DOTPRODUCT3 22u
#define SOUL_BADGE         0x58646C0Au  /* the badge's texture, in the Misc set */
#define SOUL_Z             0x3FB33333u  /* 1.4f, the gauge's 1-quad batch's z */
#define SOUL_SCRATCH       0x80u        /* the quad (SOUL_QUAD_BYTES), then six dwords */
/* The return addresses: each just after the gauge's own call that the
 * badge's stands for (sub_0010D480, and its constructor's for the texture
 * and the batch), and the main loop's stage 0 call (sub_00013A80) for the
 * stage's six, which the gauge doesn't set. */
#define SOUL_ALPHA_OFF_RET  0x0010D4D1u
#define SOUL_BLEND_ON_RET   0x0010D4F6u
#define SOUL_STAGE1_RET     0x0010D519u
#define SOUL_STAGE0_RET     0x0010D543u
#define SOUL_BEGIN_RET      0x0010D554u
#define SOUL_ADD_RET        0x0010D56Du
#define SOUL_END_RET        0x0010D579u
#define SOUL_Z_RET          0x0010D594u
#define SOUL_DRAW_RET       0x0010D5A1u
#define SOUL_BLEND_BACK_RET 0x0010D7B9u
#define SOUL_ALPHA_ON_RET   0x0010D7C9u
#define SOUL_LOOKUP_RET     0x0010D094u
#define SOUL_MAKE_RET       0x0010D056u
#define SOUL_STAGE_OPS_RET  0x00013DE2u
extern void sub_0006E130(void);   /* the texture manager's lookup: thiscall, (hash) */

/* A call through slot slot of args[0]'s vtable, stdcall with the object
 * first: g_eax after it, or 0 and *ok cleared when the slot isn't the game's
 * code (said once in the log). */
static uint32_t soul_vcall(uint32_t slot, uint32_t ra, int nargs, const uint32_t *args, int *ok)
{
    uint32_t va = adx_word(adx_word(args[0]) + slot);
    recomp_func_t fn = recomp_lookup_manual(va);
    if (!fn) fn = recomp_lookup(va);
    if (!fn) {
        static int said;
        if (!said++)
            recomp_log(RL_INFO, SOUL, " %08X's slot +%X is %08X, not the game's code: no badge\n",
                    args[0], slot, va);
        *ok = 0;
        return 0;
    }
    return guest_call_cdecl(fn, ra, nargs, args);
}

/* The badge's two batches, made once from the game's factory, with the
 * scratch for its out: 0 when the factory gave none (said once). */
static int soul_batches(uint32_t *batch, uint32_t scratch, int *ok)
{
    int k;
    for (k = 0; k < 2 && *ok; k++) {
        uint32_t a[4] = { adx_word(HUD_FACTORY), 1, 0, scratch };
        int32_t hr;
        if (batch[k]) continue;
        MEM32(scratch) = 0;
        hr = (int32_t)soul_vcall(HUD_FACTORY_MAKE, SOUL_MAKE_RET, 4, a, ok);
        batch[k] = *ok && hr >= 0 ? adx_word(scratch) : 0;
        if (*ok && !batch[k]) {
            recomp_log(RL_INFO, SOUL, " the factory at %08X gave no batch (%08X): no badge\n", a[0],
                    (uint32_t)hr);
            *ok = 0;
        }
    }
    return *ok;
}

/* One quad through batch: the gauge's z, then begin, the add, end and draw,
 * as the gauge draws its 1-quad batch (it sets its z after its draw, for its
 * next; set before, the first draw has it too). */
static void soul_batch(uint32_t batch, uint32_t quad, int *ok)
{
    uint32_t a[3] = { batch, SOUL_Z, 0 }, count;
    soul_vcall(HUD_BATCH_Z, SOUL_Z_RET, 3, a, ok);
    if (!*ok || (int32_t)soul_vcall(HUD_BATCH_BEGIN, SOUL_BEGIN_RET, 1, a, ok) < 0 || !*ok)
        return;
    a[1] = quad;
    a[2] = HUD_BATCH_ADD_QUAD;
    soul_vcall(HUD_BATCH_ADD, SOUL_ADD_RET, 3, a, ok);
    count = soul_vcall(HUD_BATCH_END, SOUL_END_RET, 1, a, ok);
    a[1] = count;
    if (*ok) soul_vcall(HUD_BATCH_DRAW, SOUL_DRAW_RET, 2, a, ok);
}

/* Stage 0's six states (D3D_COLORARG1 to D3D_ALPHAOP, in soul_draw's order)
 * through the device, from six dwords at at. */
static void soul_stage_ops(uint32_t dev, uint32_t at, int *ok)
{
    const uint32_t a[3] = { dev, 0, at };
    soul_vcall(DEV_STAGE_OPS, SOUL_STAGE_OPS_RET, 3, a, ok);
}

/* The states a HUD piece drawn as the gauge is draws with, each set only
 * when the game's cache differs: alpha testing off, blending on, tex on
 * stage 0 (HUD_NO_TEXTURE for none) and none on stage 1, then stage 0's
 * ops (hud_stage_ops, which keeps them as they were the first time).
 * hud_states_end puts back the ops and the blending, and alpha testing on,
 * as the gauge puts its back. ops is guest scratch for the six. */
typedef struct { uint32_t dev, ops, blend, kept[D3D_STAGE_OPS]; int kept_yet; } HudStates;
static void hud_stage_ops(HudStates *s, const uint32_t *value, int *ok)
{
    static const uint32_t state[D3D_STAGE_OPS] = { D3D_COLORARG1, D3D_COLORARG2, D3D_COLOROP,
                                                   D3D_ALPHAARG1, D3D_ALPHAARG2, D3D_ALPHAOP };
    int k;
    for (k = 0; k < D3D_STAGE_OPS; k++) {
        if (!s->kept_yet) s->kept[k] = MEM32(D3D_STAGE_STATES + state[k]);
        MEM32(s->ops + 4u * (uint32_t)k) = value[k];
    }
    s->kept_yet = 1;
    soul_stage_ops(s->dev, s->ops, ok);
}
static void hud_states_begin(HudStates *s, uint32_t dev, uint32_t ops, uint32_t tex, const uint32_t *value,
                             int *ok)
{
    uint32_t a[3];
    int k;
    s->dev = dev;
    s->ops = ops;
    s->kept_yet = 0;
    a[0] = dev;
    a[1] = 0;
    soul_vcall(DEV_ALPHA_TEST, SOUL_ALPHA_OFF_RET, 2, a, ok);
    s->blend = MEM32(HUD_BLEND_SET);
    if (s->blend != 1) {
        MEM32(HUD_BLEND_SET) = 1;
        a[1] = 1;
        soul_vcall(DEV_BLEND, SOUL_BLEND_ON_RET, 2, a, ok);
    }
    for (k = 1; k >= 0; k--) {
        uint32_t cache = k ? GAME_STAGE1_SET : GAME_STAGE0_SET, want = k ? HUD_NO_TEXTURE : tex;
        if (MEM32(cache) == want) continue;
        MEM32(cache) = want;
        a[1] = (uint32_t)k;
        a[2] = want;
        soul_vcall(DEV_SET_TEXTURE, k ? SOUL_STAGE1_RET : SOUL_STAGE0_RET, 3, a, ok);
    }
    hud_stage_ops(s, value, ok);
}
static void hud_states_end(HudStates *s, int *ok)
{
    uint32_t a[2];
    int k;
    for (k = 0; k < D3D_STAGE_OPS; k++) MEM32(s->ops + 4u * (uint32_t)k) = s->kept[k];
    soul_stage_ops(s->dev, s->ops, ok);
    a[0] = s->dev;
    if (s->blend != 1) {
        MEM32(HUD_BLEND_SET) = s->blend;
        a[1] = s->blend;
        soul_vcall(DEV_BLEND, SOUL_BLEND_BACK_RET, 2, a, ok);
    }
    a[1] = 1;
    soul_vcall(DEV_ALPHA_TEST, SOUL_ALPHA_ON_RET, 2, a, ok);
}

void soul_draw(uint32_t pass)
{
    static const uint32_t white[D3D_STAGE_OPS] = { D3D_TA_TEXTURE, D3D_TA_DIFFUSE, D3D_OP_DOTPRODUCT3,
                                       D3D_TA_TEXTURE, D3D_TA_DIFFUSE, D3D_OP_MODULATE };
    static const uint32_t red[D3D_STAGE_OPS] = { D3D_TA_TEXTURE, D3D_TA_DIFFUSE, D3D_OP_SELECTARG2,
                                     D3D_TA_TEXTURE, D3D_TA_DIFFUSE, D3D_OP_MODULATE };
    static uint32_t batch[2];   /* the white pass's, and the red's */
    static int given_up, said_texture;
    uint8_t *m = (uint8_t *)g_xbox_mem_offset;
    uint32_t scratch, dev, tex, sv_ecx = g_ecx, a[1];
    int ok = 1, marked;
    HudStates st;
    SoulQuad q;
    if (given_up || !soul_indicator_once(s_loop_passes, pass)
     || !soul_indicator_frame(m, xbox_guest_ram(), jsrf_now(), &q))
        return;
    dev = adx_word(GAME_DEVICE);
    g_ecx = GAME_TEXTURES;
    a[0] = SOUL_BADGE;
    tex = guest_call_cdecl(sub_0006E130, SOUL_LOOKUP_RET, 1, a);
    g_ecx = sv_ecx;
    if (tex == HUD_TEXTURE_NONE || !dev) {
        if (!said_texture++)
            recomp_log(RL_INFO, SOUL, " not drawn: the badge's texture %08X is %08X, the device "
                    "%08X\n", SOUL_BADGE, tex, dev);
        return;
    }
    if (!xbox_guest_span(g_esp - SOUL_SCRATCH, SOUL_SCRATCH)) return;
    const GuestStack stack = guest_scratch(SOUL_SCRATCH);
    scratch = g_esp;
    if (!soul_batches(batch, scratch, &ok)) {
        given_up = 1;
        guest_stack_restore(stack);
        return;
    }
    marked = wide_hud_begin(WIDE_HUD_SOUL);
    /* The badge, white at its fade; then, while red shows, red over it;
     * then the states as they were. */
    hud_states_begin(&st, dev, scratch + SOUL_QUAD_BYTES, tex, white, &ok);
    soul_indicator_vertices(m, scratch, &q, q.colour);
    if (ok) soul_batch(batch[0], scratch, &ok);
    if (ok && q.red > 0.0f) {
        hud_stage_ops(&st, red, &ok);
        soul_indicator_vertices(m, scratch, &q, q.red_colour);
        if (ok) soul_batch(batch[1], scratch, &ok);
    }
    hud_states_end(&st, &ok);
    wide_hud_end(WIDE_HUD_SOUL, marked);
    guest_stack_restore(stack);
    if (!ok) given_up = 1;
}

/* ---- the mark that a recording plays (playback_mark.h) ---------------------
 * While a recording plays, a disc with a play sign at the middle of the
 * HUD's left edge, which turns green, red or blue as the play ends. Drawn
 * after the soul badge, once a pass of the game's loop, the same way as it
 * (soul_draw's calls, states and return addresses), but with no texture:
 * stage 0's colour and alpha are the diffuse's, which is the quads' colour
 * at the fade (playback_mark_vertices). Its batch, of PB_MARK_QUADS quads,
 * is made once from the game's factory; each quad goes in with an add of
 * its own. A HUD piece of its own (WIDE_HUD_MARK), so widescreen takes it to
 * the left edge, Display > HUD scale sizes it, and Disable HUD hides it. Its
 * time is pad_now's, as playback's end of a play. */
#define MARK_SCRATCH (PB_MARK_BYTES + 0x20u)    /* the quads, then six dwords */
void mark_draw(void)
{
    static const uint32_t plain[D3D_STAGE_OPS] = { D3D_TA_TEXTURE, D3D_TA_DIFFUSE, D3D_OP_SELECTARG2,
                                       D3D_TA_TEXTURE, D3D_TA_DIFFUSE, D3D_OP_SELECTARG2 };
    static uint32_t batch;
    static unsigned drawn_in = ~0u;
    static int given_up;
    uint8_t *m = (uint8_t *)g_xbox_mem_offset;
    uint32_t scratch, dev, a[4], count;
    int ok = 1, marked, k;
    HudStates st;
    PbMarkShape sh;
    if (given_up || drawn_in == s_loop_passes) return;
    if (!playback_mark(pad_now(), &sh)) return;
    drawn_in = s_loop_passes;
    dev = adx_word(GAME_DEVICE);
    if (!dev) return;
    const GuestStack stack = guest_scratch(MARK_SCRATCH);
    scratch = g_esp;
    if (!batch) {
        int32_t hr;
        a[0] = adx_word(HUD_FACTORY);
        a[1] = PB_MARK_QUADS;
        a[2] = 0;
        a[3] = scratch;
        MEM32(scratch) = 0;
        hr = (int32_t)soul_vcall(HUD_FACTORY_MAKE, SOUL_MAKE_RET, 4, a, &ok);
        batch = ok && hr >= 0 ? adx_word(scratch) : 0;
        if (!batch) {
            recomp_log(RL_INFO, PLAYBACK, " the mark: the factory at %08X gave no batch (%08X): no mark\n", a[0],
                    (uint32_t)hr);
            given_up = 1;
            guest_stack_restore(stack);
            return;
        }
    }
    marked = wide_hud_begin(WIDE_HUD_MARK);
    /* The gauge's states, as soul_draw sets them, with no texture. */
    hud_states_begin(&st, dev, scratch + PB_MARK_BYTES, HUD_NO_TEXTURE, plain, &ok);
    playback_mark_vertices(m, scratch, &sh);
    /* The quads through the batch: its z, begin, an add each, end, draw. */
    a[0] = batch;
    a[1] = SOUL_Z;
    a[2] = 0;
    soul_vcall(HUD_BATCH_Z, SOUL_Z_RET, 3, a, &ok);
    if (ok && (int32_t)soul_vcall(HUD_BATCH_BEGIN, SOUL_BEGIN_RET, 1, a, &ok) >= 0 && ok) {
        for (k = 0; k < PB_MARK_QUADS && ok; k++) {
            a[1] = scratch + (uint32_t)k * (PB_MARK_BYTES / PB_MARK_QUADS);
            a[2] = HUD_BATCH_ADD_QUAD;
            soul_vcall(HUD_BATCH_ADD, SOUL_ADD_RET, 3, a, &ok);
        }
        count = soul_vcall(HUD_BATCH_END, SOUL_END_RET, 1, a, &ok);
        a[1] = count;
        if (ok) soul_vcall(HUD_BATCH_DRAW, SOUL_DRAW_RET, 2, a, &ok);
    }
    hud_states_end(&st, &ok);
    wide_hud_end(WIDE_HUD_MARK, marked);
    guest_stack_restore(stack);
    if (!ok) given_up = 1;
}
/* sub_0010DC60: the spray can's model and its count's digits (class
 * 0x1D2370), on the right. */
extern void sub_0010DC60_gen(void);
OVERRIDE(0010DC60)
{
    int marked = wide_hud_begin(WIDE_HUD_CAN);
    sub_0010DC60_gen();
    wide_hud_end(WIDE_HUD_CAN, marked);
}
/* sub_00109B70: the boost icon (class 0x1D2060), a model, on the right. */
extern void sub_00109B70_gen(void);
OVERRIDE(00109B70)
{
    int marked = wide_hud_begin(WIDE_HUD_BOOST);
    sub_00109B70_gen();
    wide_hud_end(WIDE_HUD_BOOST, marked);
}
/* sub_00102DB0: a digit and the icon it picks (class 0x1D1E18), 530 to 585. */
extern void sub_00102DB0_gen(void);
OVERRIDE(00102DB0)
{
    int marked = wide_hud_begin(WIDE_HUD_DIGIT);
    sub_00102DB0_gen();
    wide_hud_end(WIDE_HUD_DIGIT, marked);
}
/* sub_00103AE0: two digits and an icon (class 0x1D1E58), 472 to 585. */
extern void sub_00103AE0_gen(void);
OVERRIDE(00103AE0)
{
    int marked = wide_hud_begin(WIDE_HUD_DIGITS);
    sub_00103AE0_gen();
    wide_hud_end(WIDE_HUD_DIGITS, marked);
}
/* sub_001040B0: two two-digit numbers (class 0x1D1E98), 500 to 604, made on
 * demand and shown for two seconds. */
extern void sub_001040B0_gen(void);
OVERRIDE(001040B0)
{
    int marked = wide_hud_begin(WIDE_HUD_NUMBERS);
    sub_001040B0_gen();
    wide_hud_end(WIDE_HUD_NUMBERS, marked);
}
/* sub_000FFFD0: the score and trick count (class 0x1D1CB0), on the left,
 * whose digits slide in from past the screen's edge, and its label, which
 * it writes with the font call (WIDE_HUD_TEXT). */
extern void sub_000FFFD0_gen(void);
OVERRIDE(000FFFD0)
{
    int marked = wide_hud_begin(WIDE_HUD_SCORE);
    sub_000FFFD0_gen();
    wide_hud_end(WIDE_HUD_SCORE, marked);
}
/* sub_00101F20: the trick's name (class 0x1D1D90), on the left. */
extern void sub_00101F20_gen(void);
OVERRIDE(00101F20)
{
    int marked = wide_hud_begin(WIDE_HUD_TRICK);
    sub_00101F20_gen();
    wide_hud_end(WIDE_HUD_TRICK, marked);
}
/* sub_0010A750: a seven-digit number that rolls upward when it changes
 * (class 0x1D20A0), at the top left. It sets a viewport of its own, 159 by
 * 19, which cuts off the roll, and puts the player's back after
 * (NV2A_WIDE_HUD_OWN_VIEW). */
extern void sub_0010A750_gen(void);
OVERRIDE(0010A750)
{
    int marked = wide_hud_begin(WIDE_HUD_ROLLING);
    sub_0010A750_gen();
    wide_hud_end(WIDE_HUD_ROLLING, marked);
}
/* sub_001045D0: a message that slides in from past the left edge (class
 * 0x1D1ED8), drawn with the font call alone (WIDE_HUD_TEXT). */
extern void sub_001045D0_gen(void);
OVERRIDE(001045D0)
{
    int marked = wide_hud_begin(WIDE_HUD_MESSAGE);
    sub_001045D0_gen();
    wide_hud_end(WIDE_HUD_MESSAGE, marked);
}
/* sub_00104AB0: a label and a three-digit number in the middle of the
 * screen (class 0x1D1F18), shown for two seconds when the number changes.
 * The HUD manager makes it (sub_001047B0, from sub_001077D0), under the
 * narrow root 0x1163 rather than itself; it stays in the middle in
 * widescreen, and is marked there for HUD scale (NV2A_WIDE_HUD_MIDDLE). */
extern void sub_00104AB0_gen(void);
OVERRIDE(00104AB0)
{
    int marked = wide_hud_begin(WIDE_HUD_COUNTER);
    sub_00104AB0_gen();
    wide_hud_end(WIDE_HUD_COUNTER, marked);
}
