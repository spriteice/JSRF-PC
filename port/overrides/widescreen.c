/* Widescreen: the scene's projection, the boost's heat haze widened with it
 * (known bug 2), the HUD at the screen's edges, and the menus laid out for
 * it. Moved from port/recomp_manual.c as it was. */

#include "overrides.h"
#include "pad.h"
#include "widescreen_menus.h"
#include "widescreen_hud.h"

/* ---- widescreen -------------------------------------------------------------
 *
 * The title draws 4:3 and never asks the console whether the TV is 16:9 (its
 * one XGetVideoFlags call, at 0x18AEC6, is about PAL-60). Its camera is the
 * graphics device class at vtable 0x1E0F00:
 *
 *   +0x7C SetCamera(angle, near, far), sub_00153FE0: +0x48 the horizontal
 *         field of view (0x10000 = 360 degrees), +0x54 tan(hfov/2), +0x50
 *         the projection distance in pixels; then
 *   sub_00153A90, the culling frustum: per side plane a slope (tan, at
 *         0x264E84 = -tan and 0x264E8C = +tan) and a sphere-radius factor
 *         (sec = sqrt(1 + tan^2), 0x264E80 / 0x264E88) -- the vertical
 *         planes at 0x264E78.. are separate;
 *   sub_00153EC0, the projection: the static matrix at 0x22E6B8, whose
 *         m00 is a constant 1.0 and whose field of view rides in w (m23 =
 *         tan), copied to 0x264EF8 for the shaders and passed to
 *         D3DDevice_SetTransform(D3DTS_PROJECTION = 1 on Xbox).
 *   +0x6C SetTransform(state, matrix) (sub_00154420): any other matrix the
 *         title sets explicitly.
 *
 * Widescreen (nv2a_widescreen(): RECOMP_WIDESCREEN, or Display > Aspect
 * ratio) keeps the vertical field of view and widens the horizontal one to
 * the shape chosen there (nv2a_wide_aspect): m00 = s = (4/3) / that shape
 * (0.75 at 16:9) for every perspective projection, and the side planes'
 * slope / s so the title culls against what is now on screen. The 640x480
 * frame then holds the wide view squeezed, and the window shows it at its
 * shape; the renderer squeezes the 2D overlays (nv2a_gl.c) so they keep
 * their shape. JSRF_WIDE_LOG=1 logs the projections the title sets. */
static int wide_log(void)
{
    return sw_given(SW_JSRF_WIDE_LOG);
}
int wide_proj(void)
{
    return nv2a_wide_scene();
}
#define PROJECTION_M00   0x0022E6B8u  /* the projection's static matrix (sub_00153EC0): its m00 */
#define WIDE_SQUEEZE_16_9 0.75f       /* 4:3 over 16:9 */
#define DEV_MATRIX_TOP   0x64u        /* the device's: -> its matrix stack's top */
#define TS_TOP           0xFFFFFFFFu  /* SetTransform's matrix: the stack's top */
#define TS_PROJECTION    1u           /* D3DTS_PROJECTION, as the Xbox numbers it */
#define WIDE_SAID_MOST   40

extern void sub_00153EC0_gen(void);
void sub_00153EC0(void)
{
    float *m00 = (float *)((uint8_t *)g_xbox_mem_offset + PROJECTION_M00);
    if (wide_log()) {
        static uint32_t said;
        if (g_ecx != said && xbox_guest_span(g_ecx, 4)) {
            said = g_ecx;
            recomp_log("[WIDE] t=%.1f camera device %08X, vtable %08X\n", pad_now(), g_ecx,
                    *(uint32_t *)((uint8_t *)g_xbox_mem_offset + g_ecx));
        }
    }
    s_cam_dev = g_ecx;
    s_wide_applied = nv2a_wide_scene();
    s_wide_squeeze_applied = nv2a_wide_squeeze();
    float want = wide_proj() ? nv2a_wide_squeeze() : 1.0f;
    /* Only over what was there: the title's 1.0, or what this last put. */
    static float put = WIDE_SQUEEZE_16_9;
    if ((*m00 == 1.0f || *m00 == put) && *m00 != want) {
        if (wide_log())
            recomp_log("[WIDE] t=%.1f camera projection m00 %.2f -> %.2f\n",
                    pad_now(), *m00, want);
        *m00 = want;
    }
    if (want != 1.0f) put = want;
    sub_00153EC0_gen();
}

