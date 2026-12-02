/* A draw: what do_draw does when the title closes a primitive, step by step
 * from its indices to the draw call, each step a function on the draw's
 * Nv2aDraw. Moved from nv2a_gl.c as it was. */

#include "nv2a_gl_units.h"

static uint32_t g_cur_prog;
static int      g_cur_slot = -1;

/* ---- the probes' gate --------------------------------------------------- */

/* Whether the draw calls its probes and debugging views that do nothing
 * unless a switch asks (draw_probes_arm). They are in another unit,
 * nv2a_draw_probes.c, so each is a call the compiler can't put inline; with
 * the gate shut the draw pays one predictable branch for each instead, as it
 * did when they were inline in it. The probe points that hold the lines every
 * run prints (draw_probes_viewport, _before, _counted and _textures) are
 * called either way. */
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
    const uint8_t *p;
    uint32_t i;

    out[0] = out[1] = out[2] = 0.0f; out[3] = 1.0f;
    if (!a->size || !a->stride) {
        memcpy(out, S.const_attr[a - S.attr], sizeof(float) * 4);
        return;
    }

    if (inl)
        p = (const uint8_t *)S.inline_buf + a->offset + index * a->stride;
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

Nv2aRenderState g_draw_rs;   /* the state this draw was given */
float g_wide_ext[4];  /* its x and y extent, for the draw log */

static void do_draw_body(void);

/* A draw, timed whole for the profile (it has a great many ways out), and
 * every DRAW_STEP_EVERY-th one step by step. */
