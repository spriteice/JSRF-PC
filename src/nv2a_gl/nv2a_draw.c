/* A draw: what do_draw does when the title closes a primitive, step by step
 * from its indices to the draw call, each step a function on the draw's
 * Nv2aDraw. Moved from nv2a_gl.c as it was. */

#include "nv2a_draw.h"
#include "nv2a_backend.h"
#include "nv2a_diag.h"
#include "nv2a_draw_probes.h"
#include "nv2a_gl_internal.h"
#include "nv2a_gl_platform.h"
#include "nv2a_hud_scale.h"
#include "nv2a_prof.h"
#include "nv2a_program.h"
#include "nv2a_prompts_draw.h"
#include "nv2a_psh.h"
#include "nv2a_regs.h"
#include "nv2a_scale.h"
#include "nv2a_seethru.h"
#include "nv2a_surface.h"
#include "nv2a_tex_cache.h"
#include "nv2a_tex_decode.h"
#include "nv2a_upscale.h"
#include "nv2a_vc.h"
#include "nv2a_vsh.h"
#include "nv2a_wide.h"
#include "nv2a_widescreen.h"

/* The end of a step, on a timed draw (see DRAW_STEPS). */
static int    g_step_on;    /* this draw is one of the timed ones */
static int    g_step_cur;   /* the step it is in */
static double g_step_t;     /* ... and when that began */
#define PROF_STEP(s) do { if (g_step_on) { double t_ = prof_now();      \
        nv2a_profile()->step[s] += t_ - g_step_t; g_step_t = t_; g_step_cur = (s) + 1; } } while (0)

static uint32_t g_cur_prog;
static int      g_cur_slot = -1;

/* ---- the probes' gate --------------------------------------------------- */

/* Whether the draw calls its probes and debugging views that do nothing
 * unless a switch asks (draw_probes_arm). They are in another unit,
 * nv2a_draw_probes.c, so each is a call the compiler can't put inline; with
 * the gate shut the draw pays one predictable branch for each instead, as it
 * did when they were inline in it. First-sight reports, frame counters,
 * the order ring and pass tracing still run with the gate shut
 * (draw_probes_viewport, _before, _counted and _textures). */
static int g_draw_probes_on;

/* Opens the gate when any of the renderer's switches is given (a name that
 * starts RECOMP_GL_): every probe and view behind it is behind one of those,
 * as tests/draw_steps checks of the switches each reads. RECOMP_GL_PROFILE
 * leaves it shut, so that GLPROF times the draw as it is played. Once, at the
 * renderer's start (gfx_init), when the run's switches are sealed. */
void draw_probes_arm(void)
{
    int s;
    g_draw_probes_on = 0;
    for (s = 0; s < SW_COUNT; s++)
        if (s != SW_RECOMP_GL_PROFILE && sw_given((RecompSwitch)s)
            && strncmp(switch_name((RecompSwitch)s), "RECOMP_GL_", 10) == 0)
            g_draw_probes_on = 1;
}

/* ---- vertex fetch ------------------------------------------------------- */

static void fetch(const Attr *a, uint32_t index, float out[4], int inl)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    const uint8_t *p;
    uint32_t i;

    out[0] = out[1] = out[2] = 0.0f; out[3] = 1.0f;
    if (!a->size || !a->stride) {
        memcpy(out, regs->const_attr[a - regs->attr], sizeof(float) * 4);
        return;
    }

    if (inl)
        p = (const uint8_t *)regs->inline_buf + a->offset + index * a->stride;
    else {
        if (!a->offset) return;
        p = nv2a_gl_guest(nv2a_gl_resolve(a->offset)) + (size_t)index * a->stride;
    }

    switch (a->type) {
    case 0:  /* D3DCOLOR: one dword, B,G,R,A in memory order */
        out[0] = p[2] / 255.0f; out[1] = p[1] / 255.0f;
        out[2] = p[0] / 255.0f; out[3] = p[3] / 255.0f;
        break;
    case 1:  /* signed short, normalised */
        for (i = 0; i < a->size && i < 4; i++)
            out[i] = ((const int16_t *)p)[i] / 32767.0f;
        break;
    case 2:  /* float */
        for (i = 0; i < a->size && i < 4; i++)
            out[i] = ((const float *)p)[i];
        break;
    case 4:  /* unsigned byte, normalised, RGBA order */
        for (i = 0; i < a->size && i < 4; i++) out[i] = p[i] / 255.0f;
        break;
    case 5:  /* signed short, not normalised */
        for (i = 0; i < a->size && i < 4; i++)
            out[i] = (float)((const int16_t *)p)[i];
        break;
    case 6: { /* packed 11/11/10, signed and normalised */
        uint32_t v = *(const uint32_t *)p;
        int32_t x = (int32_t)(v << 21) >> 21;
        int32_t y = (int32_t)(v << 10) >> 21;
        int32_t z = (int32_t)(v) >> 22;
        out[0] = x / 1023.0f; out[1] = y / 1023.0f; out[2] = z / 511.0f;
        break;
    }
    default:
        break;
    }
}

/* ---- draw --------------------------------------------------------------- */

static int nv2a_prim(uint32_t p, uint32_t *fan_expand)
{
    *fan_expand = 0;
    switch (p) {
    case PRIM_POINTS:         return NV2A_PRIM_POINTS;
    case PRIM_LINES:          return NV2A_PRIM_LINES;
    case PRIM_LINE_LOOP:      return NV2A_PRIM_LINE_LOOP;
    case PRIM_LINE_STRIP:     return NV2A_PRIM_LINE_STRIP;
    case PRIM_TRIANGLES:      return NV2A_PRIM_TRIANGLES;
    case PRIM_TRIANGLE_STRIP: return NV2A_PRIM_TRIANGLE_STRIP;
    case PRIM_TRIANGLE_FAN:   return NV2A_PRIM_TRIANGLE_FAN;
    case PRIM_POLYGON:        return NV2A_PRIM_TRIANGLE_FAN;
    /* Quads have no core-profile equivalent, so they are
     * expanded into two triangles per quad on the way to the buffer rather
     * than emulated with a geometry shader. */
    case PRIM_QUADS:          *fan_expand = 1; return NV2A_PRIM_TRIANGLES;
    case PRIM_QUAD_STRIP:     *fan_expand = 2; return NV2A_PRIM_TRIANGLES;
    default:                  return 0;
    }
}

static Nv2aRenderState g_draw_rs;   /* the state this draw was given */
static float g_wide_ext[4];  /* its x and y extent, for the draw log */

static void do_draw_body(void);

/* A draw, timed whole for the profile (it has a great many ways out), and
 * every DRAW_STEP_EVERY-th one step by step. */
void do_draw(void)
{
    if (PROF_ON()) {
        static unsigned nth;
        GlProfile *profile = nv2a_profile();
        double t0 = prof_now(), t1;
        g_step_on = (nth++ % DRAW_STEP_EVERY) == 0;
        g_step_cur = STEP_SETUP;
        g_step_t = t0;
        do_draw_body();
        t1 = prof_now();
        profile->whole_draw += t1 - t0;
        if (g_step_on) {
            profile->step[g_step_cur] += t1 - g_step_t;
            profile->n_step++;
            g_step_on = 0;
        }
    } else {
        do_draw_body();
    }
}

/* The reversed depth row for the precise depth (nv2a_vsh.c): far * row w
 * minus row z, over the range, in double, so the cancellation near the far
 * end is exact. The far end and range are REVZ_FROM_RANGE's. */
static void ff_revz_row(float out[4])
{
    const struct Nv2aRegs *regs = nv2a_regs();
    double far_end, range;
    int c;
    if (regs->u.z_clip[1] > regs->u.z_clip[0]) {
        far_end = regs->u.z_clip[1];
        range = (double)regs->u.z_clip[1] - regs->u.z_clip[0];
    } else {
        range = regs->u.vp_scale[2] != 0.0f ? regs->u.vp_scale[2] : 1.0;
        far_end = (double)regs->u.vp_off[2] + range;
    }
    for (c = 0; c < 4; c++)
        out[c] = (float)((far_end * regs->u.ff_mat[3][c] - regs->u.ff_mat[2][c]) / range);
}

/* The posMode a draw's program is given (draw_pos_fog_uniforms, "Which space the
 * program left its position in"): 0, or RECOMP_GL_POSMODE's, 9 asking for
 * one mode per pipeline. */
int draw_pos_mode(void)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    const int mode = sw_int(SW_RECOMP_GL_POSMODE);
    return mode == 9 ? (regs->xf_mode == NV2A_XF_MODE_FIXED ? 0 : 1) : mode;
}

/* Whether the draw, through program cache slot `slot`, comes through D3D's
 * screen-space (XYZRHW) pass-through program: the title's 2D -- the HUD,
 * text, menus, and its copies of whole frames (nv2a_wide.h). */
int draw_screen_space(int slot)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    const struct Nv2aProgSlot *pcache = program_slots();
    return regs->xf_mode != NV2A_XF_MODE_FIXED
        && pcache[slot].inputs == NV2A_WIDE_SCREEN_SPACE_INPUTS;
}

/* Indices: an explicit list, a DRAW_ARRAYS range, or the implicit
 * 0..n-1 of an inline batch.
 *
 * 0 when there is nothing to draw. */
static int draw_indices(Nv2aDraw *d)
{
    struct Nv2aRegs *regs = nv2a_regs_mut();
    const int inl = d->inl;
    uint32_t n, i;
    if (inl) {
        uint32_t vsize = 0;
        for (i = 0; i < NUM_ATTRS; i++) {
            const Attr *a = &regs->attr[i];
            uint32_t bytes = !a->size ? 0
                           : (a->type == 0) ? 4
                           : (a->type == 2) ? 4 * a->size
                           : (a->type == 1 || a->type == 5) ? 2 * a->size
                           : (a->type == 6) ? 4 : a->size;
            if (!bytes) continue;
            bytes = (bytes + 3) & ~3u;
            regs->attr[i].offset = vsize;
            vsize += bytes;
        }
        if (!vsize) return 0;
        for (i = 0; i < NUM_ATTRS; i++)
            if (regs->attr[i].size) regs->attr[i].stride = vsize;
        n = regs->inline_count * 4 / vsize;
        if (n > MAX_INDICES) n = MAX_INDICES;
        for (i = 0; i < n; i++) regs->idx[i] = i;
        regs->idx_count = n;
    } else {
        /* Both kinds of batch arrive here now: NV097_ARRAY_ELEMENT appends
         * indices, and NV097_DRAW_ARRAYS appends the ranges it names. */
        n = regs->idx_count;
    }
    batch_size_note(inl, n);
    d->n = n;
    return n >= 1;
}

/* The attributes this draw fetched from arrays keep its last vertex's
 * values (Sticky vertex attributes, above). Done before anything below
 * can drop the draw, because the hardware would have fetched it
 * regardless; the draw's own constant attributes are the ones with no
 * array, which this leaves alone. */