extern void sub_00153A90_gen(void);
void sub_00153A90(void)
{
    sub_00153A90_gen();
    if (wide_proj()) {
        float *f = (float *)((uint8_t *)g_xbox_mem_offset + VIEW_PLANES);
        /* f[2] = sec at 0x264E80, f[3] = -tan, f[4] = sec, f[5] = +tan */
        float t = f[5] * (1.0f / nv2a_wide_squeeze());   /* x 4/3 at 16:9 */
        float sec = sqrtf(1.0f + t * t);
        f[2] = sec; f[3] = -t; f[4] = sec; f[5] = t;
        { static float said;
          if (wide_log() && t != said) {
              said = t;
              recomp_log("[WIDE] t=%.1f culling: side slope %.4f (camera tan %.4f), radius factor %.4f\n",
                      pad_now(), t, t * nv2a_wide_squeeze(), sec);
          } }
    }
}

extern void sub_00154420_gen(void);
void sub_00154420(void)
{
    uint8_t *m = (uint8_t *)g_xbox_mem_offset;
    uint32_t self = *(uint32_t *)(m + g_esp + 4);
    uint32_t state = *(uint32_t *)(m + g_esp + 8);
    uint32_t mat = *(uint32_t *)(m + g_esp + 12);
    float *mf = NULL, keep[4];
    int i;
    if (state == TS_PROJECTION && wide_proj()) {
        if (mat == TS_TOP && xbox_guest_span(self, DEV_MATRIX_TOP + 4u)) {
            uint32_t top = *(uint32_t *)(m + self + DEV_MATRIX_TOP);
            if (xbox_guest_span(top, 4u))
                mat = *(uint32_t *)(m + top);
        }
        if (xbox_guest_span(mat, MATRIX_SIZE)) {
            float *p = (float *)(m + mat);
            /* Perspective: w comes from z (m23) and not from the constant
             * (m33). An orthographic projection is a 2D overlay -- left to
             * the renderer. */
            if (p[11] != 0.0f && p[15] == 0.0f) {
                mf = p;
                for (i = 0; i < 4; i++) { keep[i] = p[i * 4]; p[i * 4] *= nv2a_wide_squeeze(); }
            }
            if (wide_log()) {
                static int n;
                if (n++ < WIDE_SAID_MOST)
                    recomp_log("[WIDE] t=%.1f SetTransform(PROJECTION) %08X: %s m00 %.3f m11 %.3f "
                            "m22 %.3f m23 %.3f m32 %.3f m33 %.3f\n", pad_now(), mat,
                            mf ? "perspective, widened" : "not perspective, left",
                            mf ? keep[0] : p[0], p[5], p[10], p[11], p[14], p[15]);
            }
        }
    }
    sub_00154420_gen();
    if (mf)
        for (i = 0; i < 4; i++) mf[i * 4] = keep[i];
}

/* ---- the boost's heat haze, widened with the camera (known bug 2) --------
 * While a jet boost lasts, the world is drawn into a copy, and
 * sub_000A2960 (the camera class's draw, vtable 0x1CD518 slot +0xC) lays a
 * haze over the frame that samples it: a quad of 4 vertices at 0x215458
 * (stride 0x1C, x y z first, 6 indices at 0x215528). It and the camera's
 * constructor, sub_000A4D80, place the quad under a camera of their own
 * (SetCamera 0x2AAA, 1.0, 20.0) by taking the screen's four corners back
 * into view space at depth 2.45 with the device's unproject (slot +0x94,
 * sub_00154180), which knows nothing of the widening above. So through m00
 * = s the quad covers only the middle 4:3, and the sides show the black the
 * world wasn't drawn on. The functions are right on the console, and the
 * lifted code does what they do (the same constants, the same unproject);
 * only our widening makes them wrong, so the recompiler, the runtime and the
 * renderer aren't the cause. No other full-screen 3D effect is placed this
 * way: SetCamera(0x2AAA, 1.0, 20.0) and 0x215458 are used by these two
 * functions only. So once either has written the corners, their x is
 * divided by s, and set back when s changes or widescreen goes off.
 * The game writes them on a boost's first frame, whose haze it doesn't draw,
 * and builds the mesh from them on every frame after, so its next frame
 * draws the wider quad. The texture coordinates span the copy, which holds
 * the whole widened view, so they stay. Every placing it changes is logged,
 * "[WIDE] ... boost haze". tests/boost_haze checks the corners, cut from
 * here by text (from HAZE_VERTS to the HUD section's heading); that
 * the game places them, and that the haze then fills the screen, needs the
 * game and the whole renderer, which is the test build's boost step. */
