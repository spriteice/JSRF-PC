/* The surfaces: the cache of the title's render targets, and which one a draw
 * binds. Moved from nv2a_gl.c as it was. */

#include "nv2a_surface.h"
#include "nv2a_backend.h"
#include "nv2a_diag.h"
#include "nv2a_gl_internal.h"
#include "nv2a_gl_platform.h"
#include "nv2a_regs.h"
#include "nv2a_wide.h"
#include "nv2a_widescreen.h"

static struct Nv2aSurfaces s_surfaces = { .current = -1 };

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
    const Nv2aGfx *gfx = nv2a_gl_device();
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
        if (s_surfaces.slots[i].used && s_surfaces.slots[i].offset == offset
         && s_surfaces.slots[i].w == w && s_surfaces.slots[i].h == h) { slot = i; break; }
        if (!s_surfaces.slots[i].used && slot < 0) slot = i;
    }
    if (slot < 0) {
        /* Full: evict the least recently bound, never the current one. */
        uint32_t oldest = 0xFFFFFFFFu;
        for (i = 0; i < SURF_CACHE; i++)
            if (i != s_surfaces.current && s_surfaces.slots[i].last_use < oldest) {
                oldest = s_surfaces.slots[i].last_use; slot = i;
            }
        if (slot < 0) slot = 0;
        recomp_log_i(RL_INFO, GL, " surface cache full: %08X %ux%u evicted for %08X %ux%u\n",
                s_surfaces.slots[slot].offset, s_surfaces.slots[slot].w, s_surfaces.slots[slot].h, offset, w, h);
    }
    s_surfaces.slots[slot].last_use = ++g_surf_clock;
    s_surfaces.slots[slot].serial = surf_serial(offset);

    /* Made again when the raster it wants has changed too: the frame, when
     * widescreen or its shape changes, or the scene goes from 4:3 to
     * widened. What it held is lost; the title draws it again. (A new
     * resolution resizes every target at the flip instead, with what it
     * holds: res_take.) */
    if (!s_surfaces.slots[slot].used || s_surfaces.slots[slot].offset != offset
     || s_surfaces.slots[slot].w != w || s_surfaces.slots[slot].h != h
     || s_surfaces.slots[slot].pw != pw || s_surfaces.slots[slot].ph != ph) {
        /* A colour buffer and a depth/stencil one -- with a stencil: the
         * title keeps its shadow counts there -- at the raster's size. */
        uint32_t rt;
        if (s_surfaces.slots[slot].rt) {
            gfx->target_free(s_surfaces.slots[slot].rt);
            s_surfaces.slots[slot].rt = 0;
            s_surfaces.slots[slot].used = 0;
            if (s_surfaces.current == slot) { s_surfaces.current = -1; s_surfaces.rt = 0; }
        }
        rt = gfx->target_new(pw, ph);
        if (!rt) {
            recomp_log_i(RL_INFO, GL, " no render target at %ux%u\n", w, h);
            s_surfaces.lost = 1;
            return;
        }
        s_surfaces.slots[slot].rt = rt;
        s_surfaces.slots[slot].used = 1;
        s_surfaces.slots[slot].offset = offset;
        s_surfaces.slots[slot].w = w; s_surfaces.slots[slot].h = h;
        s_surfaces.slots[slot].shape = shape;
        s_surfaces.slots[slot].pw = pw; s_surfaces.slots[slot].ph = ph;
        s_surfaces.slots[slot].dtest = s_surfaces.slots[slot].dother = 0;
        if (shape > 0.0f)
            recomp_log_i(RL_INFO, GL, " surface %08X: new %ux%u render target, a %ux%u raster "
                    "for %.3f:1\n", offset, w, h, pw, ph, (double)shape);
        else
            recomp_log_i(RL_INFO, GL, " surface %08X: new %ux%u render target\n",
                    offset, w, h);
    }

    if (s_surfaces.current != slot) {
        gfx->target_bind(s_surfaces.slots[slot].rt);
        s_surfaces.current = slot;
    }
    s_surfaces.rt = s_surfaces.slots[slot].rt;
    s_surfaces.lost = 0;
    s_surfaces.fbo_w = w; s_surfaces.fbo_h = h;
    s_surfaces.fbo_pw = s_surfaces.slots[slot].pw; s_surfaces.fbo_ph = s_surfaces.slots[slot].ph;

    if (g_readback_bytes < w * h * 4) {
        free(s_surfaces.readback);
        g_readback_bytes = w * h * 4;
        s_surfaces.readback = (uint8_t *)malloc(g_readback_bytes);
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
        if (!s_surfaces.slots[i].used || s_surfaces.slots[i].offset != offset) continue;
        if (i == s_surfaces.current && !allow_cur) continue;
        /* The title freed this target and the memory holds something else
         * now (contiguous memory is reused since the allocator frees): what
         * is there is a texture, not the picture drawn into it last stage. */
        if (s_surfaces.slots[i].serial != surf_serial(offset)) continue;
        if (w && h && s_surfaces.slots[i].w == w && s_surfaces.slots[i].h == h) return i;
        if (best < 0 || s_surfaces.slots[i].last_draw > s_surfaces.slots[best].last_draw) best = i;
    }
    return best;
}

uint32_t surface_texture(uint32_t offset, uint32_t w, uint32_t h)
{
    const Nv2aGfx *gfx = nv2a_gl_device();
    int i = surface_find(offset, w, h, 0);
    return i >= 0 ? gfx->target_texture(s_surfaces.slots[i].rt) : 0;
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
    struct Nv2aRegs *regs = nv2a_regs_mut();
    const struct Nv2aDrawDiagnostics *diag = nv2a_draw_diagnostics();
    if (!nv2a_gl_is_ready()) return;
    if (regs->surf_dirty) {
        regs->surf_dirty = 0;
        surface_bind(regs->color_offset, regs->clip_w, regs->clip_h);
        if (diag->pass_trace_until && regs->frames < diag->pass_trace_until)
            recomp_log(RL_INFO, PASS, " f%u d%u bind surface %08X %ux%u pitch %u fmt %02X zeta %08X\n",
                    regs->frames, regs->draws, regs->color_offset, regs->clip_w, regs->clip_h,
                    regs->surf_pitch, regs->surf_format & 0xFF, regs->zeta_offset);
    }
    if (s_surfaces.current >= 0) {
        s_surfaces.slots[s_surfaces.current].last_draw = regs->draws + 1;
        s_surfaces.slots[s_surfaces.current].fmt = regs->surf_format & 0xFFFFu;
    }
}

struct Nv2aSurfaces *nv2a_surfaces(void) { return &s_surfaces; }
