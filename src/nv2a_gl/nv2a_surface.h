/*
 * The surfaces (nv2a_surface.c): the cache of the title's render targets.
 * Its entry, so far; what the unit's functions take is in nv2a_gl_units.h.
 *
 * Plain C, with nothing of GL's or SDL's, so a test can read the cache
 * (tests/flip_load).
 */
#ifndef NV2A_SURFACE_H
#define NV2A_SURFACE_H

#include <stdint.h>

/* One framebuffer per surface the title renders into.
 *
 * A single shared framebuffer is enough right up to the moment a title
 * double-buffers, and then it is silently wrong: the game draws a frame into
 * one surface, switches to the other, clears it, and the shared framebuffer
 * loses the frame that was about to be shown. Everything still runs, the draw
 * counters still climb, and the picture is black. Keying the framebuffer on
 * the surface's address costs a few megabytes and makes the two independent,
 * which is also what render-to-texture will need. */
/*
 * Sixteen, evicted least-recently-used. It was eight, evicting slot 0 --
 * and slot 0 is the first surface a title draws into, which for JSRF is the
 * off-screen frame everything is built in. The boost dash's blur uses three
 * more targets, the eager binding below added four phantom ones, the ninth
 * evicted slot 0 and the next bind of the real frame evicted it straight
 * back: every frame of the effect started from an empty picture.
 */
#define SURF_CACHE 16
struct Nv2aSurf {
    uint32_t offset, w, h;
    uint32_t pw, ph;      /* its raster's size, in the device's pixels */
    float    shape;       /* what it is shown at, width over height: 0 for pw:ph */
    uint32_t rt;          /* the device's render target */
    int      used;
    uint32_t last_use;    /* bind order, for eviction */
    uint32_t last_draw;   /* S.draws when last drawn or cleared into */
    uint32_t fmt;         /* SET_SURFACE_FORMAT when it was last bound */
    uint32_t serial;      /* allocation holding its memory when last bound */
    /* Draws into it since it was made: with the depth or stencil test on,
     * and with neither, for the report. A target that never takes one of
     * the first has no use for depth samples. */
    uint32_t dtest, dother;
};

#endif
