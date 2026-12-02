/* The push buffer's software rasteriser (nv2a_pb_raster.c): the methods
 * the executor hands it, and its lines of the report. */

#ifndef NV2A_PB_RASTER_H
#define NV2A_PB_RASTER_H

#include <stdint.h>

void nv2a_pb_raster_method(uint32_t subch, uint32_t method, uint32_t param);
void nv2a_pb_raster_report(void);

#endif /* NV2A_PB_RASTER_H */