static void draw_sticky(const Nv2aDraw *d)
{
    struct Nv2aRegs *regs = nv2a_regs_mut();
    const uint32_t n = d->n;
    const int inl = d->inl;
    uint32_t i;
    {
        uint32_t last = regs->idx[n - 1];
        for (i = 0; i < NUM_ATTRS; i++) {
            const Attr *a = &regs->attr[i];
            if (!a->size || !a->stride || (!inl && !a->offset)) continue;
            /* This reads arrays the draw's program may not read -- the
             * hardware fetches every enabled one -- so an array left enabled
             * with a stale address is read here and nowhere else. Only
             * where guest memory is known to be: RAM, the contiguous
             * window, the tiled alias. */
            if (!inl) {
                uint32_t va = nv2a_gl_resolve(a->offset);
                uint64_t end = (uint64_t)va + (uint64_t)(last + 1) * a->stride;
                if (!((end <= 0x04000000u)
                      || (va >= XBOX_CONTIG_BASE && end <= (uint64_t)XBOX_CONTIG_BASE + XBOX_CONTIG_SIZE)
                      || (va >= 0xF0000000u && end <= 0xF4000000u)))
                    continue;
            }
            fetch(a, last, regs->const_attr[i], inl);
        }
    }
}

/* Display > HUD > Disable HUD (nv2a_hud_scale.h), or photo mode's hold:
 * nothing between the marks of a HUD piece the HUD scale sizes is drawn,
 * 2D, 3D and text alike, in any view. After the sticky attributes above,
 * which the hardware fetches whether or not the draw is made. The first
 * draw left out of each piece is logged.
 *
 * 1 when the draw is left out. */
static int draw_hud_hidden(void)
{
    struct Nv2aWideFrame *wide = nv2a_wide_frame();
    const struct Nv2aDisplayOptions *video = nv2a_display_options();
    if ((wide->hud_flags & NV2A_WIDE_HUD_SIZED) && (video->hud_off || video->hud_held)) {
        static unsigned char told[256];
        if (!told[wide->hud_piece & 0xFFu]) {
            told[wide->hud_piece & 0xFFu] = 1;
            recomp_log(RL_INFO, HUD, " piece %u: not drawn (HUD %s)\n", wide->hud_piece,
                    video->hud_off ? "disabled" : "hidden for photo mode");
        }
        return 1;
    }
    return 0;
}

/* Quad expansion: 0,1,2 2,3,0 per quad; a strip pairs successive edges.
 *
 * The vertices drawn for n indices: n, or a quad list's or strip's as
 * triangles. */
static uint32_t draw_out_count(uint32_t n, uint32_t fan_expand)
{
    uint32_t out_n;
    out_n = n;
    if (fan_expand == 1) out_n = (n / 4) * 6;
    if (fan_expand == 2) out_n = (n >= 4) ? ((n - 2) / 2) * 6 : 0;
    return out_n;
}

/*
 * The vertex layout, cut down to what this draw actually needs.
 *
 * Every vertex used to be expanded to all sixteen attributes, four floats
 * each, whether the program read them or not: 256 bytes a vertex and
 * sixteen decode calls a vertex regardless. Measured on an M2 Pro in the
 * title-screen level, that was 39 MB of vertex data and 32 million decode
 * calls a second -- and the profile said 93% of the frame was spent
 * outside the GL calls entirely, which is where those decode calls live.
 *
 * Three things come out of it:
 *
 *   - An attribute the program does not read is not fetched at all.
 *   - An attribute the program reads but the title supplies no array for
 *     is a constant for the whole draw, so it goes in with
 *     glVertexAttrib4f once instead of being written into every vertex.
 *   - The base pointer, stride, type and size are resolved once per draw
 *     rather than recomputed per vertex per attribute. The address
 *     translation alone was running thirty-two million times a second.
 *
 * A JSRF vertex reads four or five attributes, so this is the difference
 * between 256 bytes a vertex and about 80.
 */
static void draw_layout(Nv2aDraw *d)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    const struct Nv2aProgSlot *pcache = program_slots();
    const int inl = d->inl, slot = d->slot;
    VtxLive *live = d->live;
    int *attr_at = d->attr_at;
    int nlive = 0;
    uint32_t const_mask = 0, stride_floats, i;
    {
        uint32_t inputs = pcache[slot].inputs;
        for (i = 0; i < NUM_ATTRS; i++) {
            const Attr *a = &regs->attr[i];
            attr_at[i] = -1;
            if (!(inputs & (1u << i))) continue;
            if (!a->size || !a->stride || (!inl && !a->offset)) {
                const_mask |= 1u << i;
                continue;
            }
            live[nlive].base = inl
                ? (const uint8_t *)regs->inline_buf + a->offset
                : nv2a_gl_guest(nv2a_gl_resolve(a->offset));
            live[nlive].stride = a->stride;
            live[nlive].type   = (uint8_t)a->type;
            live[nlive].size   = (uint8_t)(a->size > 4 ? 4 : a->size);
            live[nlive].idx    = (uint8_t)i;
            attr_at[i] = nlive * 4;
            nlive++;
        }
        stride_floats = (uint32_t)nlive * 4;
        if (!stride_floats) stride_floats = 4;   /* a stride of zero is not a
                                                  * layout GL will accept */
    }
    d->nlive = nlive;
    d->const_mask = const_mask;
    d->stride_floats = stride_floats;
}

/* The vertices: from the vertex cache's kept buffer, or converted into
 * vbuf. 0 when vbuf can't be had. */
static int draw_gather(Nv2aDraw *d)
{
    GlProfile *profile = nv2a_profile();
    const struct Nv2aRegs *regs = nv2a_regs();
    struct Nv2aWideFrame *wide = nv2a_wide_frame();
    static float *vbuf;
    static uint32_t vbuf_cap;
    const uint32_t n = d->n, out_n = d->out_n, fan_expand = d->fan_expand, stride_floats = d->stride_floats;
    const int mode = d->mode, slot = d->slot, inl = d->inl, nlive = d->nlive;
    const VtxLive *live = d->live;
    const int *attr_at = d->attr_at;
    uint32_t vc_vb = 0, k;
    int vc_i32 = 0, vc_seq = 0, wide2d;
    /* The 2D draws the widescreen squeeze measures (below): it reads their
     * converted positions back, so they take the old path. */
    wide2d = nv2a_wide_scene() && draw_screen_space(slot) && attr_at[0] >= 0
          && nv2a_wide_frame_sized(regs->clip_w, regs->clip_h);

    { double vbo0 = profile->vbo;   /* vc_prepare's uploads count as vbo */
      PROF_T0();
    /* The pause map's (NV2A_WIDE_HUD_LINES) too, whose lines' positions are
     * made longer in place (below). */
    /* And the prompts' textures' (prompts_upright_draw), whose button faces it moves. */
    if (!inl && out_n >= VC_MIN_N && !wide2d && wide->hud_side != NV2A_WIDE_HUD_LINES && vc_on()
     && !prompts_upright_wanted())
        vc_vb = vc_prepare(live, nlive, stride_floats, n, fan_expand, out_n,
                           &vc_i32, &vc_seq);
    if (!vc_vb) {
        vc_note_old_path();
        if (vbuf_cap < out_n * stride_floats) {
            vbuf_cap = out_n * stride_floats + 4096;
            free(vbuf);
            vbuf = (float *)malloc(vbuf_cap * sizeof(float));
            if (!vbuf) { vbuf_cap = 0; return 0; }
        }
        for (k = 0; k < out_n; k++) {
            uint32_t src_i;
            if (fan_expand == 1) {
                static const uint32_t q[6] = { 0, 1, 2, 2, 3, 0 };
                src_i = regs->idx[(k / 6) * 4 + q[k % 6]];
            } else if (fan_expand == 2) {
                static const uint32_t q[6] = { 0, 1, 3, 3, 2, 0 };
                src_i = regs->idx[(k / 6) * 2 + q[k % 6]];
            } else {
                src_i = regs->idx[k];
            }
            vtx_convert(live, nlive, src_i, &vbuf[k * stride_floats]);
        }
        /* A pack's button pictures on the menus' turned buttons, upright. */
        prompts_upright_draw(vbuf, out_n, stride_floats, attr_at, mode, slot);
    }
    if (PROF_ON()) profile->verts += prof_now() - _t0 - (profile->vbo - vbo0); }
    d->vbuf = vbuf;
    d->vc_vb = vc_vb;
    d->vc_i32 = vc_i32;
    d->vc_seq = vc_seq;
    return 1;
}

/* Widescreen's 2D squeeze (nv2a_wide.h): whether this draw's 2D is
 * squeezed into the 4:3 screen, from its extent. */
static void draw_wide_squeeze(const Nv2aDraw *d)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    struct Nv2aWideFrame *wide = nv2a_wide_frame();
    const float *vbuf = d->vbuf;
    const uint32_t out_n = d->out_n, stride_floats = d->stride_floats;
    const int slot = d->slot;
    const int *attr_at = d->attr_at;
    wide->squeeze = 0;
    memset(g_wide_ext, 0, sizeof g_wide_ext);
    if (nv2a_wide_scene() && draw_screen_space(slot) && attr_at[0] >= 0
        && nv2a_wide_frame_sized(regs->clip_w, regs->clip_h)) {
        float lo = 1e30f, hi = -1e30f, ylo = 1e30f, yhi = -1e30f;
        uint32_t k3;
        for (k3 = 0; k3 < out_n; k3++) {
            const float *p3 = &vbuf[(size_t)k3 * stride_floats + (uint32_t)attr_at[0]];
            if (p3[0] < lo) lo = p3[0];
            if (p3[0] > hi) hi = p3[0];
            if (p3[1] < ylo) ylo = p3[1];
            if (p3[1] > yhi) yhi = p3[1];
        }
        /* In NDC, through the viewport the epilogue divides by: D3D's own
         * copy of the scene to the display works in the surface's scaled
         * pixels (0..2560 at 4x), the title's overlays in 640x480 ones. */
        g_wide_ext[0] = lo; g_wide_ext[1] = hi; g_wide_ext[2] = ylo; g_wide_ext[3] = yhi;
        nv2a_wide_extent_ndc(g_wide_ext, regs->u.vp_off, regs->u.vp_scale);
        /* Spanning (nearly) the whole width or the whole height: a backdrop,
         * a fade, a frame -- left to fill the 16:9 screen. Anything smaller
         * is an overlay and keeps its shape. */
        if (nv2a_wide_overlay(g_wide_ext)) wide->squeeze = 1;
        /* On a frame a plain menu draws in (the side fill, nv2a_wide.h), from
         * its mark on, or from the start of the frame after a filled one:
         * its full-screen art, textured and no copy of the frame, is fitted
         * into the 4:3 screen with the rest of the menu, keeping its shape;
         * the fill carries its edges out to the screen's at the flip. */
        if ((wide->fill || wide->fill_last || wide->hud_side == NV2A_WIDE_HUD_BARS)
            && !wide->squeeze) {
            int st, textured = 0, copy = 0, tst = -1;
            for (st = 0; st < 4; st++) {
                if (!regs->psh.tex_bound[st]) continue;
                textured = 1;
                if (tst < 0) tst = st;
                if (surface_find(regs->tex[st].offset, 0, 0, 1) >= 0) copy = 1;
            }
            if (nv2a_wide_fill_fits(g_wide_ext, textured, copy)) wide->squeeze = 1;
            /* A part whose bars go across (NV2A_WIDE_HUD_BARS, the title's
             * own draws) is fitted the same way: its full-screen art
             * squeezed, keeping its shape; an untextured layer (a fade, a
             * flash) or a copy of the frame left full width. */
            /* The first few full-screen draws on filled frames, each kind
             * once, with what decided it: what each plain menu's frames
             * hold is known from the game's log, not the code. */
            if (wide->fill || wide->fill_last) { static unsigned told[8]; static int lines;
              unsigned kind = (unsigned)(wide->squeeze ? 1 : 0) | (copy ? 2u : textured ? 4u : 0u);
              if (lines < 12 && !(told[kind] & (1u << (wide->fill ? 1 : 0)))) {
                  told[kind] |= 1u << (wide->fill ? 1 : 0);
                  lines++;
                  recomp_log(RL_INFO, WIDE, " piece %u: full-screen %s (x %.2f..%.2f, y %.2f..%.2f in "
                          "NDC, texture %ux%u, stencil %s) %s, %s\n", wide->fill_piece,
                          copy ? "copy of the frame" : textured ? "art" : "layer, untextured",
                          (double)g_wide_ext[0], (double)g_wide_ext[1], (double)g_wide_ext[2],
                          (double)g_wide_ext[3], tst >= 0 ? (unsigned)regs->tex[tst].width : 0u,
                          tst >= 0 ? (unsigned)regs->tex[tst].height : 0u, regs->stencil_en ? "on" : "off",
                          wide->squeeze ? "fitted into the 4:3 screen for the side fill"
                                         : "left full width",
                          wide->fill ? "after the menu's mark"
                                      : "before the menu's mark, on the frame after a filled one");
              } }
        }
        /* RECOMP_WIDE_NOSQUEEZE=1 (test only): measure, never squeeze. */
        { const int nosq = sw_given(SW_RECOMP_WIDE_NOSQUEEZE);
          if (nosq) wide->squeeze = 0; }
    }
    /* A menu part drawn across the width (nv2a_wide.h, NV2A_WIDE_HUD_ACROSS):
     * its 2D is left unsqueezed, which stretches it across with the frame,
     * as its 3D is below. Text that runs the whole width (_WHOLE), a
     * ticker, is squeezed whatever its span: a long line spans more than an
     * overlay does, and would be stretched. */
    if (wide->hud_side == NV2A_WIDE_HUD_ACROSS || wide->hud_side == NV2A_WIDE_HUD_OVER) wide->squeeze = 0;
    if (wide->hud_side == NV2A_WIDE_HUD_WHOLE && nv2a_wide_scene() && draw_screen_space(slot)
        && nv2a_wide_frame_sized(regs->clip_w, regs->clip_h))
        wide->squeeze = 1;
}

