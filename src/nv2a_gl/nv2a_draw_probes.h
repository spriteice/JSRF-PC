#ifndef NV2A_DRAW_PROBES_H
#define NV2A_DRAW_PROBES_H

#include "nv2a_draw.h"

/* nv2a_draw_probes.c: the draw calls each only when draw_probes_arm opened
 * its gate, but draw_probes_viewport, _before, _counted and _textures. */

int draw_left_out(uint32_t n);
int draw_left_out_slot(int slot);
void draw_tint(const float *vbuf, uint32_t out_n, int slot, uint32_t stride_floats, const int *attr_at);
void draw_probes_textures(const int srcslot[4]);
void draw_depth_views(Nv2aRenderState *rs, int slot, uint32_t out_n);
void draw_probes_fetched(const Nv2aDraw *d);
void draw_probes_layout(const Nv2aDraw *d);
void draw_probes_gathered(const Nv2aDraw *d);
void draw_probes_viewport(void);
int draw_probes_before(const Nv2aDraw *d);
void draw_probes_drawn(const Nv2aDraw *d);
void draw_probes_counted(const Nv2aDraw *d);
void draw_probes_numbered(const Nv2aDraw *d);
void draw_probes_last(const Nv2aDraw *d);

#endif /* NV2A_DRAW_PROBES_H */
