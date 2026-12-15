#ifndef NV2A_VC_H
#define NV2A_VC_H

#include <stddef.h>
#include <stdint.h>

#define VC_MIN_N   32          /* fewer vertices drawn: not worth a lookup */

/* One attribute array a draw reads, resolved once per draw: see do_draw. */
typedef struct {
    const uint8_t *base;
    uint32_t stride;
    uint8_t  type, size, idx;
} VtxLive;

void vc_report(const char *when);
uint64_t vc_hash(const void *data, size_t n, uint64_t seed);

void vtx_convert(const VtxLive *live, int nlive, uint32_t src_i, float *dst);
int vc_on(void);
uint32_t vc_prepare(const VtxLive *live, int nlive, uint32_t stride_floats, uint32_t n, uint32_t fan, uint32_t out_n, int *idx32, int *seq_out);
void vc_note_old_path(void);

#endif /* NV2A_VC_H */