/*
 * A 3D view inside a 2D frame -- the character select's two windows onto
 * the stage, a split screen. The title points it at a part of the screen
 * with a window clip rectangle (and a viewport to match). Widened, its
 * picture comes out 4:3-shaped once the window stretches it again, as
 * everything 3D does; but its rectangle is where the title put it on a
 * 4:3 screen, while the frame around it is an overlay and was squeezed
 * toward the centre -- so the stretch carried the picture out from under
 * its frame: the character slid out of his window, and the select screen
 * drew a strip of the stage outside the panel altogether. Moved toward
 * the centre by the same 3/4 as the frame, and clipped to the frame's
 * squeezed rectangle, the view lines up and shows what the console's did
 * -- the wider camera fills a narrower window. A view that fills the
 * width is the scene itself and is left alone.
 *
 * It returns the framed rule's move, before any other.
 */
static float draw_wide_framed(int slot)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    struct Nv2aWideFrame *wide = nv2a_wide_frame();
    wide->shift = 0.0f;
    if (nv2a_wide_scene() && !wide->squeeze && nv2a_wide_frame_sized(regs->clip_w, regs->clip_h)
        && !draw_screen_space(slot)
        && regs->wclip_valid && regs->wclip_type == 0) {
        uint32_t x0 =  regs->wclip_h[0]        & 0xFFFu;
        uint32_t x1 = (regs->wclip_h[0] >> 16) & 0xFFFu;
        uint32_t y0 =  regs->wclip_v[0]        & 0xFFFu;
        uint32_t y1 = (regs->wclip_v[0] >> 16) & 0xFFFu;
        wide->shift = nv2a_wide_shift(x0, x1, y0, y1, wide_scale());
    }
    float framed = wide->shift;   /* the framed rule's move, before any other */
    /*
     * A squeezed overlay in a viewport narrower than the frame -- a split
     * screen's HUD, in its player's viewport -- squeezed about the frame's
     * centre, not its viewport's (nv2a_wide_overlay_shift): its x are the
     * frame's pixels, and its clip, below, is squeezed about the frame's
     * centre. Squeezed about its viewport's, each player's HUD sat 40 title
     * pixels outward of its view at 16:9, and was cut at the view's edge.
     * One player's viewport is the frame, and moves nothing. A HUD piece
     * moved to its edge, below, takes the place of this.
     */
    if (wide->squeeze) {
        float centre = regs->u.vp_off[0] - NV2A_D3D_NUDGE;
        wide->shift = nv2a_wide_overlay_shift(centre, regs->u.vp_scale[0], wide_scale());
        if (wide->shift != 0.0f) {
            /* Each viewport's first, up to eight of them. */
            static float told[8];
            static unsigned n_told;
            unsigned k = 0;
            while (k < n_told && told[k] != centre) k++;
            if (k == n_told && n_told < 8) {
                told[n_told++] = centre;
                recomp_log(RL_INFO, WIDE, " 2D in a viewport centred at %.1f, %.1f wide: squeezed "
                        "about the frame's centre, moved %.1f title pixels\n",
                        (double)centre, 2.0 * (double)regs->u.vp_scale[0], (double)wide->shift);
            }
        }
    }
    return framed;
}

/*
 * The HUD at the screen's edges (nv2a_wide.h): between a HUD piece's
 * marks, its draws -- its squeezed 2D and its 3D alike -- move to the
 * edge of its side, by what the squeeze left between the 4:3 edge and
 * the screen's, and their clip moves with them (the window clip, below).
 * Only on the frame of a widened scene, and only where the piece has the
 * whole view: a screen-space draw that isn't squeezed (a backdrop) stays,
 * and so does a split screen's HUD, in its player's narrower viewport
 * (lined up with it, above) or framed view. A piece in a viewport of its
 * own (NV2A_WIDE_HUD_OWN_VIEW, a strip its digits roll through) fills
 * that viewport, so its 2D is squeezed whatever its span, and moves from
 * that viewport's centre: its x is the frame's, but the shader squeezes
 * it about the viewport's. A menu's part on a backdrop drawn in two
 * copies (NV2A_WIDE_HUD_ON_GRID) moves with its side's copy, by whole
 * steps of the grid (nv2a_wide_hud_grid_shift), so it keeps its cell.
 *
 * A menu part drawn across the width (NV2A_WIDE_HUD_ACROSS), a
 * background grid or bar the game laid out for the 4:3 screen, isn't
 * moved but stretched: its 3D, which the widened projection leaves in
 * the middle 4:3 at its shape, is stretched about the screen's centre
 * until that 4:3 fills the screen (nv2a_wide_across_stretch), and its 2D
 * was left unsqueezed (above), which does the same. Neither is clipped
 * to the 4:3 screen. The first draw of each part is logged. Its grid, a
 * 3D mesh of many vertices (nv2a_wide_slab), isn't stretched but drawn
 * as the backdrop's two copies, so its cells keep the backdrop's lines;
 * a plain part (NV2A_WIDE_HUD_PLAIN) has no grid, and all of it is
 * stretched. Text that
 * runs the whole width (NV2A_WIDE_HUD_WHOLE) is squeezed (above) and
 * neither moved nor clipped to the 4:3 screen: the game side spread it
 * out from the centre, so it shows across the whole screen. A copy of a
 * menu's backdrop (NV2A_WIDE_HUD_LEFT_HALF or _RIGHT_HALF), which the
 * game side draws twice, is moved out by whole steps of its grid, the
 * left copy left and the right one right (nv2a_wide_half_shift), and
 * clipped to its half of the screen (the window clip, below), not to
 * the 4:3 screen; a screen-space draw in it that isn't squeezed (a
 * backdrop of its own) is only clipped, as the HUD's stays. A part
 * whose bars go across (NV2A_WIDE_HUD_BARS) is drawn as it is, not
 * clipped to the 4:3 screen, but a bar in its 3D (nv2a_wide_bar, from
 * the positions as they come in) is stretched about the screen's centre
 * as a part drawn across is: one the game parks just past a 4:3 edge is
 * parked past the screen's edge, and sweeps in from there.
 */
