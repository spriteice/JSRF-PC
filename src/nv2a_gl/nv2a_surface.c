/* The surfaces: the cache of the title's render targets, and which one a draw
 * binds. Moved from nv2a_gl.c as it was. */

#include "nv2a_gl_units.h"

static uint32_t g_surf_clock;

static uint32_t g_readback_bytes;

/* Which contiguous allocation holds guest address va now (0: none, or not
 * in the window). */
uint32_t contig_serial(uint32_t va)
{
    return va - XBOX_CONTIG_BASE < XBOX_CONTIG_SIZE ? xbox_ContiguousBlockSerial(va) : 0;
}

/* The same for a surface offset. Surfaces are physical offsets; the window
 * maps physical P at XBOX_CONTIG_BASE + P. */
static uint32_t surf_serial(uint32_t offset)
{
    return contig_serial(XBOX_CONTIG_BASE + (offset & 0x0FFFFFFFu));
}

/* Make the framebuffer for `offset` current, creating it if this is the first
 * time the title has drawn there. */
void surface_bind(uint32_t offset, uint32_t w, uint32_t h)
{
    int i, slot = -1;
    uint32_t pw, ph;
    float shape;

    if (!w || !h || w > 4096 || h > 4096) return;
    /* The raster: the surface at the resolution's lines over 480 times its
     * size, and the frame of a widened scene as wide as its shape at that
     * height (nv2a_wide_raster). */
    nv2a_wide_raster(w, h, gl_lines(), nv2a_wide_scene() ? nv2a_wide_aspect() : 0.0f,
                     &pw, &ph, &shape);

    for (i = 0; i < SURF_CACHE; i++) {
        if (nv2a_gl_surf[i].used && nv2a_gl_surf[i].offset == offset
         && nv2a_gl_surf[i].w == w && nv2a_gl_surf[i].h == h) { slot = i; break; }
        if (!nv2a_gl_surf[i].used && slot < 0) slot = i;
    }
    if (slot < 0) {
        /* Full: evict the least recently bound, never the current one. */
        uint32_t oldest = 0xFFFFFFFFu;
        for (i = 0; i < SURF_CACHE; i++)
            if (i != g_cur_surf && nv2a_gl_surf[i].last_use < oldest) {
                oldest = nv2a_gl_surf[i].last_use; slot = i;
            }
        if (slot < 0) slot = 0;
        recomp_log("  [GL] surface cache full: %08X %ux%u evicted for %08X %ux%u\n",
                nv2a_gl_surf[slot].offset, nv2a_gl_surf[slot].w, nv2a_gl_surf[slot].h, offset, w, h);
    }
    nv2a_gl_surf[slot].last_use = ++g_surf_clock;
    nv2a_gl_surf[slot].serial = surf_serial(offset);

    /* Made again when the raster it wants has changed too: the frame, when
     * widescreen or its shape changes, or the scene goes from 4:3 to
     * widened. What it held is lost; the title draws it again. (A new
     * resolution resizes every target at the flip instead, with what it
     * holds: res_take.) */
    if (!nv2a_gl_surf[slot].used || nv2a_gl_surf[slot].offset != offset
     || nv2a_gl_surf[slot].w != w || nv2a_gl_surf[slot].h != h
     || nv2a_gl_surf[slot].pw != pw || nv2a_gl_surf[slot].ph != ph) {
        /* A colour buffer and a depth/stencil one -- with a stencil: the
         * title keeps its shadow counts there -- at the raster's size. */
        uint32_t rt;
        if (nv2a_gl_surf[slot].rt) {
            G->target_free(nv2a_gl_surf[slot].rt);
            nv2a_gl_surf[slot].rt = 0;
            nv2a_gl_surf[slot].used = 0;
            if (g_cur_surf == slot) { g_cur_surf = -1; nv2a_gl_cur_rt = 0; }
        }
        rt = G->target_new(pw, ph);
        if (!rt) {
            recomp_log("  [GL] no render target at %ux%u\n", w, h);
            g_surf_lost = 1;
            return;
        }
        nv2a_gl_surf[slot].rt = rt;
        nv2a_gl_surf[slot].used = 1;
        nv2a_gl_surf[slot].offset = offset;
        nv2a_gl_surf[slot].w = w; nv2a_gl_surf[slot].h = h;
        nv2a_gl_surf[slot].shape = shape;
        nv2a_gl_surf[slot].pw = pw; nv2a_gl_surf[slot].ph = ph;
        nv2a_gl_surf[slot].dtest = nv2a_gl_surf[slot].dother = 0;
        if (shape > 0.0f)
            recomp_log("  [GL] surface %08X: new %ux%u render target, a %ux%u raster "
                    "for %.3f:1\n", offset, w, h, pw, ph, (double)shape);
        else
            recomp_log("  [GL] surface %08X: new %ux%u render target\n",
                    offset, w, h);
    }

    if (g_cur_surf != slot) {
        G->target_bind(nv2a_gl_surf[slot].rt);
        g_cur_surf = slot;
    }
    nv2a_gl_cur_rt = nv2a_gl_surf[slot].rt;
    g_surf_lost = 0;
    g_fbo_w = w; g_fbo_h = h;
    g_fbo_pw = nv2a_gl_surf[slot].pw; g_fbo_ph = nv2a_gl_surf[slot].ph;

    if (g_readback_bytes < w * h * 4) {
        free(nv2a_gl_readback);
        g_readback_bytes = w * h * 4;
        nv2a_gl_readback = (uint8_t *)malloc(g_readback_bytes);
    }
}