void do_draw(void)
{
    if (PROF_ON()) {
        static unsigned nth;
        double t0 = prof_now(), t1;
        g_step_on = (nth++ % DRAW_STEP_EVERY) == 0;
        g_step_cur = STEP_SETUP;
        g_step_t = t0;
        do_draw_body();
        t1 = prof_now();
        nv2a_prof.whole_draw += t1 - t0;
        if (g_step_on) {
            nv2a_prof.step[g_step_cur] += t1 - g_step_t;
            nv2a_prof.n_step++;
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
    double far_end, range;
    int c;
    if (S.u.z_clip[1] > S.u.z_clip[0]) {
        far_end = S.u.z_clip[1];
        range = (double)S.u.z_clip[1] - S.u.z_clip[0];
    } else {
        range = S.u.vp_scale[2] != 0.0f ? S.u.vp_scale[2] : 1.0;
        far_end = (double)S.u.vp_off[2] + range;
    }
    for (c = 0; c < 4; c++)
        out[c] = (float)((far_end * S.u.ff_mat[3][c] - S.u.ff_mat[2][c]) / range);
}

/* The posMode a draw's program is given (draw_pos_fog_uniforms, "Which space the
 * program left its position in"): 0, or RECOMP_GL_POSMODE's, 9 asking for
 * one mode per pipeline. */
int draw_pos_mode(void)
{
    const int mode = sw_int(SW_RECOMP_GL_POSMODE);
    return mode == 9 ? (S.xf_mode == NV2A_XF_MODE_FIXED ? 0 : 1) : mode;
}

/* Whether the draw, through program cache slot `slot`, comes through D3D's
 * screen-space (XYZRHW) pass-through program: the title's 2D -- the HUD,
 * text, menus, and its copies of whole frames (nv2a_wide.h). */
int draw_screen_space(int slot)
{
    return S.xf_mode != NV2A_XF_MODE_FIXED
        && nv2a_gl_pcache[slot].inputs == NV2A_WIDE_SCREEN_SPACE_INPUTS;
}

/* Indices: an explicit list, a DRAW_ARRAYS range, or the implicit
 * 0..n-1 of an inline batch.
 *
 * 0 when there is nothing to draw. */
static int draw_indices(Nv2aDraw *d)
{
    const int inl = d->inl;
    uint32_t n, i;
    if (inl) {
        uint32_t vsize = 0;
        for (i = 0; i < NUM_ATTRS; i++) {
            const Attr *a = &S.attr[i];
            uint32_t bytes = !a->size ? 0
                           : (a->type == 0) ? 4
                           : (a->type == 2) ? 4 * a->size
                           : (a->type == 1 || a->type == 5) ? 2 * a->size
                           : (a->type == 6) ? 4 : a->size;
            if (!bytes) continue;
            bytes = (bytes + 3) & ~3u;
            S.attr[i].offset = vsize;
            vsize += bytes;
        }
        if (!vsize) return 0;
        for (i = 0; i < NUM_ATTRS; i++)
            if (S.attr[i].size) S.attr[i].stride = vsize;
        n = S.inline_count * 4 / vsize;
        if (n > MAX_INDICES) n = MAX_INDICES;
        for (i = 0; i < n; i++) S.idx[i] = i;
        S.idx_count = n;
    } else {
        /* Both kinds of batch arrive here now: NV097_ARRAY_ELEMENT appends
         * indices, and NV097_DRAW_ARRAYS appends the ranges it names. */
        n = S.idx_count;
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
    const uint32_t n = d->n;
    const int inl = d->inl;
    uint32_t i;
    {
        uint32_t last = S.idx[n - 1];
        for (i = 0; i < NUM_ATTRS; i++) {
            const Attr *a = &S.attr[i];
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
            fetch(a, last, S.const_attr[i], inl);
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
    if ((g_hud_flags & NV2A_WIDE_HUD_SIZED) && (g_hud_off || g_hud_held)) {
        static unsigned char told[256];
        if (!told[g_hud_piece & 0xFFu]) {
            told[g_hud_piece & 0xFFu] = 1;
            recomp_log("[HUD] piece %u: not drawn (HUD %s)\n", g_hud_piece,
                    g_hud_off ? "disabled" : "hidden for photo mode");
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
    const int inl = d->inl, slot = d->slot;
    VtxLive *live = d->live;
    int *attr_at = d->attr_at;
    int nlive = 0;
    uint32_t const_mask = 0, stride_floats, i;
    {
        uint32_t inputs = nv2a_gl_pcache[slot].inputs;
        for (i = 0; i < NUM_ATTRS; i++) {
            const Attr *a = &S.attr[i];
            attr_at[i] = -1;
            if (!(inputs & (1u << i))) continue;
            if (!a->size || !a->stride || (!inl && !a->offset)) {
                const_mask |= 1u << i;
                continue;
            }
            live[nlive].base = inl
                ? (const uint8_t *)S.inline_buf + a->offset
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
          && nv2a_wide_frame_sized(S.clip_w, S.clip_h);

    { double vbo0 = nv2a_prof.vbo;   /* vc_prepare's uploads count as vbo */
      PROF_T0();
    /* The pause map's (NV2A_WIDE_HUD_LINES) too, whose lines' positions are
     * made longer in place (below). */
    /* And the prompts' textures' (prompts_upright_draw), whose button faces it moves. */
    if (!inl && out_n >= VC_MIN_N && !wide2d && g_hud_side != NV2A_WIDE_HUD_LINES && vc_on()
     && !prompts_upright_wanted())
        vc_vb = vc_prepare(live, nlive, stride_floats, n, fan_expand, out_n,
                           &vc_i32, &vc_seq);
    if (!vc_vb) {
        if (nv2a_vc) g_vc_st.old_path++;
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
                src_i = S.idx[(k / 6) * 4 + q[k % 6]];
            } else if (fan_expand == 2) {
                static const uint32_t q[6] = { 0, 1, 3, 3, 2, 0 };
                src_i = S.idx[(k / 6) * 2 + q[k % 6]];
            } else {
                src_i = S.idx[k];
            }
            vtx_convert(live, nlive, src_i, &vbuf[k * stride_floats]);
        }
        /* A pack's button pictures on the menus' turned buttons, upright. */
        prompts_upright_draw(vbuf, out_n, stride_floats, attr_at, mode, slot);
    }
    if (PROF_ON()) nv2a_prof.verts += prof_now() - _t0 - (nv2a_prof.vbo - vbo0); }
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
    const float *vbuf = d->vbuf;
    const uint32_t out_n = d->out_n, stride_floats = d->stride_floats;
    const int slot = d->slot;
    const int *attr_at = d->attr_at;
    g_wide_squeeze = 0;
    memset(g_wide_ext, 0, sizeof g_wide_ext);
    if (nv2a_wide_scene() && draw_screen_space(slot) && attr_at[0] >= 0
        && nv2a_wide_frame_sized(S.clip_w, S.clip_h)) {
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
        nv2a_wide_extent_ndc(g_wide_ext, S.u.vp_off, S.u.vp_scale);
        /* Spanning (nearly) the whole width or the whole height: a backdrop,
         * a fade, a frame -- left to fill the 16:9 screen. Anything smaller
         * is an overlay and keeps its shape. */
        if (nv2a_wide_overlay(g_wide_ext)) g_wide_squeeze = 1;
        /* On a frame a plain menu draws in (the side fill, nv2a_wide.h), from
         * its mark on, or from the start of the frame after a filled one:
         * its full-screen art, textured and no copy of the frame, is fitted
         * into the 4:3 screen with the rest of the menu, keeping its shape;
         * the fill carries its edges out to the screen's at the flip. */
        if ((g_wide_fill || g_wide_fill_last || g_hud_side == NV2A_WIDE_HUD_BARS)
            && !g_wide_squeeze) {
            int st, textured = 0, copy = 0, tst = -1;
            for (st = 0; st < 4; st++) {
                if (!S.psh.tex_bound[st]) continue;
                textured = 1;
                if (tst < 0) tst = st;
                if (surface_find(S.tex[st].offset, 0, 0, 1) >= 0) copy = 1;
            }
            if (nv2a_wide_fill_fits(g_wide_ext, textured, copy)) g_wide_squeeze = 1;
            /* A part whose bars go across (NV2A_WIDE_HUD_BARS, the title's
             * own draws) is fitted the same way: its full-screen art
             * squeezed, keeping its shape; an untextured layer (a fade, a
             * flash) or a copy of the frame left full width. */
            /* The first few full-screen draws on filled frames, each kind
             * once, with what decided it: what each plain menu's frames
             * hold is known from the game's log, not the code. */
            if (g_wide_fill || g_wide_fill_last) { static unsigned told[8]; static int lines;
              unsigned kind = (unsigned)(g_wide_squeeze ? 1 : 0) | (copy ? 2u : textured ? 4u : 0u);
              if (lines < 12 && !(told[kind] & (1u << (g_wide_fill ? 1 : 0)))) {
                  told[kind] |= 1u << (g_wide_fill ? 1 : 0);
                  lines++;
                  recomp_log("[WIDE] piece %u: full-screen %s (x %.2f..%.2f, y %.2f..%.2f in "
                          "NDC, texture %ux%u, stencil %s) %s, %s\n", g_wide_fill_piece,
                          copy ? "copy of the frame" : textured ? "art" : "layer, untextured",
                          (double)g_wide_ext[0], (double)g_wide_ext[1], (double)g_wide_ext[2],
                          (double)g_wide_ext[3], tst >= 0 ? (unsigned)S.tex[tst].width : 0u,
                          tst >= 0 ? (unsigned)S.tex[tst].height : 0u, S.stencil_en ? "on" : "off",
                          g_wide_squeeze ? "fitted into the 4:3 screen for the side fill"
                                         : "left full width",
                          g_wide_fill ? "after the menu's mark"
                                      : "before the menu's mark, on the frame after a filled one");
              } }
        }
        /* RECOMP_WIDE_NOSQUEEZE=1 (test only): measure, never squeeze. */
        { const int nosq = sw_given(SW_RECOMP_WIDE_NOSQUEEZE);
          if (nosq) g_wide_squeeze = 0; }
    }
    /* A menu part drawn across the width (nv2a_wide.h, NV2A_WIDE_HUD_ACROSS):
     * its 2D is left unsqueezed, which stretches it across with the frame,
     * as its 3D is below. Text that runs the whole width (_WHOLE), a
     * ticker, is squeezed whatever its span: a long line spans more than an
     * overlay does, and would be stretched. */
    if (g_hud_side == NV2A_WIDE_HUD_ACROSS || g_hud_side == NV2A_WIDE_HUD_OVER) g_wide_squeeze = 0;
    if (g_hud_side == NV2A_WIDE_HUD_WHOLE && nv2a_wide_scene() && draw_screen_space(slot)
        && nv2a_wide_frame_sized(S.clip_w, S.clip_h))
        g_wide_squeeze = 1;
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
    g_wide_shift = 0.0f;
    if (nv2a_wide_scene() && !g_wide_squeeze && nv2a_wide_frame_sized(S.clip_w, S.clip_h)
        && !draw_screen_space(slot)
        && S.wclip_valid && S.wclip_type == 0) {
        uint32_t x0 =  S.wclip_h[0]        & 0xFFFu;
        uint32_t x1 = (S.wclip_h[0] >> 16) & 0xFFFu;
        uint32_t y0 =  S.wclip_v[0]        & 0xFFFu;
        uint32_t y1 = (S.wclip_v[0] >> 16) & 0xFFFu;
        g_wide_shift = nv2a_wide_shift(x0, x1, y0, y1, g_wide_s);
    }
    float framed = g_wide_shift;   /* the framed rule's move, before any other */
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
    if (g_wide_squeeze) {
        float centre = S.u.vp_off[0] - NV2A_D3D_NUDGE;
        g_wide_shift = nv2a_wide_overlay_shift(centre, S.u.vp_scale[0], g_wide_s);
        if (g_wide_shift != 0.0f) {
            /* Each viewport's first, up to eight of them. */
            static float told[8];
            static unsigned n_told;
            unsigned k = 0;
            while (k < n_told && told[k] != centre) k++;
            if (k == n_told && n_told < 8) {
                told[n_told++] = centre;
                recomp_log("[WIDE] 2D in a viewport centred at %.1f, %.1f wide: squeezed "
                        "about the frame's centre, moved %.1f title pixels\n",
                        (double)centre, 2.0 * (double)S.u.vp_scale[0], (double)g_wide_shift);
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
    float *vbuf = d->vbuf;
    const uint32_t out_n = d->out_n, stride_floats = d->stride_floats, vc_vb = d->vc_vb;
    const int slot = d->slot;
    const int *attr_at = d->attr_at;
    g_wide_hud = NV2A_WIDE_HUD_NONE;
    g_wide_across = 0.0f;
    g_wide_off = 0.0f;
    g_wide_whole = 0;
    g_wide_half = NV2A_WIDE_HUD_NONE;
    g_wide_bar = 0;
    g_wide_slab = 0;
    g_wide_lines = 0;
    g_wide_map = 0;
    if ((g_hud_side == NV2A_WIDE_HUD_ACROSS || g_hud_side == NV2A_WIDE_HUD_OVER)
        && nv2a_wide_scene() && nv2a_wide_frame_sized(S.clip_w, S.clip_h) && framed == 0.0f) {
        static unsigned char told[256];
        int screen = draw_screen_space(slot);
        int over = g_hud_side == NV2A_WIDE_HUD_OVER;
        if (!screen && !over && !(g_hud_flags & NV2A_WIDE_HUD_PLAIN) && nv2a_wide_slab(out_n, g_wide_s)) {
            /* The part's grid: not stretched, but drawn as a backdrop's two
             * copies are, the left one here and the right one after it
             * (wide_slab_right), each on its half of the screen. */
            static unsigned char slab_told[256];
            g_wide_slab = 1;
            g_wide_half = NV2A_WIDE_HUD_LEFT_HALF;
            g_wide_shift = nv2a_wide_half_shift(NV2A_WIDE_HUD_LEFT_HALF, g_wide_s, 0);
            if (!slab_told[g_hud_piece & 0xFFu]) {
                slab_told[g_hud_piece & 0xFFu] = 1;
                recomp_log("[WIDE] piece %u: its grid (%u vertices) drawn as the backdrop's "
                        "two copies, each moved %.1f title pixels out, not stretched\n",
                        g_hud_piece, out_n, (double)nv2a_wide_half_move(g_wide_s));
            }
        } else if (!screen) g_wide_across = nv2a_wide_across_stretch(g_wide_s) - 1.0f;
        /* A chain of sliding parts over the sides: about its anchor. */
        if (over && !screen) wide_chain_anchor();
        /* Over a filled frame's sides: they're filled draw by draw, under it. */
        if (over && g_wide_fill && !g_wide_moved) g_wide_over = 1;
        if (!g_wide_slab && !told[g_hud_piece & 0xFFu]) {
            told[g_hud_piece & 0xFFu] = 1;
            recomp_log("[WIDE] piece %u: drawn across the width%s, %s, %.3f times as wide\n",
                    g_hud_piece, !over ? "" : g_wide_fill ? ", over the filled sides"
                                                           : ", over the sides (no fill this frame)",
                    screen ? "2D unsqueezed" : "3D stretched",
                    (double)nv2a_wide_across_stretch(g_wide_s));
        }
    } else if (g_hud_side == NV2A_WIDE_HUD_LEFT_HALF || g_hud_side == NV2A_WIDE_HUD_RIGHT_HALF) {
        if (nv2a_wide_scene() && nv2a_wide_frame_sized(S.clip_w, S.clip_h) && framed == 0.0f) {
            static unsigned char told[2][256];
            int screen = draw_screen_space(slot);
            int right = g_hud_side == NV2A_WIDE_HUD_RIGHT_HALF;
            g_wide_half = g_hud_side;
            if (!screen || g_wide_squeeze)
                g_wide_shift = nv2a_wide_half_shift(g_hud_side, g_wide_s, g_wide_squeeze);
            if (!told[right][g_hud_piece & 0xFFu]) {
                told[right][g_hud_piece & 0xFFu] = 1;
                recomp_log("[WIDE] piece %u: a copy moved %.1f title pixels %s, %s, "
                        "shown on the screen's %s half\n", g_hud_piece, (double)fabsf(g_wide_shift),
                        right ? "right" : "left", !screen ? "3D" : g_wide_squeeze
                            ? "2D squeezed" : "2D unsqueezed, not moved", right ? "right" : "left");
            }
        }
    } else if (g_hud_side == NV2A_WIDE_HUD_WHOLE) {
        /* In the whole view, or in a viewport of its own that the game
         * side says is its window across the frame (NV2A_WIDE_HUD_OWN_VIEW,
         * the graffiti editor's ticker): the window stays where it is on
         * the frame, with the bar stretched under it. */
        if (g_wide_squeeze && (nv2a_wide_hud_whole_view(S.u.vp_scale[0])
                               || (g_hud_flags & NV2A_WIDE_HUD_OWN_VIEW))) {
            static unsigned char told[256];
            g_wide_whole = 1;
            if (!told[g_hud_piece & 0xFFu]) {
                told[g_hud_piece & 0xFFu] = 1;
                recomp_log("[WIDE] piece %u: text across the whole width, squeezed, "
                        "not clipped to 4:3\n", g_hud_piece);
            }
        }
    } else if (g_hud_side == NV2A_WIDE_HUD_LINES) {
        /* A menu's 3D map (the pause menus', the race preview's): drawn as
         * it is, widened with the scene, but shown only from the grey bar's
         * top down, in the light grid (the clip, below), and its yellow
         * lines made longer, as thin, to run past the screen's edges. */
        if (nv2a_wide_scene() && nv2a_wide_frame_sized(S.clip_w, S.clip_h) && framed == 0.0f) {
            static unsigned char map_told[256];
            g_wide_map = 1;
            if (!map_told[g_hud_piece & 0xFFu]) {
                map_told[g_hud_piece & 0xFFu] = 1;
                recomp_log("[WIDE] piece %u: a menu's map, shown from row %u down, in the "
                        "light grid\n", g_hud_piece, NV2A_WIDE_LINES_TOP);
            }
        }
        if (g_wide_map && !vc_vb && attr_at[0] >= 0 && out_n) {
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
                g_wide_lines = 1;
                for (k3 = 0; k3 < out_n; k3++) {
                    float *p3 = &vbuf[(size_t)k3 * stride_floats + (uint32_t)attr_at[0]];
                    for (c3 = 0; c3 < 3; c3++) p3[c3] = nv2a_wide_lines_coord(p3[c3], span);
                }
                if (lines_told < 2) {
                    lines_told++;
                    recomp_log("[WIDE] piece %u: the map's yellow lines (%u vertices, %.1f "
                            "long as they come in): %.0f times as long, shown from row %u down\n",
                            g_hud_piece, out_n, (double)span, (double)NV2A_WIDE_LINES_LONGER,
                            NV2A_WIDE_LINES_TOP);
                }
            }
        }
    } else if (g_hud_side == NV2A_WIDE_HUD_BARS) {
        if (nv2a_wide_scene() && nv2a_wide_frame_sized(S.clip_w, S.clip_h) && framed == 0.0f) {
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
                g_wide_bar = nv2a_wide_bar(out_n, bw, bh);
            }
            if (g_wide_bar) {
                g_wide_across = nv2a_wide_across_stretch(g_wide_s) - 1.0f;
                /* The first few bars, with their sizes. */
                if (bars_told < 6) {
                    bars_told++;
                    recomp_log("[WIDE] piece %u: a bar (%u vertices, %.3f wide, %.3f tall as "
                            "they come in), 3D stretched across, %.3f times as wide\n",
                            g_hud_piece, out_n, (double)bw, (double)bh,
                            (double)nv2a_wide_across_stretch(g_wide_s));
                }
            } else if (!told[screen][g_hud_piece & 0xFFu]) {
                told[screen][g_hud_piece & 0xFFu] = 1;
                recomp_log("[WIDE] piece %u: %s, not clipped to the 4:3 screen\n",
                        g_hud_piece, screen ? (g_wide_squeeze ? "2D squeezed" : "2D left full width")
                                            : "3D drawn as it is");
            }
        }
    } else if (g_hud_side != NV2A_WIDE_HUD_NONE && g_hud_side != NV2A_WIDE_HUD_MIDDLE
        && nv2a_wide_scene() && nv2a_wide_frame_sized(S.clip_w, S.clip_h) && framed == 0.0f) {
        int screen = draw_screen_space(slot);
        int own = screen && (g_hud_flags & NV2A_WIDE_HUD_OWN_VIEW)
               && fabsf(S.u.vp_scale[0]) > 1e-6f;
        if (own) g_wide_squeeze = 1;
        if (!screen || (g_wide_squeeze && (own || nv2a_wide_hud_whole_view(S.u.vp_scale[0])))) {
            float centre = own ? S.u.vp_off[0] - NV2A_D3D_NUDGE : 0.5f * (float)NV2A_SCALE_FRAME_W;
            g_wide_hud = g_hud_side;
            g_wide_shift = (g_hud_flags & NV2A_WIDE_HUD_ON_GRID)
                ? nv2a_wide_hud_grid_shift(g_hud_side, g_wide_s, g_wide_squeeze, centre)
                : nv2a_wide_hud_shift(g_hud_side, g_wide_s, g_wide_squeeze, centre);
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
    const float *vbuf = d->vbuf;
    const uint32_t out_n = d->out_n, stride_floats = d->stride_floats, vc_vb = d->vc_vb;
    const int slot = d->slot;
    const int *attr_at = d->attr_at;
    g_hud_size[0] = g_hud_size[1] = g_hud_size[2] = 0.0f;
    if ((g_hud_flags & NV2A_WIDE_HUD_SIZED) && g_hud_whole
        && nv2a_wide_frame_sized(S.clip_w, S.clip_h)) {
        int tenths = g_hud_tenths;
        float k = nv2a_hud_size(tenths);
        if (k != 1.0f) {
            static unsigned char told[256];
            int moved = g_wide_hud == NV2A_WIDE_HUD_LEFT || g_wide_hud == NV2A_WIDE_HUD_RIGHT;
            nv2a_hud_anchor(g_hud_side, (g_hud_flags & NV2A_WIDE_HUD_LOW) != 0,
                            moved ? g_wide_s : 1.0f, &g_hud_size[1], &g_hud_size[2]);
            g_hud_size[0] = k - 1.0f;
            if (told[g_hud_piece & 0xFFu] != (unsigned char)tenths
                && (!draw_screen_space(slot) || (!vc_vb && attr_at[0] >= 0))) {
                char ext[96] = ", 3D";
                told[g_hud_piece & 0xFFu] = (unsigned char)tenths;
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
                recomp_log("[HUD] piece %u: drawn at %.1fx about (%.3f, %.3f) in NDC%s%s\n",
                        g_hud_piece, (double)k, (double)g_hud_size[1],
                        (double)g_hud_size[2], moved ? ", at the wide screen's edge" : "", ext);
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
    g_wide_copy = 0;
    if (g_wide_fill && !g_wide_moved && g_hud_side == NV2A_WIDE_HUD_NONE && nv2a_wide_scene()
        && nv2a_wide_frame_sized(S.clip_w, S.clip_h) && g_cur_surf >= 0
        && nv2a_gl_surf[g_cur_surf].shape > NV2A_WIDE_4_3 && g_fbo_pw && g_fbo_ph) {
        int st, copy = 0;
        for (st = 0; st < 4; st++)
            if (S.psh.tex_bound[st] && surface_find(S.tex[st].offset, 0, 0, 1) >= 0) copy = 1;
        g_wide_copy = !copy;
    }
}

/* The vertices, where each attribute sits in them, and the value of
 * each one the program reads that has no array (see the device). */
static void draw_vertices(const Nv2aDraw *d)
{
    const float *vbuf = d->vbuf;
    const uint32_t out_n = d->out_n, stride_floats = d->stride_floats, const_mask = d->const_mask, vc_vb = d->vc_vb;
    const int *attr_at = d->attr_at;
    { PROF_T0();
      if (vc_vb) {
          G->vbuf_bind(vc_vb, stride_floats, attr_at, const_mask,
                       (const float (*)[4])S.const_attr);
      } else {
          G->vertices(vbuf, out_n, stride_floats, attr_at, const_mask,
                      (const float (*)[4])S.const_attr);
          nv2a_prof.vbo_bytes += (unsigned long)out_n * stride_floats * sizeof(float);
      }
      PROF_ADD(vbo); }
}

/* The draw's program, made current. */
static void draw_program(int slot)
{
    if (g_cur_slot != slot) {
        nv2a_prof.n_prog_switch++;
        G->prog_use(nv2a_gl_pcache[slot].prog);
        g_cur_prog = nv2a_gl_pcache[slot].prog;
        g_cur_slot = slot;
        /* Uniforms belong to the program object, so a switch invalidates
         * everything remembered about them. */
        S.consts_dirty = 1;
        nv2a_gl_last.tex_enable = -1;
        nv2a_gl_last.alpha_func = -1;
        nv2a_gl_last.vp_scale[0] = 1e30f;
        nv2a_gl_last.psh_ok = 0;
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
    if (S.u.vp_scale[0] == 0.0f && S.u.vp_scale[1] == 0.0f) {
        S.u.vp_scale[0] = (float)g_fbo_w * 0.5f;
        S.u.vp_scale[1] = (float)g_fbo_h * -0.5f;
        S.u.vp_scale[2] = 1.0f; S.u.vp_scale[3] = 1.0f;
        S.u.vp_off[0] = (float)g_fbo_w * 0.5f;
        S.u.vp_off[1] = (float)g_fbo_h * 0.5f;
        S.u.vp_off[2] = 0.0f; S.u.vp_off[3] = 0.0f;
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
    if (nv2a_gl_uses(slot, NV2A_U_POSMODE))
        G->uniform_i(NV2A_U_POSMODE, draw_pos_mode());
    /* Whether the fog register carries a real factor or a flat 1.0, and how
     * a fog distance becomes that factor. Uniforms belong to the program
     * object, so these go in per draw like the rest -- the last three only
     * with fog on, since with it off the shader never reads them. */
    if (nv2a_gl_uses(slot, NV2A_U_FOGENABLE))
        G->uniform_i(NV2A_U_FOGENABLE, S.fog_enable ? 1 : 0);
    if (S.fog_enable && nv2a_gl_uses(slot, NV2A_U_FOGMODE)) {
        /* NV097_SET_FOG_MODE, folded for the shader: 0 linear, 1 exp,
         * 2 exp2, plus 4 for the forms that take the absolute value. */
        int m;
        switch (S.fog_mode) {
        case 0x0800: m = 1; break;   /* EXP */
        case 0x0801: m = 2; break;   /* EXP2 */
        case 0x0802: m = 5; break;   /* EXP_ABS */
        case 0x0803: m = 6; break;   /* EXP2_ABS */
        case 0x0804: m = 4; break;   /* LINEAR_ABS */
        default:     m = 0; break;   /* LINEAR (0x2601) */
        }
        G->uniform_i(NV2A_U_FOGMODE, m);
    }
    if (S.fog_enable && nv2a_gl_uses(slot, NV2A_U_FOGPARAM))
        nv2a_gl_uni2f(NV2A_U_FOGPARAM, S.fog_params[0], S.fog_params[1]);
    if (S.fog_enable && nv2a_gl_uses(slot, NV2A_U_FOGPLANE))
        G->uniform_f(NV2A_U_FOGPLANE, S.fog_plane, 1);
}

/* The fixed-function transform, for the shaders that use it. Uploaded
 * whenever it changed or the program did, since uniforms belong to the
 * program object. */
static void draw_ff_uniforms(int slot)
{
    if (nv2a_gl_uses(slot, NV2A_U_ZCLIP))
        nv2a_gl_uni2f(NV2A_U_ZCLIP, S.u.z_clip[0], S.u.z_clip[1]);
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
        G->uniform_f(NV2A_U_FFMV, &S.ff_mv[0][0], 4);
    /* Its inverse: the lighting's normals, and the generated texture
     * coordinates' of an unlit batch. */
    if (nv2a_gl_uses(slot, NV2A_U_FFIMV))
        G->uniform_f(NV2A_U_FFIMV, &S.ff_imv[0][0], 4);
    if (nv2a_gl_uses(slot, NV2A_U_LTSCENEAMB)) {
        G->uniform_f(NV2A_U_LTSCENEAMB, S.scene_ambient, 1);
        G->uniform_f(NV2A_U_LTMATEM, S.material_emission, 1);
        nv2a_gl_uni1f(NV2A_U_LTMATALPHA, S.material_alpha);
        G->uniform_f(NV2A_U_LTAMB, &S.light_amb[0][0], 8);
        G->uniform_f(NV2A_U_LTDIF, &S.light_dif[0][0], 8);
        G->uniform_f(NV2A_U_LTSPC, &S.light_spc[0][0], 8);
        G->uniform_f(NV2A_U_LTDIR, &S.light_dir[0][0], 8);
        G->uniform_f(NV2A_U_LTHALF, &S.light_half[0][0], 8);
        G->uniform_f(NV2A_U_LTPOS, &S.light_pos[0][0], 8);
        G->uniform_f(NV2A_U_LTATT, &S.light_att[0][0], 8);
        G->uniform_f(NV2A_U_LTRANGE, S.light_range, 8);
        G->uniform_f(NV2A_U_LTSPOTDIR, &S.light_spot_dir[0][0], 8);
        { float eye[4]; memcpy(eye, S.eye_position, sizeof eye);
          if (eye[3] == 0.0f) eye[3] = 1.0f;
          G->uniform_f(NV2A_U_LTEYE, eye, 1); }
        /* The exponent: the title hands the hardware six coefficients of
         * its own approximation (NV097_SET_SPECULAR_PARAMS), which xemu
         * fits back to an exponent. Not reconstructed here yet -- every lit
         * batch this title draws has a black specular colour. */
        nv2a_gl_uni1f(NV2A_U_LTSPECPOW, 16.0f);
    }
    if (nv2a_gl_uses(slot, NV2A_U_FFMAT)) {
        G->uniform_f(NV2A_U_FFMAT, &S.u.ff_mat[0][0], 4);
        if (nv2a_gl_uses(slot, NV2A_U_FFREVZ)) {
            float rr[4];
            ff_revz_row(rr);
            G->uniform_f(NV2A_U_FFREVZ, rr, 1);
        }
        if (nv2a_gl_uses(slot, NV2A_U_FFVPOFF)) {
            float off[4];
            nv2a_vsh_ff_vpoff(S.vp_off_reg, off);
            G->uniform_f(NV2A_U_FFVPOFF, off, 1);
        }
        if (nv2a_gl_uses(slot, NV2A_U_FFTEXMAT))
            G->uniform_f(NV2A_U_FFTEXMAT, &S.u.ff_texmat[0][0], 16);
    }
}

/* The constant file, to the program: whole when the backend takes it
 * whole, else what changed since the program last had it. */
static void draw_consts(int slot)
{
    if (!G->uniform_f_part) {
        if (S.consts_dirty) {
            PROF_T0();
            G->uniform_f(NV2A_U_C, &S.u.c[0][0], NV2A_VSH_NUM_CONSTS);
            S.consts_dirty = 0;
            PROF_ADD(unif);
            nv2a_prof.n_const_upload++;
            nv2a_prof.unif_vec4 += NV2A_VSH_NUM_CONSTS;
        }
    } else if (nv2a_gl_uses(slot, NV2A_U_C)) {
        /* What changed since this program last had the constants (see
         * nv2a_gl_cstamp), in runs; a gap of a few unchanged ones inside a
         * run is sent along rather than split around. */
        uint32_t from = nv2a_gl_pcache[slot].csync;
        PROF_T0();
        if (from && nv2a_gl_clast >= from) {
            int i = 0, ok = 1;
            while (ok && i < NV2A_VSH_NUM_CONSTS) {
                int j, g;
                if (nv2a_gl_cstamp[i] < from) { i++; continue; }
                j = i + 1;
                for (;;) {
                    while (j < NV2A_VSH_NUM_CONSTS && nv2a_gl_cstamp[j] >= from) j++;
                    for (g = j; g < NV2A_VSH_NUM_CONSTS && g < j + 4 && nv2a_gl_cstamp[g] < from; g++) ;
                    if (g < NV2A_VSH_NUM_CONSTS && g < j + 4) { j = g; continue; }
                    break;
                }
                ok = G->uniform_f_part(NV2A_U_C, i, &S.u.c[i][0], j - i);
                nv2a_prof.n_const_upload++;
                nv2a_prof.unif_vec4 += (unsigned long)(j - i);
                i = j;
            }
            if (!ok) from = 0;
        }
        if (!from) {
            G->uniform_f(NV2A_U_C, &S.u.c[0][0], NV2A_VSH_NUM_CONSTS);
            nv2a_prof.n_const_upload++;
            nv2a_prof.unif_vec4 += NV2A_VSH_NUM_CONSTS;
        }
        /* Up to date now. A change since the clock last ticked moves it on,
         * so that the next change is told apart from what was just sent. */
        if (nv2a_gl_clast == nv2a_gl_cclock) {
            if (++nv2a_gl_cclock == 0xFFFFFFF0u) {
                /* Four billion uploads in: start the clock again, and every
                 * program from nothing. */
                int k;
                memset(nv2a_gl_cstamp, 0, sizeof nv2a_gl_cstamp);
                for (k = 0; k < PROG_CACHE; k++) nv2a_gl_pcache[k].csync = 0;
                nv2a_gl_cclock = 1; nv2a_gl_clast = 0;
            }
        }
        nv2a_gl_pcache[slot].csync = nv2a_gl_cclock;
        S.consts_dirty = 0;
        PROF_ADD(unif);
    }
}

/* The viewport and widescreen's and HUD scale's moves, to the program,
 * when one of them or the surface changed. */
static void draw_viewport_uniforms(void)
{
    /* Widescreen's 2D squeeze (see nv2a_widescreen): ndc.x is
     * (x - vpOff.x) / vpScale.x, so 1/s more scale is s the width (at 16:9,
     * 4/3 more scale and 3/4 the width). */
    float vp_scale_eff[4];
    memcpy(vp_scale_eff, S.u.vp_scale, sizeof vp_scale_eff);
    if (g_wide_squeeze) vp_scale_eff[0] *= 1.0f / g_wide_s;
    if (memcmp(nv2a_gl_last.vp_scale, vp_scale_eff, sizeof vp_scale_eff)
     || memcmp(nv2a_gl_last.vp_off, S.u.vp_off, sizeof S.u.vp_off)
     || nv2a_gl_last.wide_shift != g_wide_shift
     || nv2a_gl_last.wide_across != g_wide_across
     || nv2a_gl_last.wide_off != g_wide_off
     || memcmp(nv2a_gl_last.hud_size, g_hud_size, sizeof g_hud_size)
     || nv2a_gl_last.fbo_w != g_fbo_w || nv2a_gl_last.fbo_h != g_fbo_h) {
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
            recomp_log("  [GL] viewport scale (%.1f %.1f %.1f %.1f) "
                    "offset (%.1f %.1f %.1f %.1f)  xf_mode=%u\n",
                    S.u.vp_scale[0], S.u.vp_scale[1], S.u.vp_scale[2], S.u.vp_scale[3],
                    S.u.vp_off[0], S.u.vp_off[1], S.u.vp_off[2], S.u.vp_off[3],
                    S.xf_mode);
        }
        G->uniform_f(NV2A_U_VPSCALE, vp_scale_eff, 1);
        G->uniform_f(NV2A_U_VPOFF, S.u.vp_off, 1);
        nv2a_gl_uni2f(NV2A_U_VPSURFACE, (float)g_fbo_w, (float)g_fbo_h);
        {   /* Where the viewport is on the surface, for a vertex program's
             * screen-space oPos (nv2a_vsh_vprect). Unscaled by the widescreen
             * squeeze, which acts inside the viewport through vpScale. */
            float r[4];
            nv2a_vsh_vprect(S.u.vp_off, S.u.vp_scale,
                            (float)g_fbo_w, (float)g_fbo_h, r);
            G->uniform_f(NV2A_U_VPRECT, r, 1);
        }
        nv2a_gl_uni1f(NV2A_U_WIDESHIFT, g_wide_shift);
        nv2a_gl_uni1f(NV2A_U_WIDEACROSS, g_wide_across);
        nv2a_gl_uni1f(NV2A_U_WIDEOFF, g_wide_off);
        G->uniform_f(NV2A_U_HUDSIZE, g_hud_size, 1);
        memcpy(nv2a_gl_last.vp_scale, vp_scale_eff, sizeof vp_scale_eff);
        memcpy(nv2a_gl_last.vp_off, S.u.vp_off, sizeof S.u.vp_off);
        nv2a_gl_last.wide_shift = g_wide_shift;
        nv2a_gl_last.wide_across = g_wide_across;
        nv2a_gl_last.wide_off = g_wide_off;
        memcpy(nv2a_gl_last.hud_size, g_hud_size, sizeof g_hud_size);
        nv2a_gl_last.fbo_w = g_fbo_w; nv2a_gl_last.fbo_h = g_fbo_h;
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

            if (S.psh.tex_bound[st]) {
                tex = surface_texture_for(&S.tex[st], &sx, &sy, &sslot);
                if (tex && sslot >= 0 && up_log() > 0)
                    up_seen(nv2a_gl_surf[sslot].offset, nv2a_gl_surf[sslot].w, nv2a_gl_surf[sslot].h, 1, 0);
                if (!tex) {
                    sx = sy = 1.0f;
                    g_upload_bias_bg = (S.psh.tex_signed[st] & 0x10) != 0;
                    tex = upload_texture(&S.tex[st]);
                    g_upload_bias_bg = 0;
                    if (tex) {
                        up_note(g_tex_slot, draw_screen_space(slot), over,
                                S.psh.tex_mode[st], S.psh.tex_alpha_only[st],
                                (nv2a_gl_pcache[slot].tex_made >> st) & 1);
                        /* A graffiti copy made for this draw (upg_capture). */
                        if (g_tex_slot >= 0 && nv2a_gl_tcache[g_tex_slot].tex)
                            tex = nv2a_gl_tcache[g_tex_slot].tex;
                        /* Sampled as the draw asks, over a copy's levels
                         * where the entry holds one. */
                        bsmp = g_tex_smp;
                        bsmp.above = g_tex_slot >= 0 ? nv2a_gl_tcache[g_tex_slot].above : 0;
                        bound = &bsmp;
                        up_other_way(g_tex_slot);
                        if (g_tex_slot >= 0 && up_log() > 0
                         && (nv2a_gl_tcache[g_tex_slot].w > NV2A_UP_SIDE_MAX
                          || nv2a_gl_tcache[g_tex_slot].h > NV2A_UP_SIDE_MAX))
                            up_seen(nv2a_gl_tcache[g_tex_slot].offset, nv2a_gl_tcache[g_tex_slot].w,
                                    nv2a_gl_tcache[g_tex_slot].h, 0, nv2a_gl_tcache[g_tex_slot].upg);
                    }
                    if (tex && !fmt_is_swz(S.tex[st].color)
                            && !fmt_is_dxt(S.tex[st].color)) {
                        sx = 1.0f / (float)S.tex[st].width;
                        sy = 1.0f / (float)S.tex[st].height;
                    }
                }
            }
            G->texture(st, tex, bound);
            /* A surface sampled as a format with no alpha bits reads alpha 1
             * on the console, as decode_texel gives it from memory. Our
             * targets are RGBA8 and keep the alpha every draw wrote, which
             * the console's R5G6B5 surface has no bits for. The boost dash
             * samples its 512x512 copy as R5G6B5 and lays it over the frame
             * by that alpha, so the stray alpha let the frame under it show
             * through in hard-edged patches. */
            if (sslot >= 0 && tex && G->texture_opaque)
                G->texture_opaque(st, fmt_opaque(S.tex[st].color));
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
                G->uniform_i((NV2A_U_TEX0 + st), st);
            flip = (sslot >= 0 && G->rt_bottom_up);
            if (nv2a_gl_uses(slot, (NV2A_U_TEXSCALE0 + st)))
                nv2a_gl_uni2f((NV2A_U_TEXSCALE0 + st), sx, flip ? -sy : sy);
            if (nv2a_gl_uses(slot, (NV2A_U_TEXOFF0 + st)))
                nv2a_gl_uni2f((NV2A_U_TEXOFF0 + st), 0.0f, flip ? 1.0f : 0.0f);
            if (nv2a_gl_uses(slot, (NV2A_U_BUMPMAT0 + st)))
                G->uniform_f((NV2A_U_BUMPMAT0 + st), S.tex[st].bump_mat, 1);
            if (nv2a_gl_uses(slot, (NV2A_U_BUMPSCALE0 + st)))
                nv2a_gl_uni1f((NV2A_U_BUMPSCALE0 + st), S.tex[st].bump_scale);
            if (nv2a_gl_uses(slot, (NV2A_U_BUMPOFF0 + st)))
                nv2a_gl_uni1f((NV2A_U_BUMPOFF0 + st), S.tex[st].bump_off);
            srcslot[st] = sslot;
        }
        nv2a_gl_last.tex0 = 0;    /* unit 0 is no longer what the cache remembers */
        PROF_STEP(STEP_TEX);

        draw_probes_textures(srcslot);
    }
}

/* The fog's colour, the combiner's constants, the W-buffer's polygon
 * offset and the alpha test, to the program. */
static void draw_pixel_uniforms(int slot)
{
    if (nv2a_gl_uses(slot, NV2A_U_FOGCOLOR))
        nv2a_gl_uni4f(NV2A_U_FOGCOLOR,
                    (S.fog_color & 0xFF) / 255.0f,          /* R: low byte */
                    ((S.fog_color >> 8) & 0xFF) / 255.0f,
                    ((S.fog_color >> 16) & 0xFF) / 255.0f,  /* B */
                    ((S.fog_color >> 24) & 0xFF) / 255.0f);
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
        af = (S.alpha_test && !noalpha) ? (S.alpha_func - 0x0200 + 1) : 0;
        if (af != nv2a_gl_last.alpha_func || S.alpha_ref != nv2a_gl_last.alpha_ref) {
            G->uniform_i(NV2A_U_ALPHAFUNC, af);
            nv2a_gl_uni1f(NV2A_U_ALPHAREF, S.alpha_ref);
            nv2a_gl_last.alpha_func = af; nv2a_gl_last.alpha_ref = S.alpha_ref;
        }
    }
}

    /* The window clip. A rectangle that covers the surface is the same as
     * none and costs a state change per draw to say so, which is why the
     * test is here and not in a backend. */
static void draw_clip(Nv2aRenderState *rs)
{
    { /* In the title's pixels, the far edges exclusive. */
      uint32_t cx0 = 0, cy0 = 0, cx1 = g_fbo_w, cy1 = g_fbo_h;
      int clip = 0;
      if (S.wclip_valid && S.wclip_type == 0) {
          uint32_t x0 =  S.wclip_h[0]        & 0xFFFu;
          uint32_t x1 = (S.wclip_h[0] >> 16) & 0xFFFu;
          uint32_t y0 =  S.wclip_v[0]        & 0xFFFu;
          uint32_t y1 = (S.wclip_v[0] >> 16) & 0xFFFu;
          if (x1 > x0 && y1 > y0
           && (x0 > 0 || y0 > 0 || x1 + 1 < g_fbo_w || y1 + 1 < g_fbo_h)) {
              /* Inclusive corners: the far edges one further. */
              cx0 = x0; cy0 = y0; cx1 = x1 + 1; cy1 = y1 + 1;
              clip = 1;
              S.wclip_applied++;
          }
      }
      /* Widescreen: what moved toward the centre takes its rectangle
       * with it, and an overlay stays inside the 4:3 screen it was
       * drawn for -- the title parks some just past its edges, out of
       * sight on the console and in plain view once squeezed. */
      if (g_wide_hud != NV2A_WIDE_HUD_NONE) {
          /* A HUD piece's: squeezed, then moved with it to its edge,
           * where the screen's edge does what the 4:3 edge did. Its
           * first draw is logged, once a piece. */
          static unsigned char told[256];
          uint32_t was0 = cx0, was1 = cx1;
          nv2a_wide_hud_clip_x(g_fbo_w, g_wide_s, g_wide_hud, &cx0, &cx1);
          clip = 1;
          if (!told[g_hud_piece & 0xFFu]) {
              told[g_hud_piece & 0xFFu] = 1;
              recomp_log("[WIDE] HUD piece %u: drawn at the %s edge, %s, moved %.1f "
                      "title pixels; clip x %u..%u -> %u..%u\n", g_hud_piece,
                      g_wide_hud < 0 ? "left" : "right",
                      !g_wide_squeeze ? "3D" : (g_hud_flags & NV2A_WIDE_HUD_OWN_VIEW)
                          ? "2D squeezed in its own viewport" : "2D squeezed",
                      (double)fabsf(g_wide_shift), was0, was1, cx0, cx1);
          }
      } else if ((g_wide_squeeze || g_wide_shift != 0.0f) && !g_wide_whole
                 && g_wide_half == NV2A_WIDE_HUD_NONE) {
          nv2a_wide_clip_x(g_fbo_w, g_wide_s, &cx0, &cx1);
          clip = 1;
      }
      /* A HUD piece at HUD scale's size (do_draw, hudSize): its clip
       * sized with it, about the same point, so a strip that cuts off
       * what moves past its edges still does. */
      if (g_hud_size[0] != 0.0f) {
          nv2a_hud_clip(g_fbo_w, g_fbo_h, 1.0f + g_hud_size[0], g_hud_size[1],
                        g_hud_size[2], &cx0, &cy0, &cx1, &cy1);
          clip = 1;
      }
      /* A menu's 3D map, its yellow lines with it: from the grey bar's
       * top down, in the light grid, not over the dark grid above it. */
      if (g_wide_map) {
          if (cy0 < NV2A_WIDE_LINES_TOP) cy0 = NV2A_WIDE_LINES_TOP;
          if (cy1 < cy0) cy1 = cy0;
          clip = 1;
      }
      /* A copy of a menu's backdrop, moved out: its half of the screen,
       * to the screen's edge. A part's grid is drawn as both copies, the
       * right one after (wide_slab_right), with the right half's clip. */
      if (g_wide_half != NV2A_WIDE_HUD_NONE) {
          if (g_wide_slab) {
              uint32_t rx0 = cx0, rx1 = cx1;
              nv2a_wide_half_clip_x(g_fbo_w, g_wide_s, NV2A_WIDE_HUD_RIGHT_HALF, &rx0, &rx1);
              g_wide_slab_clip[0] = nv2a_gl_raster_x(rx0); g_wide_slab_clip[1] = nv2a_gl_raster_y(cy0);
              g_wide_slab_clip[2] = nv2a_gl_raster_x(rx1); g_wide_slab_clip[3] = nv2a_gl_raster_y(cy1);
          }
          nv2a_wide_half_clip_x(g_fbo_w, g_wide_s, g_wide_half, &cx0, &cx1);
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
      if (g_wide_copy) {
          uint32_t mx0, mx1, src;
          float k, off;
          if (clip) memcpy(g_wide_copy_clip, rs->scissor, sizeof g_wide_copy_clip);
          else {
              g_wide_copy_clip[0] = 0; g_wide_copy_clip[1] = 0;
              g_wide_copy_clip[2] = g_fbo_pw; g_wide_copy_clip[3] = g_fbo_ph;
          }
          if (nv2a_wide_fill_copy(g_fbo_pw, nv2a_wide_squeeze_of(nv2a_gl_surf[g_cur_surf].shape),
                                  NV2A_WIDE_HUD_NONE, &mx0, &mx1, &src, &k, &off)) {
              if (mx0 < g_wide_copy_clip[0]) mx0 = g_wide_copy_clip[0];
              if (mx1 > g_wide_copy_clip[2]) mx1 = g_wide_copy_clip[2];
              if (mx1 < mx0) mx1 = mx0;
              rs->scissor_enable = 1;
              rs->scissor[0] = mx0; rs->scissor[1] = g_wide_copy_clip[1];
              rs->scissor[2] = mx1; rs->scissor[3] = g_wide_copy_clip[3];
          } else {
              g_wide_copy = 0;
          }
      } }
}

/* Everything about this draw that is neither a shader nor a uniform,
 * handed over in the console's own terms. What OpenGL does with it is in
 * nv2a_gfx_gl.c. */
static void draw_state(const Nv2aDraw *d)
{
    const int slot = d->slot;
    const uint32_t out_n = d->out_n;
    {
        Nv2aRenderState rs;
        memset(&rs, 0, sizeof rs);
        rs.depth_test  = S.depth_test;
        rs.depth_write = S.depth_mask;
        rs.depth_func  = S.depth_func;

        if (g_draw_probes_on) draw_depth_views(&rs, slot, out_n);
        rs.blend_enable = S.blend_enable;
        rs.blend_src    = S.blend_src;
        rs.blend_dst    = S.blend_dst;
        rs.alpha_test   = S.alpha_test;
        rs.cull_enable  = S.cull_enable;
        rs.color_mask   = S.color_mask;
        rs.zclamp       = S.zminmax;
        rs.w_buffer     = S.psh.w_buffer;
        rs.cull_face    = S.cull_face;
        rs.front_face   = S.front_face;
        /* Stencil. */
        rs.stencil_test  = S.stencil_en ? 1 : 0;
        rs.stencil_func  = S.stencil_func;
        rs.stencil_ref   = S.stencil_ref;
        rs.stencil_rmask = S.stencil_fmask;
        rs.stencil_wmask = S.stencil_wmask;
        rs.stencil_op[0] = S.stencil_op[0];
        rs.stencil_op[1] = S.stencil_op[1];
        rs.stencil_op[2] = S.stencil_op[2];
        rs.poly_offset = S.poly_fill_en ? 1 : 0;
        poly_offset_gl(&rs.poly_factor, &rs.poly_units);
        draw_clip(&rs);
        g_draw_rs = rs;
        G->state(&rs);
    }
}

/* The draw counted, by kind, and on its surface. */
static void draw_counts(int inl)
{
    if (inl) S.draws_inline++; else S.draws_array++;
    S.draws_xf[S.xf_mode & 3]++;
    if (S.ff_skin_mode && S.xf_mode == NV2A_XF_MODE_FIXED)
        S.draws_skinned++;
    if (S.depth_test) S.draws_depth_on++;
    if (g_cur_surf >= 0) {
        if (S.depth_test || S.stencil_en) nv2a_gl_surf[g_cur_surf].dtest++;
        else nv2a_gl_surf[g_cur_surf].dother++;
    }
}

/* The draw, drawn: through the see-through fix, and widescreen's copies. */
static void draw_issue(const Nv2aDraw *d)
{
    const uint32_t out_n = d->out_n, vc_vb = d->vc_vb;
    const int mode = d->mode, slot = d->slot, inl = d->inl, vc_i32 = d->vc_i32, vc_seq = d->vc_seq;
    if (!g_surf_lost) {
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
        see.surf = S.color_offset;
        see.frame = S.frames;
        see.draw = S.draws;
        see.pos = inl ? 0 : S.attr[0].offset;
        see.verts = out_n;
        see.slot = slot;
        see.textured = (uint8_t)(S.tex[0].enabled != 0);
        see.skinned = (uint8_t)(slot >= 0 && nv2a_gl_pcache[slot].uses_a0 && S.xf_mode != NV2A_XF_MODE_FIXED);
        see.alpha_uniforms = (uint8_t)nv2a_gl_uses(slot, NV2A_U_ALPHAFUNC);
        how = nv2a_seethru_draw(&g_draw_rs, &see);
        PROF_T0();
        if (how == NV2A_SEE_SPLIT || how == NV2A_SEE_TWICE) S.see_second++;
        if (how == NV2A_SEE_SPLIT) {
            G->uniform_i(NV2A_U_ALPHAFUNC, nv2a_gl_last.alpha_func | NV2A_PSH_ALPHA_OPAQUE);
            if (vc_vb && !vc_seq) G->draw_indexed(mode, out_n, vc_i32);
            else                  G->draw(mode, out_n);
            if (g_wide_copy) wide_fill_copies(mode, out_n, vc_vb && !vc_seq, vc_i32);
            if (g_wide_slab) wide_slab_right(mode, out_n, vc_vb && !vc_seq, vc_i32);
            g_draw_rs.depth_write = 0;
            G->state(&g_draw_rs);
            G->uniform_i(NV2A_U_ALPHAFUNC, nv2a_gl_last.alpha_func | NV2A_PSH_ALPHA_SEE);
        }
        if (how == NV2A_SEE_MASK) {
            nv2a_seethru_mask(&g_draw_rs);
            G->state(&g_draw_rs);
        }
        if (how == NV2A_SEE_TWICE) {
            nv2a_seethru_twice(&g_draw_rs, 0);
            G->state(&g_draw_rs);
            if (vc_vb && !vc_seq) G->draw_indexed(mode, out_n, vc_i32);
            else                  G->draw(mode, out_n);
            if (g_wide_copy) wide_fill_copies(mode, out_n, vc_vb && !vc_seq, vc_i32);
            if (g_wide_slab) wide_slab_right(mode, out_n, vc_vb && !vc_seq, vc_i32);
            g_draw_rs = keep;
            nv2a_seethru_twice(&g_draw_rs, 1);
            G->state(&g_draw_rs);
        }
        if (how == NV2A_SEE_SPLIT || how == NV2A_SEE_HOLD) held = nv2a_seethru_hold_begin();
        if (vc_vb && !vc_seq) G->draw_indexed(mode, out_n, vc_i32);
        else                  G->draw(mode, out_n);
        if (g_wide_copy) wide_fill_copies(mode, out_n, vc_vb && !vc_seq, vc_i32);
        if (g_wide_slab) wide_slab_right(mode, out_n, vc_vb && !vc_seq, vc_i32);
        if (held) nv2a_seethru_hold_end();
        if (how == NV2A_SEE_MASK) nv2a_seethru_mask_end();
        if (how == NV2A_SEE_SPLIT || how == NV2A_SEE_MASK || how == NV2A_SEE_TWICE) {
            if (how == NV2A_SEE_SPLIT) G->uniform_i(NV2A_U_ALPHAFUNC, nv2a_gl_last.alpha_func);
            g_draw_rs = keep;
            G->state(&g_draw_rs);
        }
        PROF_ADD(draw);
    }
}

static void do_draw_body(void)
{
    Nv2aDraw d = { 0 };
    float framed;

    d.inl = (S.inline_count != 0);
    d.stride_floats = NUM_ATTRS * 4;
    if (!nv2a_gl_ready || !S.prim) return;
    surface_sync();

    d.mode = nv2a_prim(S.prim, &d.fan_expand);
    if (d.mode == NV2A_PRIM_POINTS) points_note(d.inl);
    /* Points included: this tested a GLenum against zero, and GL_POINTS is
     * zero, so point lists have never been drawn. Kept that way here so the
     * two backends agree; drawing them is a change to make on purpose. */
    if (!d.mode || d.mode == NV2A_PRIM_POINTS) return;

    if (!draw_indices(&d)) return;
    draw_sticky(&d);
    if (g_draw_probes_on) draw_probes_fetched(&d);
    if (draw_hud_hidden()) return;

    if (!S.attr[0].size) { S.skipped_no_pos++; return; }
    if (g_draw_probes_on && draw_left_out(d.n)) return;

    d.slot = program_for_current();
    if (d.slot < 0) return;
    if (g_draw_probes_on && draw_left_out_slot(d.slot)) return;

    d.out_n = draw_out_count(d.n, d.fan_expand);
    if (!d.out_n) return;
    draw_layout(&d);
    if (g_draw_probes_on) draw_probes_layout(&d);

    /* An open line of text's letters (g_prompt_line): their depth, for its
     * pictures. Its draws are its pieces' alone, the font's, by a vertex
     * program (the screen-space pass-through: draw_screen_space). */
    if (g_prompt_line.open && d.n && S.xf_mode != NV2A_XF_MODE_FIXED)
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
    nv2a_prof.n_draws++;
    S.since_present++;
    /* The draw's GL errors: once a frame, in nv2a_present (see
     * gl_error_check). */
    if (gl_errors_per_draw()) gl_error_check(1, d.out_n);
    draw_probes_counted(&d);
    S.draws++;
    if (g_draw_probes_on) draw_probes_numbered(&d);
    /* The title alternates viewports within a frame: a half-pixel offset for
     * its screen-space passes, a centred one for the scene. Counting the
     * centred ones is the cheapest "are we in 3D yet" signal there is, and it
     * is what the frame dumper triggers on -- guessing a flip number for a
     * phase that arrives minutes in wastes a whole run per guess. */
    if (S.u.vp_off[0] > 100.0f) S.draws_3d++;
    S.tris += d.out_n / 3;
    if (g_draw_probes_on) draw_probes_last(&d);
    /* Which pipeline is drawing the picture.
     *
     * Displacing the programmable geometry made the city two and a half times
     * brighter, which only makes sense if the programmable path is drawing
     * more of the scene than the traffic and the interface. Counting settles
     * it: "the characters are programmable and the scenery is fixed-function"
     * is an assumption, and this is the first line that checks it. */
    if (S.xf_mode == NV2A_XF_MODE_FIXED) { S.tris_ff += d.out_n / 3;
                                           if (S.ff_lighting) S.tris_ff_lit += d.out_n / 3; }
    else                                 S.tris_pm += d.out_n / 3;
}
