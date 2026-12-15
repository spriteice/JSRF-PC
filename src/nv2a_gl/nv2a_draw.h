#ifndef NV2A_DRAW_H
#define NV2A_DRAW_H

#include "nv2a_backend.h"
#include "nv2a_vc.h"
#include "nv2a_regs.h"

/* One draw, as do_draw_body makes it: what its steps decide, each for the
 * steps after it (draw_indices to draw_issue). */
typedef struct Nv2aDraw {
    int      mode;             /* the primitive (nv2a_prim): never points */
    uint32_t fan_expand;       /* 1 a quad list, 2 a quad strip, drawn as triangles */
    int      inl;              /* the vertices came inline, not from arrays */
    uint32_t n;                /* indices: the vertices the game sent */
    uint32_t out_n;            /* the vertices drawn, quads as triangles */
    int      slot;             /* the program's slot in the program cache */
    int      over;             /* over the picture (up_over_draw) */
    uint32_t stride_floats;    /* floats in a converted vertex */
    /* The vertex layout this draw actually needs. See where it is built. */
    VtxLive  live[NUM_ATTRS];
    int      nlive;
    int      attr_at[NUM_ATTRS];      /* float offset in the vertex, or -1 */
    uint32_t const_mask;              /* read, but supplied as a constant */
    float   *vbuf;             /* the converted vertices (the old path's) */
    /* The kept buffer it is drawn from (the vertex cache), or 0: the old
     * path, vbuf. */
    uint32_t vc_vb;
    int      vc_i32, vc_seq;   /* its indices are 32-bit; it has none, drawn in order (vc_prepare) */
} Nv2aDraw;

/* Primitive types, numbered from one. */
#define PRIM_POINTS         1
#define PRIM_LINES          2
#define PRIM_LINE_LOOP      3
#define PRIM_LINE_STRIP     4
#define PRIM_TRIANGLES      5
#define PRIM_TRIANGLE_STRIP 6
#define PRIM_TRIANGLE_FAN   7
#define PRIM_QUADS          8
#define PRIM_QUAD_STRIP     9
#define PRIM_POLYGON        10

void do_draw(void);
int draw_pos_mode(void);
int draw_screen_space(int slot);
void draw_probes_arm(void);

const Nv2aRenderState *draw_render_state(void);
const float *draw_extent(void);

#endif /* NV2A_DRAW_H */