#define HAZE_VERTS  0x215458u
#define HAZE_STRIDE 0x1Cu
void wide_haze_corners(const char *who)
{
    static float base[4], put[4];
    static int have;
    float *x[4], s = wide_proj() ? nv2a_wide_squeeze() : 1.0f, was[4];
    int i, moved = 0;
    if (!(s > 0.0f)) s = 1.0f;
    for (i = 0; i < 4; i++) {
        x[i] = (float *)((uint8_t *)g_xbox_mem_offset + HAZE_VERTS + (uint32_t)i * HAZE_STRIDE);
        if (!have || *x[i] != put[i]) base[i] = *x[i];   /* the game placed it again */
        was[i] = *x[i];
        put[i] = base[i] / s;
        if (*x[i] != put[i]) { *x[i] = put[i]; moved = 1; }
    }
    have = 1;
    if (moved)
        recomp_log("[WIDE] t=%.1f flip %u boost haze (%s): corners x %.4f %.4f %.4f %.4f"
                " -> %.4f %.4f %.4f %.4f (squeeze %.3f)\n", pad_now(), nv2a_gl_flips(), who,
                was[0], was[1], was[2], was[3], put[0], put[1], put[2], put[3], s);
}


/* ---- the HUD at the screen's edges (widescreen_hud.h) ------------------------
 * In widescreen the renderer squeezes the title's 2D into the middle 4:3 of
 * the screen, the HUD with it, since the game places the HUD for a 4:3
 * screen. Each HUD piece is drawn by one function, the slot +0xC of its
 * class, which the frame calls once for each child of the HUD manager after
 * the world is drawn; it fills its piece's own quad batch and draws it, and
 * its model if it has one, before it returns. These functions are right for
 * the console's screen, and the lifted code does what they do: nothing is
 * wrong in them or in the recompiler, the runtime or the renderer, only
 * widescreen gives the HUD a wider screen to be at the edges of. So these
 * overrides mark the start and the end of a piece's draws in D3D's push
 * buffer (widescreen_hud_begin and _end), and the renderer moves what is
 * drawn between the marks to the piece's side (nv2a_wide.h). Display > HUD
 * scale sizes what is drawn between them too, or draws none of it
 * (nv2a_hud_scale.h), so they are written whenever the scene is widened or
 * the HUD isn't at the game's own size (nv2a_hud_sized). The marks are
 * written as D3D writes a method (sub_0018EC80): at its device's put
 * pointer, after its make-space call sub_001916B0 when the pointer is at the
 * limit, which takes no arguments and returns the new put pointer. In 4:3,
 * and on the screens the game keeps 4:3, with the HUD at its own size,
 * nothing is marked. The font call's
 * override, after them, has a piece's text drawn with the piece rather than
 * later with all the text (widescreen_hud.h). tests/widescreen_hud checks
 * the pieces, the marks and how they are written, and the text's way; that
 * each piece then sits at the edge needs the game and the whole renderer,
 * which is the test build's HUD step. */
