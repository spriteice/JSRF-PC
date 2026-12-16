/* Widescreen's frame: the widened scene, the squeeze and the copies that fill
 * the sides. Moved from nv2a_gl.c as it was. */

#include "nv2a_widescreen.h"
#include "nv2a_backend.h"
#include "nv2a_draw.h"
#include "nv2a_draw_probes.h"
#include "nv2a_gl_internal.h"
#include "nv2a_gl_platform.h"
#include "nv2a_regs.h"
#include "nv2a_settings.h"
#include "nv2a_surface.h"
#include "nv2a_vsh.h"
#include "nv2a_wide.h"

static struct Nv2aWideFrame s_wide_frame = { .hud_side = NV2A_WIDE_HUD_NONE };

/* ---- widescreen ---------------------------------------------------------
 *
 * The title only ever draws 4:3. In widescreen mode the port widens its
 * camera (port/overrides/widescreen.c: m00 = s, 0.75 at 16:9, for every
 * perspective projection, culling widened to match), so the 640x480 frame
 * holds a wider view squeezed horizontally. Its raster is as much wider
 * (nv2a_wide_raster: 1707x960 at 2x and 16:9), so the window shows it at its
 * shape with no axis stretched. Everything 3D comes out right that way; what
 * does not is 2D drawn in screen pixels -- the HUD, text, menus -- which
 * would be stretched. Those draws come through D3D's XYZRHW pass-through
 * program (inputs 0x1F9B), and this squeezes them by the same s about the
 * centre, so they keep their shape and sit in the middle 4:3. A pass-through draw that spans (nearly)
 * the whole width -- a backdrop, a fade, the copy of the scene to the
 * display -- is left to fill the screen. The HUD's pieces, which the game
 * side marks in the command stream, move from there to the screen's edges
 * (nv2a_wide.h, NV2A_WIDE_HUD_METHOD). RECOMP_WIDESCREEN=1/0 overrides
 * whether the window's Display > Aspect ratio choice has it on. */
static int g_wide = -1;
static void wide_shape_init(void);
int nv2a_widescreen(void)
{
    if (g_wide < 0) {
        const char *v = sw_text(SW_RECOMP_WIDESCREEN);
        extern int nv_window_pref_widescreen(void) __attribute__((weak));
        if (v && *v) g_wide = atoi(v) != 0;
        else {
            const char *w = sw_text(SW_RECOMP_WINDOW);
            g_wide = ((w ? atoi(w) != 0 : 1) && nv_window_pref_widescreen)
                   ? (nv_window_pref_widescreen() != 0) : 0;
        }
        wide_shape_init();
    }
    return g_wide;
}
void nv2a_set_widescreen(int on) { g_wide = on ? 1 : 0; }
/* The shape widescreen is on at (nv2a_wide.h's shapes, never 4:3), as
 * Display > Aspect ratio chose it and the window's settings keep it, and
 * 16:9 when nothing has chosen one. Match screen's follows the display the
 * window is on, which the window says (nv2a_set_wide_display). */
static int g_wide_shape = -1;
static int g_wide_disp_w, g_wide_disp_h;
static void wide_shape_init(void)
{
    int shape = -1;
    if (g_wide_shape >= 0) return;
#if defined(NV2A_GL_USE_SDL)
    shape = nv_window_pref_shape();
#endif
    nv2a_set_wide_shape(shape > NV2A_WIDE_SHAPE_4_3 ? shape : NV2A_WIDE_SHAPE_16_9);
}
int nv2a_wide_shape(void)
{
    wide_shape_init();
    return g_wide_shape;
}
void nv2a_set_wide_shape(int shape)
{
    if (shape <= NV2A_WIDE_SHAPE_4_3 || shape >= NV2A_WIDE_SHAPES) return;
    g_wide_shape = shape;
    nv2a_set_wide_aspect(nv2a_wide_shape_aspect(shape, g_wide_disp_w, g_wide_disp_h));
}
void nv2a_set_wide_display(int w, int h)
{
    g_wide_disp_w = w; g_wide_disp_h = h;
    if (g_wide_shape == NV2A_WIDE_SHAPE_MATCH)
        nv2a_set_wide_aspect(nv2a_wide_shape_aspect(g_wide_shape, w, h));
}

/* Whether the scene on screen is one the game side widened. A title can
 * keep a screen 4:3 -- JSRF keeps its title and the boot logos that way,
 * since their overlays put things just past the 4:3 edges that a 16:9 view
 * would show -- and such a screen is shown pillarboxed in the 16:9 window,
 * with nothing squeezed. Titles that never say anything are widened
 * throughout. */