static void draw_wide_hud(const Nv2aDraw *d, float framed)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    struct Nv2aWideFrame *wide = nv2a_wide_frame();
    float *vbuf = d->vbuf;
    const uint32_t out_n = d->out_n, stride_floats = d->stride_floats, vc_vb = d->vc_vb;
    const int slot = d->slot;
    const int *attr_at = d->attr_at;
    wide->hud = NV2A_WIDE_HUD_NONE;
    wide->across = 0.0f;
    wide->off = 0.0f;
    wide->whole = 0;
    wide->half = NV2A_WIDE_HUD_NONE;
    wide->bar = 0;
    wide->slab = 0;
    wide->lines = 0;
    wide->map = 0;
    if ((wide->hud_side == NV2A_WIDE_HUD_ACROSS || wide->hud_side == NV2A_WIDE_HUD_OVER)
        && nv2a_wide_scene() && nv2a_wide_frame_sized(regs->clip_w, regs->clip_h) && framed == 0.0f) {
        static unsigned char told[256];
        int screen = draw_screen_space(slot);
        int over = wide->hud_side == NV2A_WIDE_HUD_OVER;
        if (!screen && !over && !(wide->hud_flags & NV2A_WIDE_HUD_PLAIN) && nv2a_wide_slab(out_n, wide_scale())) {
            /* The part's grid: not stretched, but drawn as a backdrop's two
             * copies are, the left one here and the right one after it
             * (wide_slab_right), each on its half of the screen. */
            static unsigned char slab_told[256];
            wide->slab = 1;
            wide->half = NV2A_WIDE_HUD_LEFT_HALF;
            wide->shift = nv2a_wide_half_shift(NV2A_WIDE_HUD_LEFT_HALF, wide_scale(), 0);
            if (!slab_told[wide->hud_piece & 0xFFu]) {
                slab_told[wide->hud_piece & 0xFFu] = 1;
                recomp_log(RL_INFO, WIDE, " piece %u: its grid (%u vertices) drawn as the backdrop's "
                        "two copies, each moved %.1f title pixels out, not stretched\n",
                        wide->hud_piece, out_n, (double)nv2a_wide_half_move(wide_scale()));
            }
        } else if (!screen) wide->across = nv2a_wide_across_stretch(wide_scale()) - 1.0f;
        /* A chain of sliding parts over the sides: about its anchor. */
        if (over && !screen) wide_chain_anchor();
        /* Over a filled frame's sides: they're filled draw by draw, under it. */
        if (over && wide->fill && !wide->moved) wide->over = 1;
        if (!wide->slab && !told[wide->hud_piece & 0xFFu]) {
            told[wide->hud_piece & 0xFFu] = 1;
            recomp_log(RL_INFO, WIDE, " piece %u: drawn across the width%s, %s, %.3f times as wide\n",
                    wide->hud_piece, !over ? "" : wide->fill ? ", over the filled sides"
                                                           : ", over the sides (no fill this frame)",
                    screen ? "2D unsqueezed" : "3D stretched",
                    (double)nv2a_wide_across_stretch(wide_scale()));
        }
    } else if (wide->hud_side == NV2A_WIDE_HUD_LEFT_HALF || wide->hud_side == NV2A_WIDE_HUD_RIGHT_HALF) {
        if (nv2a_wide_scene() && nv2a_wide_frame_sized(regs->clip_w, regs->clip_h) && framed == 0.0f) {
            static unsigned char told[2][256];
            int screen = draw_screen_space(slot);
            int right = wide->hud_side == NV2A_WIDE_HUD_RIGHT_HALF;
            wide->half = wide->hud_side;
            if (!screen || wide->squeeze)
                wide->shift = nv2a_wide_half_shift(wide->hud_side, wide_scale(), wide->squeeze);
            if (!told[right][wide->hud_piece & 0xFFu]) {
                told[right][wide->hud_piece & 0xFFu] = 1;
                recomp_log(RL_INFO, WIDE, " piece %u: a copy moved %.1f title pixels %s, %s, "
                        "shown on the screen's %s half\n", wide->hud_piece, (double)fabsf(wide->shift),
                        right ? "right" : "left", !screen ? "3D" : wide->squeeze
                            ? "2D squeezed" : "2D unsqueezed, not moved", right ? "right" : "left");
            }
        }
    } else if (wide->hud_side == NV2A_WIDE_HUD_WHOLE) {
        /* In the whole view, or in a viewport of its own that the game
         * side says is its window across the frame (NV2A_WIDE_HUD_OWN_VIEW,
         * the graffiti editor's ticker): the window stays where it is on
         * the frame, with the bar stretched under it. */
        if (wide->squeeze && (nv2a_wide_hud_whole_view(regs->u.vp_scale[0])
                               || (wide->hud_flags & NV2A_WIDE_HUD_OWN_VIEW))) {
            static unsigned char told[256];
            wide->whole = 1;
            if (!told[wide->hud_piece & 0xFFu]) {
                told[wide->hud_piece & 0xFFu] = 1;
                recomp_log(RL_INFO, WIDE, " piece %u: text across the whole width, squeezed, "
                        "not clipped to 4:3\n", wide->hud_piece);
            }
        }
    } else if (wide->hud_side == NV2A_WIDE_HUD_LINES) {
        /* A menu's 3D map (the pause menus', the race preview's): drawn as
         * it is, widened with the scene, but shown only from the grey bar's
         * top down, in the light grid (the clip, below), and its yellow
         * lines made longer, as thin, to run past the screen's edges. */
        if (nv2a_wide_scene() && nv2a_wide_frame_sized(regs->clip_w, regs->clip_h) && framed == 0.0f) {
            static unsigned char map_told[256];
            wide->map = 1;
            if (!map_told[wide->hud_piece & 0xFFu]) {
                map_told[wide->hud_piece & 0xFFu] = 1;
                recomp_log(RL_INFO, WIDE, " piece %u: a menu's map, shown from row %u down, in the "
                        "light grid\n", wide->hud_piece, NV2A_WIDE_LINES_TOP);
            }
        }
        if (wide->map && !vc_vb && attr_at[0] >= 0 && out_n) {
            float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f }, span = 0.0f;
            uint32_t k3;
            int c3;
            for (k3 = 0; k3 < out_n; k3++) {
                const float *p3 = &vbuf[(size_t)k3 * stride_floats + (uint32_t)attr_at[0]];
                for (c3 = 0; c3 < 3; c3++) {
                    if (p3[c3] < lo[c3]) lo[c3] = p3[c3];
                    if (p3[c3] > hi[c3]) hi[c3] = p3[c3];
                }
            }
            for (c3 = 0; c3 < 3; c3++) if (hi[c3] - lo[c3] > span) span = hi[c3] - lo[c3];
            if (nv2a_wide_lines(span)) {
                static unsigned lines_told;
                wide->lines = 1;
                for (k3 = 0; k3 < out_n; k3++) {
                    float *p3 = &vbuf[(size_t)k3 * stride_floats + (uint32_t)attr_at[0]];
                    for (c3 = 0; c3 < 3; c3++) p3[c3] = nv2a_wide_lines_coord(p3[c3], span);
                }
                if (lines_told < 2) {
                    lines_told++;
                    recomp_log(RL_INFO, WIDE, " piece %u: the map's yellow lines (%u vertices, %.1f "
                            "long as they come in): %.0f times as long, shown from row %u down\n",
                            wide->hud_piece, out_n, (double)span, (double)NV2A_WIDE_LINES_LONGER,
                            NV2A_WIDE_LINES_TOP);
                }
            }
        }
    } else if (wide->hud_side == NV2A_WIDE_HUD_BARS) {
        if (nv2a_wide_scene() && nv2a_wide_frame_sized(regs->clip_w, regs->clip_h) && framed == 0.0f) {
            static unsigned char told[2][256];
            static unsigned bars_told;
            int screen = draw_screen_space(slot);
            float bw = 0.0f, bh = 0.0f;
            if (!screen && attr_at[0] >= 0 && out_n && out_n <= NV2A_WIDE_BAR_VERTS) {
                float lo = 1e30f, hi = -1e30f, ylo = 1e30f, yhi = -1e30f;
                uint32_t k3;
                for (k3 = 0; k3 < out_n; k3++) {
                    const float *p3 = &vbuf[(size_t)k3 * stride_floats + (uint32_t)attr_at[0]];
                    if (p3[0] < lo) lo = p3[0];
                    if (p3[0] > hi) hi = p3[0];
                    if (p3[1] < ylo) ylo = p3[1];
                    if (p3[1] > yhi) yhi = p3[1];
                }
                bw = hi - lo; bh = yhi - ylo;
                wide->bar = nv2a_wide_bar(out_n, bw, bh);
            }
            if (wide->bar) {
                wide->across = nv2a_wide_across_stretch(wide_scale()) - 1.0f;
                /* The first few bars, with their sizes. */
                if (bars_told < 6) {
                    bars_told++;
                    recomp_log(RL_INFO, WIDE, " piece %u: a bar (%u vertices, %.3f wide, %.3f tall as "
                            "they come in), 3D stretched across, %.3f times as wide\n",
                            wide->hud_piece, out_n, (double)bw, (double)bh,
                            (double)nv2a_wide_across_stretch(wide_scale()));
                }
            } else if (!told[screen][wide->hud_piece & 0xFFu]) {
                told[screen][wide->hud_piece & 0xFFu] = 1;
                recomp_log(RL_INFO, WIDE, " piece %u: %s, not clipped to the 4:3 screen\n",
                        wide->hud_piece, screen ? (wide->squeeze ? "2D squeezed" : "2D left full width")
                                            : "3D drawn as it is");
            }
        }
    } else if (wide->hud_side != NV2A_WIDE_HUD_NONE && wide->hud_side != NV2A_WIDE_HUD_MIDDLE
        && nv2a_wide_scene() && nv2a_wide_frame_sized(regs->clip_w, regs->clip_h) && framed == 0.0f) {
        int screen = draw_screen_space(slot);
        int own = screen && (wide->hud_flags & NV2A_WIDE_HUD_OWN_VIEW)
               && fabsf(regs->u.vp_scale[0]) > 1e-6f;
        if (own) wide->squeeze = 1;
        if (!screen || (wide->squeeze && (own || nv2a_wide_hud_whole_view(regs->u.vp_scale[0])))) {
            float centre = own ? regs->u.vp_off[0] - NV2A_D3D_NUDGE : 0.5f * (float)NV2A_SCALE_FRAME_W;
            wide->hud = wide->hud_side;
            wide->shift = (wide->hud_flags & NV2A_WIDE_HUD_ON_GRID)
                ? nv2a_wide_hud_grid_shift(wide->hud_side, wide_scale(), wide->squeeze, centre)
                : nv2a_wide_hud_shift(wide->hud_side, wide_scale(), wide->squeeze, centre);
        }
    }
}

/*
 * Display > HUD > HUD scale (nv2a_hud_scale.h): between the marks of a
 * HUD piece it sizes, in one player's view, each draw -- 2D and 3D
 * alike, after any move to its edge above -- is drawn at its size about
 * the inner corner of the HUD's margin on the piece's side, at the top
 * or the bottom (the screen's centre for a piece in the middle), by the
 * shader's hudSize, and its window clip with it (below). The margin
 * across is the squeeze's share of the title's where the piece was moved
 * to the wide screen's edge. Each piece is logged at each size, with its
 * first screen-space draw's extent, so a log shows each piece's corner.
 */
static void draw_hud_size(const Nv2aDraw *d)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    struct Nv2aWideFrame *wide = nv2a_wide_frame();
    const struct Nv2aDisplayOptions *video = nv2a_display_options();
    const float *vbuf = d->vbuf;
    const uint32_t out_n = d->out_n, stride_floats = d->stride_floats, vc_vb = d->vc_vb;
    const int slot = d->slot;
    const int *attr_at = d->attr_at;
    wide->hud_size[0] = wide->hud_size[1] = wide->hud_size[2] = 0.0f;
    if ((wide->hud_flags & NV2A_WIDE_HUD_SIZED) && wide->hud_whole
        && nv2a_wide_frame_sized(regs->clip_w, regs->clip_h)) {
        int tenths = video->hud_tenths;
        float k = nv2a_hud_size(tenths);
        if (k != 1.0f) {
            static unsigned char told[256];
            int moved = wide->hud == NV2A_WIDE_HUD_LEFT || wide->hud == NV2A_WIDE_HUD_RIGHT;
            nv2a_hud_anchor(wide->hud_side, (wide->hud_flags & NV2A_WIDE_HUD_LOW) != 0,
                            moved ? wide_scale() : 1.0f, &wide->hud_size[1], &wide->hud_size[2]);
            wide->hud_size[0] = k - 1.0f;
            if (told[wide->hud_piece & 0xFFu] != (unsigned char)tenths
                && (!draw_screen_space(slot) || (!vc_vb && attr_at[0] >= 0))) {
                char ext[96] = ", 3D";
                told[wide->hud_piece & 0xFFu] = (unsigned char)tenths;
                if (draw_screen_space(slot)) {
                    float lo = 1e30f, hi = -1e30f, ylo = 1e30f, yhi = -1e30f;
                    uint32_t k4;
                    for (k4 = 0; k4 < out_n; k4++) {
                        const float *p4 = &vbuf[(size_t)k4 * stride_floats + (uint32_t)attr_at[0]];
                        if (p4[0] < lo) lo = p4[0];
                        if (p4[0] > hi) hi = p4[0];
                        if (p4[1] < ylo) ylo = p4[1];
                        if (p4[1] > yhi) yhi = p4[1];
                    }
                    snprintf(ext, sizeof ext, ", its 2D at x %.0f..%.0f, y %.0f..%.0f",
                             (double)lo, (double)hi, (double)ylo, (double)yhi);
                }
                recomp_log(RL_INFO, HUD, " piece %u: drawn at %.1fx about (%.3f, %.3f) in NDC%s%s\n",
                        wide->hud_piece, (double)k, (double)wide->hud_size[1],
                        (double)wide->hud_size[2], moved ? ", at the wide screen's edge" : "", ext);
            }
        }
    }
}

