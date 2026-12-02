/* The push buffer's executor (nv2a_pb_exec.c): the methods the walk
 * (nv2a_pb_scan.c) hands it, its report, and where a DMA offset lands,
 * which its parts (nv2a_pb_raster.c, nv2a_pb_fence.c) and the renderer ask. */

#ifndef NV2A_PB_EXEC_H
#define NV2A_PB_EXEC_H

#include <stdint.h>

void nv2a_pb_exec_method(uint32_t subch, uint32_t method, uint32_t param);
void nv2a_pb_exec_indices(uint32_t subch, uint32_t method, const uint32_t *p, uint32_t n);
void nv2a_pb_exec_report(void);

/* The guest address a DMA-object offset lands at. */
uint32_t nv2a_dma_resolve(uint32_t offset);
/* Whether a surface's `bytes` from `base` would land on the title's own
 * image, and the same said once in the log: 1 when the write must not
 * happen. */
int nv2a_pb_surface_hits_image(uint32_t base, uint32_t bytes);
int nv2a_pb_surface_write_refused(uint32_t base, uint32_t bytes, const char *what);

#endif /* NV2A_PB_EXEC_H */