/* Is this address one of the surfaces we render into? A title that samples a
 * surface it has just drawn is doing render-to-texture, and the answer has to
 * be the live framebuffer rather than whatever stale bytes sit at that
 * address in guest memory. */
/* Which cached surface a texture at `offset` is, or -1. With several at one
 * address, the one whose size matches the texture's, else the one drawn into
 * most recently -- that is the one whose pixels the memory holds. The current
 * surface counts only when `allow_cur` is set: sampling it while drawing into
 * it needs a copy (see surface_texture_for). */
int surface_find(uint32_t offset, uint32_t w, uint32_t h, int allow_cur)
{
    int i, best = -1;
    for (i = 0; i < SURF_CACHE; i++) {
        if (!nv2a_gl_surf[i].used || nv2a_gl_surf[i].offset != offset) continue;
        if (i == g_cur_surf && !allow_cur) continue;
        /* The title freed this target and the memory holds something else
         * now (contiguous memory is reused since the allocator frees): what
         * is there is a texture, not the picture drawn into it last stage. */
        if (nv2a_gl_surf[i].serial != surf_serial(offset)) continue;
        if (w && h && nv2a_gl_surf[i].w == w && nv2a_gl_surf[i].h == h) return i;
        if (best < 0 || nv2a_gl_surf[i].last_draw > nv2a_gl_surf[best].last_draw) best = i;
    }
    return best;
}

uint32_t surface_texture(uint32_t offset, uint32_t w, uint32_t h)
{
    int i = surface_find(offset, w, h, 0);
    return i >= 0 ? G->target_texture(nv2a_gl_surf[i].rt) : 0;
}

/* Build one packed vertex array from the batch's indices and draw it.
 *
 * De-indexing rather than uploading an index buffer: batches are small, the
 * NV2A's index list is already expanded in the pushbuffer, and a flat array
 * sidesteps having to reproduce the hardware's per-attribute strides on the
 * GL side. It costs a little bandwidth and removes a whole class of bug. */
/*
 * Bind the surface the title has set up, at the moment it is used.
 *
 * It used to be bound as each surface method arrived. D3D's SetRenderTarget
 * sends the colour offset first and the clip after it, so every switch passed
 * through a surface that does not exist -- the new offset at the old size --
 * and each of those got a framebuffer of its own. JSRF's boost dash switches
 * between a 640x480 frame, a 512x512 copy and a 128x128 one, which made four
 * phantoms (003E8000 640x480, 00084000 512x512, 00568000 640x480, 00084000
 * 128x128): they filled the cache, evicted the real frame, and a texture
 * lookup by address could land on one of them. A draw or a clear is the
 * only point where offset and size are known to belong together.
 */
void surface_sync(void)
{
    if (!nv2a_gl_ready) return;
    if (S.surf_dirty) {
        S.surf_dirty = 0;
        surface_bind(S.color_offset, S.clip_w, S.clip_h);
        if (g_pass_trace_until && S.frames < g_pass_trace_until)
            recomp_log("[PASS] f%u d%u bind surface %08X %ux%u pitch %u fmt %02X zeta %08X\n",
                    S.frames, S.draws, S.color_offset, S.clip_w, S.clip_h,
                    S.surf_pitch, S.surf_format & 0xFF, S.zeta_offset);
    }
    if (g_cur_surf >= 0) {
        nv2a_gl_surf[g_cur_surf].last_draw = S.draws + 1;
        nv2a_gl_surf[g_cur_surf].fmt = S.surf_format & 0xFFFFu;
    }
}