/*
 * The side fill drawn draw by draw (nv2a_wide_fill_copy): on a filled
 * frame, from the menu's mark on, each draw on the widened frame that
 * isn't a part with a side of its own is drawn in the middle, between
 * the source columns, and again on each side, magnified about its source
 * (wide_fill_copies), so that a part drawn over the sides (the moving
 * rectangles) is kept there and the sides show what is under it. A copy
 * of the frame (a draw that samples one of the title's surfaces) carries
 * the sides as they are. Until the frame has such a part, the flip still
 * copies the columns over all of it (nv2a_present), as it did before.
 */
static void draw_wide_copy(void)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    const struct Nv2aSurfaces *targets = nv2a_surfaces();
    struct Nv2aWideFrame *wide = nv2a_wide_frame();
    wide->copy = 0;
    if (wide->fill && !wide->moved && wide->hud_side == NV2A_WIDE_HUD_NONE && nv2a_wide_scene()
        && nv2a_wide_frame_sized(regs->clip_w, regs->clip_h) && targets->current >= 0
        && targets->slots[targets->current].shape > NV2A_WIDE_4_3 && targets->fbo_pw && targets->fbo_ph) {
        int st, copy = 0;
        for (st = 0; st < 4; st++)
            if (regs->psh.tex_bound[st] && surface_find(regs->tex[st].offset, 0, 0, 1) >= 0) copy = 1;
        wide->copy = !copy;
    }
}

/* The vertices, where each attribute sits in them, and the value of
 * each one the program reads that has no array (see the device). */
static void draw_vertices(const Nv2aDraw *d)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    const Nv2aGfx *gfx = nv2a_gl_device();
    const float *vbuf = d->vbuf;
    const uint32_t out_n = d->out_n, stride_floats = d->stride_floats, const_mask = d->const_mask, vc_vb = d->vc_vb;
    const int *attr_at = d->attr_at;
    { PROF_T0();
      if (vc_vb) {
          gfx->vbuf_bind(vc_vb, stride_floats, attr_at, const_mask,
                       (const float (*)[4])regs->const_attr);
      } else {
          gfx->vertices(vbuf, out_n, stride_floats, attr_at, const_mask,
                      (const float (*)[4])regs->const_attr);
          nv2a_profile()->vbo_bytes += (unsigned long)out_n * stride_floats * sizeof(float);
      }
      PROF_ADD(vbo); }
}

/* The draw's program, made current. */
static void draw_program(int slot)
{
    struct Nv2aRegs *regs = nv2a_regs_mut();
    const Nv2aGfx *gfx = nv2a_gl_device();
    const struct Nv2aProgSlot *pcache = program_slots();
    struct Nv2aLastSet *last_set = program_last();
    if (g_cur_slot != slot) {
        nv2a_profile()->n_prog_switch++;
        gfx->prog_use(pcache[slot].prog);
        g_cur_prog = pcache[slot].prog;
        g_cur_slot = slot;
        /* Uniforms belong to the program object, so a switch invalidates
         * everything remembered about them. */
        regs->consts_dirty = 1;
        last_set->tex_enable = -1;
        last_set->alpha_func = -1;
        last_set->vp_scale[0] = 1e30f;
        last_set->psh_ok = 0;
    }
}

/* The viewport the shader's epilogue divides by. The title programs it
 * into the hardware registers and, separately, into the constants its own
 * program multiplies by (c[58]/c[59] in JSRF's case) -- they come from one
 * SetViewport, so they agree, and the registers are the ones that are
 * meaningful even for a program that skips the transform. Falling back to
 * the surface size keeps a title that never sets them from collapsing
 * every vertex onto the origin. */
static void draw_viewport_default(void)
{
    struct Nv2aRegs *regs = nv2a_regs_mut();
    const struct Nv2aSurfaces *targets = nv2a_surfaces();
    if (regs->u.vp_scale[0] == 0.0f && regs->u.vp_scale[1] == 0.0f) {
        regs->u.vp_scale[0] = (float)targets->fbo_w * 0.5f;
        regs->u.vp_scale[1] = (float)targets->fbo_h * -0.5f;
        regs->u.vp_scale[2] = 1.0f; regs->u.vp_scale[3] = 1.0f;
        regs->u.vp_off[0] = (float)targets->fbo_w * 0.5f;
        regs->u.vp_off[1] = (float)targets->fbo_h * 0.5f;
        regs->u.vp_off[2] = 0.0f; regs->u.vp_off[3] = 0.0f;
    }
}

/*
 * Which space the program left its position in.
 *
 * Mode 0 says screen pixels and un-applies the viewport; mode 1 says clip
 * space and passes it through. The fixed-function path is definitely
 * mode 0 -- the composite matrix has the viewport multiplied into it, as
 * one vertex's z of exactly 16,777,215 proved. Whether a title's own
 * vertex program is in the same space depends on whether the driver folded
 * the viewport into that program's constants or left it to the hardware
 * stage after the program, and those two produce identical pictures for
 * anything drawn in screen space to begin with -- which the interface is.
 *
 * The geometry that is neither is exactly the geometry that is in the
 * wrong place: the traffic and the characters. RECOMP_GL_POSMODE=9 asks
 * for one mode per pipeline so the two can be compared in one frame.
 */
static void draw_pos_fog_uniforms(int slot)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    const Nv2aGfx *gfx = nv2a_gl_device();
    if (nv2a_gl_uses(slot, NV2A_U_POSMODE))
        gfx->uniform_i(NV2A_U_POSMODE, draw_pos_mode());
    /* Whether the fog register carries a real factor or a flat 1.0, and how
     * a fog distance becomes that factor. Uniforms belong to the program
     * object, so these go in per draw like the rest -- the last three only
     * with fog on, since with it off the shader never reads them. */
    if (nv2a_gl_uses(slot, NV2A_U_FOGENABLE))
        gfx->uniform_i(NV2A_U_FOGENABLE, regs->fog_enable ? 1 : 0);
    if (regs->fog_enable && nv2a_gl_uses(slot, NV2A_U_FOGMODE)) {
        /* NV097_SET_FOG_MODE, folded for the shader: 0 linear, 1 exp,
         * 2 exp2, plus 4 for the forms that take the absolute value. */
        int m;
        switch (regs->fog_mode) {
        case 0x0800: m = 1; break;   /* EXP */
        case 0x0801: m = 2; break;   /* EXP2 */
        case 0x0802: m = 5; break;   /* EXP_ABS */
        case 0x0803: m = 6; break;   /* EXP2_ABS */
        case 0x0804: m = 4; break;   /* LINEAR_ABS */
        default:     m = 0; break;   /* LINEAR (0x2601) */
        }
        gfx->uniform_i(NV2A_U_FOGMODE, m);
    }
    if (regs->fog_enable && nv2a_gl_uses(slot, NV2A_U_FOGPARAM))
        nv2a_gl_uni2f(NV2A_U_FOGPARAM, regs->fog_params[0], regs->fog_params[1]);
    if (regs->fog_enable && nv2a_gl_uses(slot, NV2A_U_FOGPLANE))
        gfx->uniform_f(NV2A_U_FOGPLANE, regs->fog_plane, 1);
}

/* The fixed-function transform, for the shaders that use it. Uploaded
 * whenever it changed or the program did, since uniforms belong to the
 * program object. */
static void draw_ff_uniforms(int slot)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    const Nv2aGfx *gfx = nv2a_gl_device();
    if (nv2a_gl_uses(slot, NV2A_U_ZCLIP))
        nv2a_gl_uni2f(NV2A_U_ZCLIP, regs->u.z_clip[0], regs->u.z_clip[1]);
    if (nv2a_gl_uses(slot, NV2A_U_LITAMBIENT)) {
        /* RECOMP_GL_FF_LIGHT=<f>: how much light to add to a batch the title
         * asked the hardware to light. 0 keeps today's behaviour exactly. */
        const char *v = sw_text(SW_RECOMP_GL_FF_LIGHT);
        const float amt = v ? (float)atof(v) : 0.0f;
        nv2a_gl_uni1f(NV2A_U_LITAMBIENT, amt);
    }
    /* The fixed-function lighting's state, for a lit batch. Uploaded every
     * draw: the title changes the light's colour between batches (its pause
     * map colours each element that way), and uniforms are per program. */
    /* Model-view 0: the lighting's eye space, and the fog distance's. */
    if (nv2a_gl_uses(slot, NV2A_U_FFMV))
        gfx->uniform_f(NV2A_U_FFMV, &regs->ff_mv[0][0], 4);
    /* Its inverse: the lighting's normals, and the generated texture
     * coordinates' of an unlit batch. */
    if (nv2a_gl_uses(slot, NV2A_U_FFIMV))
        gfx->uniform_f(NV2A_U_FFIMV, &regs->ff_imv[0][0], 4);
    if (nv2a_gl_uses(slot, NV2A_U_LTSCENEAMB)) {
        gfx->uniform_f(NV2A_U_LTSCENEAMB, regs->scene_ambient, 1);
        gfx->uniform_f(NV2A_U_LTMATEM, regs->material_emission, 1);
        nv2a_gl_uni1f(NV2A_U_LTMATALPHA, regs->material_alpha);
        gfx->uniform_f(NV2A_U_LTAMB, &regs->light_amb[0][0], 8);
        gfx->uniform_f(NV2A_U_LTDIF, &regs->light_dif[0][0], 8);
        gfx->uniform_f(NV2A_U_LTSPC, &regs->light_spc[0][0], 8);
        gfx->uniform_f(NV2A_U_LTDIR, &regs->light_dir[0][0], 8);
        gfx->uniform_f(NV2A_U_LTHALF, &regs->light_half[0][0], 8);
        gfx->uniform_f(NV2A_U_LTPOS, &regs->light_pos[0][0], 8);
        gfx->uniform_f(NV2A_U_LTATT, &regs->light_att[0][0], 8);
        gfx->uniform_f(NV2A_U_LTRANGE, regs->light_range, 8);
        gfx->uniform_f(NV2A_U_LTSPOTDIR, &regs->light_spot_dir[0][0], 8);
        { float eye[4]; memcpy(eye, regs->eye_position, sizeof eye);
          if (eye[3] == 0.0f) eye[3] = 1.0f;
          gfx->uniform_f(NV2A_U_LTEYE, eye, 1); }
        /* The exponent: the title hands the hardware six coefficients of
         * its own approximation (NV097_SET_SPECULAR_PARAMS), which xemu
         * fits back to an exponent. Not reconstructed here yet -- every lit
         * batch this title draws has a black specular colour. */
        nv2a_gl_uni1f(NV2A_U_LTSPECPOW, 16.0f);
    }
    if (nv2a_gl_uses(slot, NV2A_U_FFMAT)) {
        gfx->uniform_f(NV2A_U_FFMAT, &regs->u.ff_mat[0][0], 4);
        if (nv2a_gl_uses(slot, NV2A_U_FFREVZ)) {
            float rr[4];
            ff_revz_row(rr);
            gfx->uniform_f(NV2A_U_FFREVZ, rr, 1);
        }
        if (nv2a_gl_uses(slot, NV2A_U_FFVPOFF)) {
            float off[4];
            nv2a_vsh_ff_vpoff(regs->vp_off_reg, off);
            gfx->uniform_f(NV2A_U_FFVPOFF, off, 1);
        }
        if (nv2a_gl_uses(slot, NV2A_U_FFTEXMAT))
            gfx->uniform_f(NV2A_U_FFTEXMAT, &regs->u.ff_texmat[0][0], 16);
    }
}