static volatile int g_wide_scene = 1;
void nv2a_set_wide_scene(int on) { g_wide_scene = on ? 1 : 0; }
int nv2a_wide_scene(void) { return nv2a_widescreen() && g_wide_scene; }
/* The shape a widened scene is shown at, width over height: the wide
 * shape's (nv2a_wide_shape). The camera and its culling
 * (port/overrides/widescreen.c), the 2D squeeze and the framed-3D move
 * below and the presenter all follow it, through s, how much the 640x480
 * frame squeezes the wider view: (4/3) / aspect, 0.75 at 16:9 -- exactly,
 * so that the 16:9 picture is what it always was. 4:3 at the least, and as
 * wide as it is otherwise (nv2a_wide_clamp). */
static volatile float g_wide_aspect = 16.0f / 9.0f, g_wide_s = 0.75f;
void nv2a_set_wide_aspect(float a)
{
    a = nv2a_wide_clamp(a);
    if (a == g_wide_aspect) return;
    g_wide_s = nv2a_wide_squeeze_of(a);
    g_wide_aspect = a;
    recomp_log(RL_INFO, WIN, " widescreen shape %.3f:1 (the 4:3 frame squeezes it by %.3f)\n",
            (double)a, (double)g_wide_s);
}
float nv2a_wide_aspect(void)  { wide_shape_init(); return g_wide_aspect; }
float nv2a_wide_squeeze(void) { wide_shape_init(); return g_wide_s; }
static float g_wide_anchor;
/* The end of a displayed frame (nv2a_present): a HUD piece's draws end there at
 * the latest. One still open (the game side lost its end mark) ends, and
 * says so once. */
void wide_hud_frame_end(void)
{
    static int told;
    if (s_wide_frame.hud_side == NV2A_WIDE_HUD_NONE) return;
    if (!told++)
        recomp_log(RL_INFO, WIDE, " HUD piece %u's draws hadn't ended by the frame's end: "
                "ended there\n", s_wide_frame.hud_piece);
    s_wide_frame.hud_side = NV2A_WIDE_HUD_NONE;
    s_wide_frame.hud_flags = 0;
}

/* The side fill drawn draw by draw (nv2a_wide_fill_copy): the draw just made
 * in the middle, made again on each side whose source column its own clip
 * holds (g_wide_copy_clip), in that side's columns and its own rows,
 * magnified about the source, then the state and uniforms it had put back.
 * The first frame with copies is logged. */
void wide_fill_copies(int mode, uint32_t n, int indexed, int i32)
{
    const Nv2aGfx *gfx = nv2a_gl_device();
    const struct Nv2aSurfaces *targets = nv2a_surfaces();
    static int told;
    float s = nv2a_wide_squeeze_of(targets->slots[targets->current].shape);
    int side, drew = 0;
    for (side = NV2A_WIDE_HUD_LEFT; side <= NV2A_WIDE_HUD_RIGHT; side += 2) {
        uint32_t x0, x1, src;
        float k, off;
        Nv2aRenderState rs;
        if (!nv2a_wide_fill_copy(targets->fbo_pw, s, side, &x0, &x1, &src, &k, &off)) continue;
        if (x0 >= x1 || src < s_wide_frame.copy_clip[0] || src >= s_wide_frame.copy_clip[2]
         || s_wide_frame.copy_clip[1] >= s_wide_frame.copy_clip[3]) continue;
        rs = *draw_render_state();
        rs.scissor_enable = 1;
        rs.scissor[0] = x0; rs.scissor[1] = s_wide_frame.copy_clip[1];
        rs.scissor[2] = x1; rs.scissor[3] = s_wide_frame.copy_clip[3];
        gfx->state(&rs);
        nv2a_gl_uni1f(NV2A_U_WIDEACROSS, k * (1.0f + s_wide_frame.across) - 1.0f);
        nv2a_gl_uni1f(NV2A_U_WIDEOFF, off);
        if (indexed) gfx->draw_indexed(mode, n, i32);
        else         gfx->draw(mode, n);
        if (!told) {
            told = 1;
            recomp_log(RL_INFO, WIDE, " piece %u: the side fill drawn draw by draw, on a raster %u "
                    "wide: column %u magnified %.0f times across %u..%u\n", s_wide_frame.fill_piece,
                    targets->fbo_pw, src, (double)k, x0, x1);
        }
        drew = 1;
    }
    if (drew) {
        nv2a_gl_uni1f(NV2A_U_WIDEACROSS, s_wide_frame.across);
        nv2a_gl_uni1f(NV2A_U_WIDEOFF, s_wide_frame.off);
        gfx->state(draw_render_state());
    }
}
/* A part's grid (nv2a_wide_slab), whose left-hand copy was just drawn: its
 * right-hand copy, moved right by the backdrop's move and shown on the right
 * half (g_wide_slab_clip), then the state and the move it had put back. */