extern int nv2a_hud_sized(void);
#define D3D_MAKE_SPACE 0x001916B0u      /* D3D's make-space call (no arguments) */
extern void sub_001916B0(void);
uint32_t d3d_make_space(void)
{
    return guest_call_cdecl(sub_001916B0, D3D_MAKE_SPACE, 0, NULL);
}
int wide_hud_begin(int piece)
{
    return widescreen_hud_begin((uint8_t *)g_xbox_mem_offset, MEM32(D3D_DEVICE), piece,
                                nv2a_wide_scene() || nv2a_hud_sized(), d3d_make_space);
}
void wide_hud_end(int piece, int marked)
{
    widescreen_hud_end((uint8_t *)g_xbox_mem_offset, MEM32(D3D_DEVICE), piece, marked,
                       d3d_make_space);
}
/* Each piece's function, as the HUD manager's walk calls it (its class's
 * slot +0xC, with this in ecx): its draws between its marks. The classes
 * are the HUD's own, made only by the HUD manager (sub_00108870 and
 * sub_001077D0). The HUD's own signs, such as the stop sign, are marked in
 * the middle, where their models put them and they stay, for HUD scale
 * alone (the street pause menu's area name, also a sign, goes with that
 * menu, below). */
/* sub_001060B0: the health bar and its border (class 0x1D1F98), at the top
 * right. */
extern void sub_001060B0_gen(void);
void sub_001060B0(void)
{
    int marked = wide_hud_begin(WIDE_HUD_HEALTH);
    sub_001060B0_gen();
    wide_hud_end(WIDE_HUD_HEALTH, marked);
}
/* sub_0010D480: the gauge and its numbers (class 0x1D2328; one argument,
 * the HUD walk's pass, ret 4), at the bottom right, in two draws. The
 * graffiti soul indicator draws after it, when it drew (soul_draw, below):
 * it draws on some of the walk's passes, as its own table and a flag say,
 * and D3D's put pointer moves only when it does, which keeps no copy of
 * those rules here. Compared for changed, not grown: D3D's make-space can
 * take the pointer back to its buffer's start. */
extern void sub_0010D480_gen(void);
static uint32_t d3d_put(void)
{
    uint32_t dev = MEM32(D3D_DEVICE);
    return dev ? MEM32(dev + WIDE_HUD_D3D_PUT) : 0;
}
void sub_0010D480(void)
{
    uint32_t pass = GARG(1), put;
    int marked = wide_hud_begin(WIDE_HUD_GAUGE), drew;
    put = d3d_put();
    sub_0010D480_gen();
    drew = d3d_put() != put;
    wide_hud_end(WIDE_HUD_GAUGE, marked);
    if (drew) {
        soul_draw(pass);
        mark_draw();
    }
}

/* ---- the menus laid out for widescreen (widescreen_menus.h) ------------------
 * The game lays its menus out for a 4:3 screen, and in widescreen they sit
 * in the middle of the wide screen with their backdrop's edges showing.
 * Each menu that has a wide layout gets an override of its draw method
 * here, named for the menu (docs/project-rules.md, Where code goes 6),
 * which tells widescreen_menus.c which menu is drawing and its object. The
 * menu draws each of its parts, a 3D model held in a field of its object,
 * through the models' draw, sub_00047690; that call's override asks which
 * part the model is, by its field, and marks its draws for its side, or for
 * across the width: the bars and bands are stretched across, the backdrop's
 * grids are carried on to the screen's edges in two halves, and the other
 * parts keep their shape and go to the left or the right edge, as the HUD's
 * pieces do. The menu's text goes through the font call's override,
 * below, and the three parts that aren't fields through overrides of their
 * own draws. The marks are the HUD's, written the same way. As with the
 * HUD, nothing in these functions or in the recompiler is wrong: the menus
 * were laid out for the console's screen. In 4:3, and with no menu
 * drawing, nothing is marked. tests/widescreen_menus checks the parts, the
 * text's sides and the marks; how each menu then looks needs the game, the
 * test build's menu step. */
int wide_menu_mark(unsigned piece, int side)
{
    return widescreen_menus_mark((uint8_t *)g_xbox_mem_offset, MEM32(D3D_DEVICE), piece, side,
                                 d3d_make_space);
}
void wide_menu_unmark(unsigned piece, int marked)
{
    widescreen_menus_unmark((uint8_t *)g_xbox_mem_offset, MEM32(D3D_DEVICE), piece, marked,
                            d3d_make_space);
}