/* The constant file, to the program: whole when the backend takes it
 * whole, else what changed since the program last had it. */
static void draw_consts(int slot)
{
    GlProfile *profile = nv2a_profile();
    struct Nv2aRegs *regs = nv2a_regs_mut();
    const Nv2aGfx *gfx = nv2a_gl_device();
    if (!gfx->uniform_f_part) {
        if (regs->consts_dirty) {
            PROF_T0();
            gfx->uniform_f(NV2A_U_C, &regs->u.c[0][0], NV2A_VSH_NUM_CONSTS);
            regs->consts_dirty = 0;
            PROF_ADD(unif);
            profile->n_const_upload++;
            profile->unif_vec4 += NV2A_VSH_NUM_CONSTS;
        }
    } else if (nv2a_gl_uses(slot, NV2A_U_C)) {
        /* What changed since this program last had the constants (see
         * program_const_changed), in runs; a gap of a few unchanged ones inside a
         * run is sent along rather than split around. */
        const struct Nv2aConstStamps *stamps = program_const_stamps();
        uint32_t from = program_slots()[slot].csync;
        PROF_T0();
        if (from && stamps->last >= from) {
            int i = 0, ok = 1;
            while (ok && i < NV2A_VSH_NUM_CONSTS) {
                int j, g;
                if (stamps->stamp[i] < from) { i++; continue; }
                j = i + 1;
                for (;;) {
                    while (j < NV2A_VSH_NUM_CONSTS && stamps->stamp[j] >= from) j++;
                    for (g = j; g < NV2A_VSH_NUM_CONSTS && g < j + 4 && stamps->stamp[g] < from; g++) ;
                    if (g < NV2A_VSH_NUM_CONSTS && g < j + 4) { j = g; continue; }
                    break;
                }
                ok = gfx->uniform_f_part(NV2A_U_C, i, &regs->u.c[i][0], j - i);
                profile->n_const_upload++;
                profile->unif_vec4 += (unsigned long)(j - i);
                i = j;
            }
            if (!ok) from = 0;
        }
        if (!from) {
            gfx->uniform_f(NV2A_U_C, &regs->u.c[0][0], NV2A_VSH_NUM_CONSTS);
            profile->n_const_upload++;
            profile->unif_vec4 += NV2A_VSH_NUM_CONSTS;
        }
        program_consts_sent(slot);
        regs->consts_dirty = 0;
        PROF_ADD(unif);
    }
}

/* The viewport and widescreen's and HUD scale's moves, to the program,
 * when one of them or the surface changed. */
static void draw_viewport_uniforms(void)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    const Nv2aGfx *gfx = nv2a_gl_device();
    const struct Nv2aSurfaces *targets = nv2a_surfaces();
    struct Nv2aWideFrame *wide = nv2a_wide_frame();
    struct Nv2aLastSet *last_set = program_last();
    /* Widescreen's 2D squeeze (see nv2a_widescreen): ndc.x is
     * (x - vpOff.x) / vpScale.x, so 1/s more scale is s the width (at 16:9,
     * 4/3 more scale and 3/4 the width). */
    float vp_scale_eff[4];
    memcpy(vp_scale_eff, regs->u.vp_scale, sizeof vp_scale_eff);
    if (wide->squeeze) vp_scale_eff[0] *= 1.0f / wide_scale();
    if (memcmp(last_set->vp_scale, vp_scale_eff, sizeof vp_scale_eff)
     || memcmp(last_set->vp_off, regs->u.vp_off, sizeof regs->u.vp_off)
     || last_set->wide_shift != wide->shift
     || last_set->wide_across != wide->across
     || last_set->wide_off != wide->off
     || memcmp(last_set->hud_size, wide->hud_size, sizeof wide->hud_size)
     || last_set->fbo_w != targets->fbo_w || last_set->fbo_h != targets->fbo_h) {
        /* The viewport, whenever it or the surface it is on changes: vpSurface
         * and vpRect hold the surface's size, and a title can draw to a
         * surface of another size without writing the viewport again.
         *
         * The depth buffer was measured holding the entire scene inside one
         * millionth of its range, which makes depth testing a coin toss and is
         * exactly what an object hanging in mid-air in front of the building
         * it should be behind looks like. The epilogue turns screen-space z
         * into NDC with these two numbers, so they are the first thing to
         * look at. */
        static int shown;
        if (shown < 6) {
            shown++;
            recomp_log_i(RL_INFO, GL, " viewport scale (%.1f %.1f %.1f %.1f) "
                    "offset (%.1f %.1f %.1f %.1f)  xf_mode=%u\n",
                    regs->u.vp_scale[0], regs->u.vp_scale[1], regs->u.vp_scale[2], regs->u.vp_scale[3],
                    regs->u.vp_off[0], regs->u.vp_off[1], regs->u.vp_off[2], regs->u.vp_off[3],
                    regs->xf_mode);
        }
        gfx->uniform_f(NV2A_U_VPSCALE, vp_scale_eff, 1);
        gfx->uniform_f(NV2A_U_VPOFF, regs->u.vp_off, 1);
        nv2a_gl_uni2f(NV2A_U_VPSURFACE, (float)targets->fbo_w, (float)targets->fbo_h);
        {   /* Where the viewport is on the surface, for a vertex program's
             * screen-space oPos (nv2a_vsh_vprect). Unscaled by the widescreen
             * squeeze, which acts inside the viewport through vpScale. */
            float r[4];
            nv2a_vsh_vprect(regs->u.vp_off, regs->u.vp_scale,
                            (float)targets->fbo_w, (float)targets->fbo_h, r);
            gfx->uniform_f(NV2A_U_VPRECT, r, 1);
        }
        nv2a_gl_uni1f(NV2A_U_WIDESHIFT, wide->shift);
        nv2a_gl_uni1f(NV2A_U_WIDEACROSS, wide->across);
        nv2a_gl_uni1f(NV2A_U_WIDEOFF, wide->off);
        gfx->uniform_f(NV2A_U_HUDSIZE, wide->hud_size, 1);
        memcpy(last_set->vp_scale, vp_scale_eff, sizeof vp_scale_eff);
        memcpy(last_set->vp_off, regs->u.vp_off, sizeof regs->u.vp_off);
        last_set->wide_shift = wide->shift;
        last_set->wide_across = wide->across;
        last_set->wide_off = wide->off;
        memcpy(last_set->hud_size, wide->hud_size, sizeof wide->hud_size);
        last_set->fbo_w = targets->fbo_w; last_set->fbo_h = targets->fbo_h;
    }
}

/* Bind every stage the combiner shader samples.
 *
 * Coordinates are normalised for a swizzled or compressed texture and in
 * texels for a linear one, so the scale that turns them into GL's [0,1]
 * belongs to the texture and not to the draw. Sampling a surface the
 * title rendered into a moment ago is render-to-texture, and the live
 * framebuffer is the answer rather than the bytes at that address. */
static void draw_textures(const Nv2aDraw *d)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    const Nv2aGfx *gfx = nv2a_gl_device();
    const struct Nv2aSurfaces *targets = nv2a_surfaces();
    const struct Nv2aProgSlot *pcache = program_slots();
    struct Nv2aLastSet *last_set = program_last();
    const struct Nv2aTexEntry *entries = texture_entries();
    const int slot = d->slot, over = d->over;
    {
        int st, srcslot[4] = { -1, -1, -1, -1 };
        for (st = 0; st < 4; st++) {
            uint32_t tex = 0;
            float sx = 1.0f, sy = 1.0f;
            int flip;
            Nv2aSampler bsmp;                   /* how the draw samples a texture */
            const Nv2aSampler *bound = NULL;    /* ... NULL for a surface's own */

            int sslot = -1;

            if (regs->psh.tex_bound[st]) {
                tex = surface_texture_for(&regs->tex[st], &sx, &sy, &sslot);
                if (tex && sslot >= 0 && up_log() > 0)
                    up_seen(targets->slots[sslot].offset, targets->slots[sslot].w, targets->slots[sslot].h, 1, 0);
                if (!tex) {
                    sx = sy = 1.0f;
                    tex_set_upload_bias((regs->psh.tex_signed[st] & 0x10) != 0);
                    tex = upload_texture(&regs->tex[st]);
                    tex_set_upload_bias(0);
                    if (tex) {
                        int tex_slot = texture_slot();
                        up_note(tex_slot, draw_screen_space(slot), over,
                                regs->psh.tex_mode[st], regs->psh.tex_alpha_only[st],
                                (pcache[slot].tex_made >> st) & 1);
                        /* A graffiti copy made for this draw (upg_capture). */
                        if (tex_slot >= 0 && entries[tex_slot].tex)
                            tex = entries[tex_slot].tex;
                        /* Sampled as the draw asks, over a copy's levels
                         * where the entry holds one. */
                        bsmp = texture_sampler();
                        bsmp.above = tex_slot >= 0 ? entries[tex_slot].above : 0;
                        bound = &bsmp;
                        up_other_way(tex_slot);
                        if (tex_slot >= 0 && up_log() > 0
                         && (entries[tex_slot].w > NV2A_UP_SIDE_MAX
                          || entries[tex_slot].h > NV2A_UP_SIDE_MAX))
                            up_seen(entries[tex_slot].offset, entries[tex_slot].w,
                                    entries[tex_slot].h, 0, entries[tex_slot].upg);
                    }
                    if (tex && !fmt_is_swz(regs->tex[st].color)
                            && !fmt_is_dxt(regs->tex[st].color)) {
                        sx = 1.0f / (float)regs->tex[st].width;
                        sy = 1.0f / (float)regs->tex[st].height;
                    }
                }
            }
            gfx->texture(st, tex, bound);
            /* A surface sampled as a format with no alpha bits reads alpha 1
             * on the console, as decode_texel gives it from memory. Our
             * targets are RGBA8 and keep the alpha every draw wrote, which
             * the console's R5G6B5 surface has no bits for. The boost dash
             * samples its 512x512 copy as R5G6B5 and lays it over the frame
             * by that alpha, so the stray alpha let the frame under it show
             * through in hard-edged patches. */
            if (sslot >= 0 && tex && gfx->texture_opaque)
                gfx->texture_opaque(st, fmt_opaque(regs->tex[st].color));
            /* A surface this backend rendered holds its picture the GL way
             * up: the vertex stage sends screen y = 0 to NDC +1, so the top
             * row of the picture is the LAST row of the framebuffer. A
             * texture decoded from guest memory is the other way up (row 0
             * is the top), and the coordinates are the title's, so sampling
             * a surface has to turn t around: t' = 1 - t (see rt_bottom_up).
             *
             * Without it every render-to-texture pass turned the picture
             * over. JSRF's normal frame passes through exactly one (the
             * off-screen frame copied into the display buffer), which the
             * window and the BMP writer had been compensating for by showing
             * framebuffers upside down. The boost dash adds a second pass --
             * the world rendered to a 512x512 and a 128x128 target and
             * copied into the frame -- so during a boost the world was drawn
             * upside down under a HUD that was the right way up. */
            if (nv2a_gl_uses(slot, (NV2A_U_TEX0 + st)))
                gfx->uniform_i((NV2A_U_TEX0 + st), st);
            flip = (sslot >= 0 && gfx->rt_bottom_up);
            if (nv2a_gl_uses(slot, (NV2A_U_TEXSCALE0 + st)))
                nv2a_gl_uni2f((NV2A_U_TEXSCALE0 + st), sx, flip ? -sy : sy);
            if (nv2a_gl_uses(slot, (NV2A_U_TEXOFF0 + st)))
                nv2a_gl_uni2f((NV2A_U_TEXOFF0 + st), 0.0f, flip ? 1.0f : 0.0f);
            if (nv2a_gl_uses(slot, (NV2A_U_BUMPMAT0 + st)))
                gfx->uniform_f((NV2A_U_BUMPMAT0 + st), regs->tex[st].bump_mat, 1);
            if (nv2a_gl_uses(slot, (NV2A_U_BUMPSCALE0 + st)))
                nv2a_gl_uni1f((NV2A_U_BUMPSCALE0 + st), regs->tex[st].bump_scale);
            if (nv2a_gl_uses(slot, (NV2A_U_BUMPOFF0 + st)))
                nv2a_gl_uni1f((NV2A_U_BUMPOFF0 + st), regs->tex[st].bump_off);
            srcslot[st] = sslot;
        }
        last_set->tex0 = 0;    /* unit 0 is no longer what the cache remembers */
        PROF_STEP(STEP_TEX);

        draw_probes_textures(srcslot);
    }
}