void wide_slab_right(int mode, uint32_t n, int indexed, int i32)
{
    const Nv2aGfx *gfx = nv2a_gl_device();
    Nv2aRenderState rs = *draw_render_state();
    if (s_wide_frame.slab_clip[0] >= s_wide_frame.slab_clip[2] || s_wide_frame.slab_clip[1] >= s_wide_frame.slab_clip[3])
        return;
    rs.scissor_enable = 1;
    memcpy(rs.scissor, s_wide_frame.slab_clip, sizeof rs.scissor);
    gfx->state(&rs);
    nv2a_gl_uni1f(NV2A_U_WIDESHIFT, nv2a_wide_half_shift(NV2A_WIDE_HUD_RIGHT_HALF, g_wide_s, 0));
    if (indexed) gfx->draw_indexed(mode, n, i32);
    else         gfx->draw(mode, n);
    nv2a_gl_uni1f(NV2A_U_WIDESHIFT, s_wide_frame.shift);
    gfx->state(draw_render_state());
}
/* A part over a filled frame's sides (NV2A_WIDE_HUD_OVER) in a chain of
 * sliding parts (nv2a_wide.h, NV2A_WIDE_HUD_ANCHOR, _FROM_ANCHOR), its
 * stretch (g_wide_across) set: the chain's still carrier keeps where its own
 * origin lands as the anchor, from its composite matrix as the shader
 * transforms (a vertex program's isn't read: its chain is stretched about
 * the screen's centre), and it and what it carries are stretched about that
 * anchor (g_wide_off). Each anchor up to WIDE_ANCHORS_TOLD is logged, with
 * where it lands in the 4:3 picture, in the title's pixels. */
#define WIDE_ANCHORS_TOLD 8u
void wide_chain_anchor(void)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    const struct Nv2aSurfaces *targets = nv2a_surfaces();
    static float told[WIDE_ANCHORS_TOLD];
    static unsigned n_told;
    static int told_vp, told_none;
    if (s_wide_frame.hud_flags & NV2A_WIDE_HUD_ANCHOR) {
        float off[4], x;
        unsigned k;
        s_wide_frame.anchor_ok = 0;
        if (regs->xf_mode != NV2A_XF_MODE_FIXED) {
            if (!told_vp++)
                recomp_log(RL_INFO, WIDE, " piece %u: a chain's carrier drawn through a vertex "
                        "program: its origin not read, the chain stretched about the screen's "
                        "centre\n", s_wide_frame.hud_piece);
        } else {
            nv2a_vsh_ff_vpoff(regs->vp_off_reg, off);
            if (nv2a_wide_origin_x(regs->u.ff_mat[0][3], regs->u.ff_mat[3][3], off[0], s_wide_frame.shift,
                                   (float)targets->fbo_w, &x)) {
                g_wide_anchor = x;
                s_wide_frame.anchor_ok = 1;
                for (k = 0; k < n_told && fabsf(told[k] - x) > 1e-3f; k++) {}
                if (k == n_told && n_told < WIDE_ANCHORS_TOLD) {
                    told[n_told++] = x;
                    recomp_log(RL_INFO, WIDE, " piece %u: a chain of sliding parts stretched about "
                            "its still carrier's origin, at x %.3f in NDC (%.1f title pixels "
                            "into the 4:3 picture), not the screen's centre: moved %.3f in "
                            "NDC\n", s_wide_frame.hud_piece, (double)x,
                            (double)((x / g_wide_s + 1.0f) * 320.0f),
                            (double)nv2a_wide_anchor_off(x, s_wide_frame.across));
                }
            }
        }
    }
    if (s_wide_frame.hud_flags & NV2A_WIDE_HUD_FROM_ANCHOR) {
        if (s_wide_frame.anchor_ok)
            s_wide_frame.off = nv2a_wide_anchor_off(g_wide_anchor, s_wide_frame.across);
        else if (!told_none++)
            recomp_log(RL_INFO, WIDE, " piece %u: a part of a chain with no anchor in the frame: "
                    "stretched about the screen's centre\n", s_wide_frame.hud_piece);
    }
}

struct Nv2aWideFrame *nv2a_wide_frame(void) { return &s_wide_frame; }

int wide_display_height(void) { return g_wide_disp_h; }
float wide_scale(void) { return g_wide_s; }
