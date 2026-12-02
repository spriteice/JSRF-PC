/* The GPU's semaphores and the fences the title waits on (nv2a_pb_fence.c):
 * the semaphore methods the executor hands it and its lines of the report,
 * and the waits D3D's make-space loop calls (port/overrides/gpu.c). */

#ifndef NV2A_PB_FENCE_H
#define NV2A_PB_FENCE_H

#include <stdint.h>

void nv2a_pb_fence_method(uint32_t subch, uint32_t method, uint32_t param);
void nv2a_pb_fence_wait_report(void);
void nv2a_pb_long_wait_report(void);

int nv2a_pb_wait_fence(uint32_t va, uint32_t top, uint32_t time);
void nv2a_pb_long_wait(uint32_t top, uint32_t time, uint32_t word, uint32_t behind,
                       long long t0_us, long long t1_us);

#endif /* NV2A_PB_FENCE_H */