/* The fog's colour, the combiner's constants, the W-buffer's polygon
 * offset and the alpha test, to the program. */
static void draw_pixel_uniforms(int slot)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    const Nv2aGfx *gfx = nv2a_gl_device();
    struct Nv2aLastSet *last_set = program_last();
    if (nv2a_gl_uses(slot, NV2A_U_FOGCOLOR))
        nv2a_gl_uni4f(NV2A_U_FOGCOLOR,
                    (regs->fog_color & 0xFF) / 255.0f,          /* R: low byte */
                    ((regs->fog_color >> 8) & 0xFF) / 255.0f,
                    ((regs->fog_color >> 16) & 0xFF) / 255.0f,  /* B */
                    ((regs->fog_color >> 24) & 0xFF) / 255.0f);
    psh_consts_send(slot);
    /* The W-buffer variant writes its own depth, which GL's polygon offset
     * never reaches, so that shader adds the offset itself (nv2a_psh.c): the
     * bias goes over in depth units, one step of a 24-bit buffer each. */
    if (nv2a_gl_uses(slot, NV2A_U_POLYOFF)) {
        float factor, units;
        poly_offset_gl(&factor, &units);
        nv2a_gl_uni2f(NV2A_U_POLYOFF, factor, units / (float)(1u << DEPTH_BITS));
    }
    {
        /* RECOMP_GL_NOALPHATEST=1 passes every fragment.
         *
         * The props are drawn and the surface they stand on is not, and the
         * surface is static world geometry that the world-only render shows
         * arriving correctly elsewhere. So the deck is probably being
         * submitted and then thrown away per-fragment, and alpha test is the
         * only thing in this pipeline that throws away a fragment of an
         * otherwise perfect triangle. A road texture whose alpha decodes to
         * zero would vanish completely while every bollard and bus standing
         * on it stayed exactly where it is -- which is the picture. */
        const int noalpha = sw_given(SW_RECOMP_GL_NOALPHATEST);
        int af;
        af = (regs->alpha_test && !noalpha) ? (regs->alpha_func - 0x0200 + 1) : 0;
        if (af != last_set->alpha_func || regs->alpha_ref != last_set->alpha_ref) {
            gfx->uniform_i(NV2A_U_ALPHAFUNC, af);
            nv2a_gl_uni1f(NV2A_U_ALPHAREF, regs->alpha_ref);
            last_set->alpha_func = af; last_set->alpha_ref = regs->alpha_ref;
        }
    }
}

    /* The window clip. A rectangle that covers the surface is the same as
     * none and costs a state change per draw to say so, which is why the
     * test is here and not in a backend. */
static void draw_clip(Nv2aRenderState *rs)
{
    struct Nv2aRegs *regs = nv2a_regs_mut();
    const struct Nv2aSurfaces *targets = nv2a_surfaces();
    struct Nv2aWideFrame *wide = nv2a_wide_frame();
    { /* In the title's pixels, the far edges exclusive. */
      uint32_t cx0 = 0, cy0 = 0, cx1 = targets->fbo_w, cy1 = targets->fbo_h;
      int clip = 0;
      if (regs->wclip_valid && regs->wclip_type == 0) {
          uint32_t x0 =  regs->wclip_h[0]        & 0xFFFu;
          uint32_t x1 = (regs->wclip_h[0] >> 16) & 0xFFFu;
          uint32_t y0 =  regs->wclip_v[0]        & 0xFFFu;
          uint32_t y1 = (regs->wclip_v[0] >> 16) & 0xFFFu;
          if (x1 > x0 && y1 > y0
           && (x0 > 0 || y0 > 0 || x1 + 1 < targets->fbo_w || y1 + 1 < targets->fbo_h)) {
              /* Inclusive corners: the far edges one further. */
              cx0 = x0; cy0 = y0; cx1 = x1 + 1; cy1 = y1 + 1;
              clip = 1;
              regs->wclip_applied++;
          }
      }
      /* Widescreen: what moved toward the centre takes its rectangle
       * with it, and an overlay stays inside the 4:3 screen it was
       * drawn for -- the title parks some just past its edges, out of
       * sight on the console and in plain view once squeezed. */
      if (wide->hud != NV2A_WIDE_HUD_NONE) {
          /* A HUD piece's: squeezed, then moved with it to its edge,
           * where the screen's edge does what the 4:3 edge did. Its
           * first draw is logged, once a piece. */
          static unsigned char told[256];
          uint32_t was0 = cx0, was1 = cx1;
          nv2a_wide_hud_clip_x(targets->fbo_w, wide_scale(), wide->hud, &cx0, &cx1);
          clip = 1;
          if (!told[wide->hud_piece & 0xFFu]) {
              told[wide->hud_piece & 0xFFu] = 1;
              recomp_log(RL_INFO, WIDE, " HUD piece %u: drawn at the %s edge, %s, moved %.1f "
                      "title pixels; clip x %u..%u -> %u..%u\n", wide->hud_piece,
                      wide->hud < 0 ? "left" : "right",
                      !wide->squeeze ? "3D" : (wide->hud_flags & NV2A_WIDE_HUD_OWN_VIEW)
                          ? "2D squeezed in its own viewport" : "2D squeezed",
                      (double)fabsf(wide->shift), was0, was1, cx0, cx1);
          }
      } else if ((wide->squeeze || wide->shift != 0.0f) && !wide->whole
                 && wide->half == NV2A_WIDE_HUD_NONE) {
          nv2a_wide_clip_x(targets->fbo_w, wide_scale(), &cx0, &cx1);
          clip = 1;
      }
      /* A HUD piece at HUD scale's size (do_draw, hudSize): its clip
       * sized with it, about the same point, so a strip that cuts off
       * what moves past its edges still does. */
      if (wide->hud_size[0] != 0.0f) {
          nv2a_hud_clip(targets->fbo_w, targets->fbo_h, 1.0f + wide->hud_size[0], wide->hud_size[1],
                        wide->hud_size[2], &cx0, &cy0, &cx1, &cy1);
          clip = 1;
      }
      /* A menu's 3D map, its yellow lines with it: from the grey bar's
       * top down, in the light grid, not over the dark grid above it. */
      if (wide->map) {
          if (cy0 < NV2A_WIDE_LINES_TOP) cy0 = NV2A_WIDE_LINES_TOP;
          if (cy1 < cy0) cy1 = cy0;
          clip = 1;
      }
      /* A copy of a menu's backdrop, moved out: its half of the screen,
       * to the screen's edge. A part's grid is drawn as both copies, the
       * right one after (wide_slab_right), with the right half's clip. */
      if (wide->half != NV2A_WIDE_HUD_NONE) {
          if (wide->slab) {
              uint32_t rx0 = cx0, rx1 = cx1;
              nv2a_wide_half_clip_x(targets->fbo_w, wide_scale(), NV2A_WIDE_HUD_RIGHT_HALF, &rx0, &rx1);
              wide->slab_clip[0] = nv2a_gl_raster_x(rx0); wide->slab_clip[1] = nv2a_gl_raster_y(cy0);
              wide->slab_clip[2] = nv2a_gl_raster_x(rx1); wide->slab_clip[3] = nv2a_gl_raster_y(cy1);
          }
          nv2a_wide_half_clip_x(targets->fbo_w, wide_scale(), wide->half, &cx0, &cx1);
          clip = 1;
      }
      if (clip) {
          /* The device takes raster pixels. */
          rs->scissor_enable = 1;
          rs->scissor[0] = nv2a_gl_raster_x(cx0); rs->scissor[1] = nv2a_gl_raster_y(cy0);
          rs->scissor[2] = nv2a_gl_raster_x(cx1); rs->scissor[3] = nv2a_gl_raster_y(cy1);
      }
      /* The side fill drawn draw by draw: the draw itself in the middle,
       * from source column to source column, inside its own clip, which
       * its copies on the sides keep (wide_fill_copies). */
      if (wide->copy) {
          uint32_t mx0, mx1, src;
          float k, off;
          if (clip) memcpy(wide->copy_clip, rs->scissor, sizeof wide->copy_clip);
          else {
              wide->copy_clip[0] = 0; wide->copy_clip[1] = 0;
              wide->copy_clip[2] = targets->fbo_pw; wide->copy_clip[3] = targets->fbo_ph;
          }
          if (nv2a_wide_fill_copy(targets->fbo_pw, nv2a_wide_squeeze_of(targets->slots[targets->current].shape),
                                  NV2A_WIDE_HUD_NONE, &mx0, &mx1, &src, &k, &off)) {
              if (mx0 < wide->copy_clip[0]) mx0 = wide->copy_clip[0];
              if (mx1 > wide->copy_clip[2]) mx1 = wide->copy_clip[2];
              if (mx1 < mx0) mx1 = mx0;
              rs->scissor_enable = 1;
              rs->scissor[0] = mx0; rs->scissor[1] = wide->copy_clip[1];
              rs->scissor[2] = mx1; rs->scissor[3] = wide->copy_clip[3];
          } else {
              wide->copy = 0;
          }
      } }
}

/* Everything about this draw that is neither a shader nor a uniform,
 * handed over in the console's own terms. What OpenGL does with it is in
 * nv2a_gfx_gl.c. */
static void draw_state(const Nv2aDraw *d)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    const Nv2aGfx *gfx = nv2a_gl_device();
    const int slot = d->slot;
    const uint32_t out_n = d->out_n;
    {
        Nv2aRenderState rs;
        memset(&rs, 0, sizeof rs);
        rs.depth_test  = regs->depth_test;
        rs.depth_write = regs->depth_mask;
        rs.depth_func  = regs->depth_func;

        if (g_draw_probes_on) draw_depth_views(&rs, slot, out_n);
        rs.blend_enable = regs->blend_enable;
        rs.blend_src    = regs->blend_src;
        rs.blend_dst    = regs->blend_dst;
        rs.alpha_test   = regs->alpha_test;
        rs.cull_enable  = regs->cull_enable;
        rs.color_mask   = regs->color_mask;
        rs.zclamp       = regs->zminmax;
        rs.w_buffer     = regs->psh.w_buffer;
        rs.cull_face    = regs->cull_face;
        rs.front_face   = regs->front_face;
        /* Stencil. */
        rs.stencil_test  = regs->stencil_en ? 1 : 0;
        rs.stencil_func  = regs->stencil_func;
        rs.stencil_ref   = regs->stencil_ref;
        rs.stencil_rmask = regs->stencil_fmask;
        rs.stencil_wmask = regs->stencil_wmask;
        rs.stencil_op[0] = regs->stencil_op[0];
        rs.stencil_op[1] = regs->stencil_op[1];
        rs.stencil_op[2] = regs->stencil_op[2];
        rs.poly_offset = regs->poly_fill_en ? 1 : 0;
        poly_offset_gl(&rs.poly_factor, &rs.poly_units);
        draw_clip(&rs);
        g_draw_rs = rs;
        gfx->state(&rs);
    }
}

