#ifndef NV2A_DIAG_H
#define NV2A_DIAG_H

#include <stdint.h>

#define SLOTCENSUS_MAX 4096

/*
 * A ring of the last few draws of a frame.
 *
 * "Something is painted over the scene" is a claim about draw ORDER, and every
 * other diagnostic here reports on a draw in isolation. The draws that matter
 * are the last ones before the flip -- a backdrop that should have been behind
 * everything, or a fade that should have been transparent, looks exactly like
 * a correct draw until you notice when it happened.
 */
#define DRAW_RING 12
struct Nv2aDrawRing {
    uint32_t draw, verts, prim;
    uint32_t tex0_off, tex0_w, tex0_h;
    int      blend, src, dst, depth_test, depth_mask, alpha_test;
    uint32_t stages;
    float    minx, maxx, miny, maxy;   /* extent of attribute 0, as submitted */
};
void ring_dump(void);
void draw_log_latch(void);
int write_bmp(const char *nm, const uint8_t *buf, uint32_t pw, uint32_t ph);
int dump_max(void);
void dump_fbo(uint32_t rt, const char *prefix, int *counter, int limit);
void batch_size_note(int inl, uint32_t n);
void points_note(int inl);
int texgen_note(uint32_t n);
int gl_errors_per_draw(void);
void gl_error_check(int after_draw, uint32_t verts);

struct Nv2aDrawDiagnostics {
    int      dump_burst_left, dump_burst_every;
    /* nv2a_gl_trace_frames(): per-pass log for the next few frames. */
    uint32_t pass_trace_until;
    uint32_t slot_draws[SLOTCENSUS_MAX];
    /* Which frame the per-draw hunt should examine. Set either from the env at
     * the hunt itself, or by the end-of-frame brightness watcher below. */
    int darkhunt_at;
    uint32_t frame_chars;       /* big skinned batches this frame */
    int world_dump_pending;   /* set by nv2a_present() when a frame dump is taken */
    struct Nv2aDrawRing ring[DRAW_RING];
    uint32_t ring_n;
};

struct Nv2aDrawDiagnostics *nv2a_draw_diagnostics(void);
int draw_log_active(uint32_t flip, long count);

#endif /* NV2A_DIAG_H */