/* The draw counted, by kind, and on its surface. */
static void draw_counts(int inl)
{
    struct Nv2aRegs *regs = nv2a_regs_mut();
    struct Nv2aSurfaces *targets = nv2a_surfaces();
    if (inl) regs->draws_inline++; else regs->draws_array++;
    regs->draws_xf[regs->xf_mode & 3]++;
    if (regs->ff_skin_mode && regs->xf_mode == NV2A_XF_MODE_FIXED)
        regs->draws_skinned++;
    if (regs->depth_test) regs->draws_depth_on++;
    if (targets->current >= 0) {
        if (regs->depth_test || regs->stencil_en) targets->slots[targets->current].dtest++;
        else targets->slots[targets->current].dother++;
    }
}

/* The draw, drawn: through the see-through fix, and widescreen's copies. */
static void draw_issue(const Nv2aDraw *d)
{
    struct Nv2aRegs *regs = nv2a_regs_mut();
    const Nv2aGfx *gfx = nv2a_gl_device();
    const struct Nv2aSurfaces *targets = nv2a_surfaces();
    struct Nv2aWideFrame *wide = nv2a_wide_frame();
    const struct Nv2aProgSlot *pcache = program_slots();
    struct Nv2aLastSet *last_set = program_last();
    const uint32_t out_n = d->out_n, vc_vb = d->vc_vb;
    const int mode = d->mode, slot = d->slot, inl = d->inl, vc_i32 = d->vc_i32, vc_seq = d->vc_seq;
    if (!targets->lost) {
        /* The see-through fix (nv2a_seethru.h): a see-through draw that
         * writes depth is split by its pixels' alpha (nv2a_psh.h), with the
         * alpha test the title asked for kept: its opaque pixels first, in
         * place, as the title draws them; then its see-through ones, with no
         * depth writes, held back to the end of the pass. A draw after it
         * that writes no depth is held back whole. An outline after split
         * pieces is drawn only where the fix hasn't marked their see-through
         * pixels, and the mark is cleared after it. A skinned mesh no outline
         * follows, over such pieces, is drawn twice: where they aren't marked,
         * as the title draws it; where they are, with no depth writes. The
         * widescreen copies take each half's state from g_draw_rs, and its
         * uniforms as set. */
        Nv2aRenderState keep = g_draw_rs;
        Nv2aSeeDraw see;
        int how, held = 0;
        see.surf = regs->color_offset;
        see.frame = regs->frames;
        see.draw = regs->draws;
        see.pos = inl ? 0 : regs->attr[0].offset;
        see.verts = out_n;
        see.slot = slot;
        see.textured = (uint8_t)(regs->tex[0].enabled != 0);
        see.skinned = (uint8_t)(slot >= 0 && pcache[slot].uses_a0 && regs->xf_mode != NV2A_XF_MODE_FIXED);
        see.alpha_uniforms = (uint8_t)nv2a_gl_uses(slot, NV2A_U_ALPHAFUNC);
        how = nv2a_seethru_draw(&g_draw_rs, &see);
        PROF_T0();
        if (how == NV2A_SEE_SPLIT || how == NV2A_SEE_TWICE) regs->see_second++;
        if (how == NV2A_SEE_SPLIT) {
            gfx->uniform_i(NV2A_U_ALPHAFUNC, last_set->alpha_func | NV2A_PSH_ALPHA_OPAQUE);
            if (vc_vb && !vc_seq) gfx->draw_indexed(mode, out_n, vc_i32);
            else                  gfx->draw(mode, out_n);
            if (wide->copy) wide_fill_copies(mode, out_n, vc_vb && !vc_seq, vc_i32);
            if (wide->slab) wide_slab_right(mode, out_n, vc_vb && !vc_seq, vc_i32);
            g_draw_rs.depth_write = 0;
            gfx->state(&g_draw_rs);
            gfx->uniform_i(NV2A_U_ALPHAFUNC, last_set->alpha_func | NV2A_PSH_ALPHA_SEE);
        }
        if (how == NV2A_SEE_MASK) {
            nv2a_seethru_mask(&g_draw_rs);
            gfx->state(&g_draw_rs);
        }
        if (how == NV2A_SEE_TWICE) {
            nv2a_seethru_twice(&g_draw_rs, 0);
            gfx->state(&g_draw_rs);
            if (vc_vb && !vc_seq) gfx->draw_indexed(mode, out_n, vc_i32);
            else                  gfx->draw(mode, out_n);
            if (wide->copy) wide_fill_copies(mode, out_n, vc_vb && !vc_seq, vc_i32);
            if (wide->slab) wide_slab_right(mode, out_n, vc_vb && !vc_seq, vc_i32);
            g_draw_rs = keep;
            nv2a_seethru_twice(&g_draw_rs, 1);
            gfx->state(&g_draw_rs);
        }
        if (how == NV2A_SEE_SPLIT || how == NV2A_SEE_HOLD) held = nv2a_seethru_hold_begin();
        if (vc_vb && !vc_seq) gfx->draw_indexed(mode, out_n, vc_i32);
        else                  gfx->draw(mode, out_n);
        if (wide->copy) wide_fill_copies(mode, out_n, vc_vb && !vc_seq, vc_i32);
        if (wide->slab) wide_slab_right(mode, out_n, vc_vb && !vc_seq, vc_i32);
        if (held) nv2a_seethru_hold_end();
        if (how == NV2A_SEE_MASK) nv2a_seethru_mask_end();
        if (how == NV2A_SEE_SPLIT || how == NV2A_SEE_MASK || how == NV2A_SEE_TWICE) {
            if (how == NV2A_SEE_SPLIT) gfx->uniform_i(NV2A_U_ALPHAFUNC, last_set->alpha_func);
            g_draw_rs = keep;
            gfx->state(&g_draw_rs);
        }
        PROF_ADD(draw);
    }
}

static void do_draw_body(void)
{
    struct Nv2aRegs *regs = nv2a_regs_mut();
    Nv2aDraw d = { 0 };
    float framed;

    d.inl = (regs->inline_count != 0);
    d.stride_floats = NUM_ATTRS * 4;
    if (!nv2a_gl_is_ready() || !regs->prim) return;
    surface_sync();

    d.mode = nv2a_prim(regs->prim, &d.fan_expand);
    if (d.mode == NV2A_PRIM_POINTS) points_note(d.inl);
    /* Points included: this tested a GLenum against zero, and GL_POINTS is
     * zero, so point lists have never been drawn. Kept that way here so the
     * two backends agree; drawing them is a change to make on purpose. */
    if (!d.mode || d.mode == NV2A_PRIM_POINTS) return;

    if (!draw_indices(&d)) return;
    draw_sticky(&d);
    if (g_draw_probes_on) draw_probes_fetched(&d);
    if (draw_hud_hidden()) return;

    if (!regs->attr[0].size) { regs->skipped_no_pos++; return; }
    if (g_draw_probes_on && draw_left_out(d.n)) return;

    d.slot = program_for_current();
    if (d.slot < 0) return;
    if (g_draw_probes_on && draw_left_out_slot(d.slot)) return;

    d.out_n = draw_out_count(d.n, d.fan_expand);
    if (!d.out_n) return;
    draw_layout(&d);
    if (g_draw_probes_on) draw_probes_layout(&d);

    /* An open line of text's letters (prompts_line_open): their depth, for its
     * pictures. Its draws are its pieces' alone, the font's, by a vertex
     * program (the screen-space pass-through: draw_screen_space). */
    if (prompts_line_open() && d.n && regs->xf_mode != NV2A_XF_MODE_FIXED)
        prompts_line_depth(d.live, d.nlive, d.attr_at, d.slot);

    PROF_STEP(STEP_SETUP);
    if (!draw_gather(&d)) return;
    if (g_draw_probes_on) draw_probes_gathered(&d);

    draw_wide_squeeze(&d);
    framed = draw_wide_framed(d.slot);
    draw_wide_hud(&d, framed);
    draw_hud_size(&d);
    draw_wide_copy();

    draw_vertices(&d);
    PROF_STEP(STEP_VERTS);

    draw_program(d.slot);
    draw_viewport_default();
    draw_probes_viewport();
    draw_pos_fog_uniforms(d.slot);
    if (g_draw_probes_on) draw_tint(d.vbuf, d.out_n, d.slot, d.stride_floats, d.attr_at);
    draw_ff_uniforms(d.slot);
    draw_consts(d.slot);
    draw_viewport_uniforms();

    PROF_STEP(STEP_UNIF);
    d.over = up_over_draw();
    draw_textures(&d);
    draw_pixel_uniforms(d.slot);
    draw_state(&d);
    PROF_STEP(STEP_STATE);

    draw_counts(d.inl);
    if (!draw_probes_before(&d)) {
        PROF_STEP(STEP_PROBES);
        draw_issue(&d);
    }
    PROF_STEP(STEP_DRAW);
    if (g_draw_probes_on) draw_probes_drawn(&d);
    nv2a_profile()->n_draws++;
    regs->since_present++;
    /* The draw's GL errors: once a frame, in nv2a_present (see
     * gl_error_check). */
    if (gl_errors_per_draw()) gl_error_check(1, d.out_n);
    draw_probes_counted(&d);
    regs->draws++;
    if (g_draw_probes_on) draw_probes_numbered(&d);
    /* The title alternates viewports within a frame: a half-pixel offset for
     * its screen-space passes, a centred one for the scene. Counting the
     * centred ones is the cheapest "are we in 3D yet" signal there is, and it
     * is what the frame dumper triggers on -- guessing a flip number for a
     * phase that arrives minutes in wastes a whole run per guess. */
    if (regs->u.vp_off[0] > 100.0f) regs->draws_3d++;
    regs->tris += d.out_n / 3;
    if (g_draw_probes_on) draw_probes_last(&d);
    /* Which pipeline is drawing the picture.
     *
     * Displacing the programmable geometry made the city two and a half times
     * brighter, which only makes sense if the programmable path is drawing
     * more of the scene than the traffic and the interface. Counting settles
     * it: "the characters are programmable and the scenery is fixed-function"
     * is an assumption, and this is the first line that checks it. */
    if (regs->xf_mode == NV2A_XF_MODE_FIXED) { regs->tris_ff += d.out_n / 3;
                                           if (regs->ff_lighting) regs->tris_ff_lit += d.out_n / 3; }
    else                                 regs->tris_pm += d.out_n / 3;
}

const Nv2aRenderState *draw_render_state(void) { return &g_draw_rs; }
const float *draw_extent(void) { return g_wide_ext; }
