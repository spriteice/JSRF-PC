/* What nv2a_pb_exec.c and the units split from it share: nv2a_pb_raster.c
 * (the software rasteriser) and nv2a_pb_fence.c (the semaphores and the
 * fences the title waits on). Moved as it was. */

#ifndef NV2A_PB_UNITS_H
#define NV2A_PB_UNITS_H

#include <math.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "kernel.h"   /* XBOX_CONTIG_BASE / XBOX_CONTIG_SIZE */
#include "platform/switches.h"
/* The swizzle decoder nv2a_gl uses too -- one implementation of Morton
 * order, not a second one that can disagree with it. */
#include "../d3d/d3d8_swizzle.h"
#include "nv2a_gl.h"
#include "platform/host_info.h"
#include "platform/recomp_log.h"

/* NV097 methods this executor acts on. */
#define NV097_SET_SURFACE_CLIP_HORIZONTAL 0x0200
#define NV097_SET_SURFACE_CLIP_VERTICAL   0x0204
#define NV097_SET_SURFACE_FORMAT          0x0208
#define NV097_SET_SURFACE_PITCH           0x020C
#define NV097_SET_SURFACE_COLOR_OFFSET    0x0210
#define NV097_SET_COLOR_CLEAR_VALUE       0x1D90
#define NV097_CLEAR_SURFACE               0x1D94
#define NV097_SET_VERTEX_DATA_ARRAY_OFFSET 0x1720   /* +i*4, 16 attributes */
#define NV097_SET_VERTEX_DATA_ARRAY_FORMAT 0x1760   /* +i*4 */
#define NV097_SET_BEGIN_END               0x17FC
#define NV097_SET_TEXTURE_OFFSET          0x1B00   /* +i*0x40 */
#define NV097_SET_TEXTURE_FORMAT          0x1B04
#define NV097_SET_TEXTURE_ADDRESS         0x1B08
#define NV097_SET_TEXTURE_CONTROL1        0x1B10
#define NV097_SET_TEXTURE_IMAGE_RECT      0x1B1C
/* The buffer flip. A title double-buffers by telling the GPU which buffer
 * the CRTC reads and which it draws into, advancing the write index and
 * then stalling until the flip has happened. Ignoring these means the
 * stall never clears: Half-Life 2's loader submits its initialisation,
 * asks for a flip, and waits for it in a loop that makes no kernel calls
 * and burns no dispatch, which reads as a hang with no cause.
 *
 * ponytail: the flip completes the moment it is asked for, because there is
 * no scanout to be in the middle of. That makes every frame land instantly
 * and a title that paces itself on the flip runs as fast as it can draw.
 * Pacing wants the vblank clock in the kernel, not a sleep in here. */
#define NV097_SET_FLIP_READ               0x0120
#define NV097_SET_FLIP_WRITE              0x0124
#define NV097_SET_FLIP_MODULO             0x0128
#define NV097_FLIP_INCREMENT_WRITE        0x012C
#define NV097_FLIP_STALL                  0x0130
#define NV097_ARRAY_ELEMENT16             0x1800
#define NV097_INLINE_ARRAY                0x1818

/* One vertex attribute stream, as the title describes it. Attribute 0 is
 * position; the rest are colours, texture coordinates and so on. */
typedef struct {
    uint32_t offset;      /* guest address of element 0 */
    uint32_t type;        /* NV097 data type nibble */
    uint32_t size;        /* components per element */
    uint32_t stride;      /* bytes between elements */
} VertexAttr;

#define NV_VERTEX_ATTRS 16
#define NV_MAX_INDICES  4096
#define NV_MAX_INLINE   4096            /* dwords of INLINE_ARRAY per batch */

/* Texture stage 0, decoded from what the title programmed.
 *
 * Only stage 0: it is the only one the dashboard configures, and a stage
 * nothing writes to is a stage nothing can be sampled from. The rest arrive
 * as unhandled methods and are counted as such, which is how the next title
 * that needs them will say so. */
typedef struct {
    uint32_t offset;                    /* guest address of texel (0,0)  */
    uint32_t width, height;             /* from IMAGE_RECT               */
    uint32_t pitch;                     /* bytes per row, from CONTROL1  */
    uint32_t color;                     /* NV097 colour-format code      */
    uint32_t addr_u, addr_v;            /* wrap mode per axis            */
    int      valid;
} Texture;

struct PbGpu {
    VertexAttr attr[NV_VERTEX_ATTRS];
    uint32_t   prim;                    /* SET_BEGIN_END parameter, 0 = ended */
    uint16_t   idx[NV_MAX_INDICES];
    uint32_t   idx_count;
    /* INLINE_ARRAY payload: vertices written straight into the pushbuffer
     * instead of into a buffer the title points at. Same vertex format, a
     * different place to read them from. */
    uint32_t   inline_buf[NV_MAX_INLINE];
    uint32_t   inline_count;
    int        inline_active;
    uint32_t   draws, verts, nonzero_draws;
    float      min_x, max_x, min_y, max_y;
    uint32_t color_offset, color_base, pitch, format;
    uint32_t clip_x, clip_w, clip_y, clip_h;
    uint32_t clear_color;
    uint32_t clears, unhandled_total;
    uint32_t flip_read, flip_write, flip_modulo, flips;
    uint32_t tris_drawn, tris_skipped_offscreen, batches_untransformed;
    /* Why a batch came out flat. "Untextured" has two causes that look
     * identical on screen and want opposite fixes: the batch carried no
     * texture coordinates, or it did and the stage was not usable. */
    uint32_t batches_textured, batches_no_uv, batches_no_tex;
    Texture  tex;
};

/* Unhandled methods, ranked. The interesting output is not that something was
 * skipped but which things dominate, because that is the order to implement
 * them in. */
#define PB_EXEC_MAX_UNHANDLED 2048
typedef struct { uint32_t method, count; } PbUnhandled;

/* Every texture-stage register, as the title last set it.
 * Texturing is not implemented yet; knowing which formats and sizes a title
 * actually programs is what decides which ones are worth implementing. */
#define NV_TEX_FIRST 0x1B00
#define NV_TEX_LAST  0x1BFC

/* Every distinct texture a batch was drawn with, and how many batches used it.
 *
 * The per-draw verbose print shows the first few draws of the first frame,
 * which is enough to see that texturing works at all and not enough to answer
 * "is a font page ever bound". This is the same shape as the unhandled-method
 * table below it: a small set, ranked, printed with the rest of the report. */
#define PB_EXEC_MAX_TEXTURES 64
typedef struct {
    uint32_t offset, color, width, height, batches;
} PbTexUse;

void dump_surface_bmp(void);

/*
 * A guest thread waiting for a fence, asleep until the walk writes it.
 *
 * D3D numbers the work it hands the GPU, and its fences write those numbers
 * back to one word. It waits for room in the push buffer by spinning on that
 * word until it holds the number it needs (JSRF's sub_00191440, in
 * port/overrides/gpu.c), as the console's GPU gets there in microseconds.
 * Here the GPU is this walk, on a thread paced to the frame rate, and the
 * title queues a frame or more ahead of it: the spin lasted until the walk
 * came back from frame pacing's sleep. On the Ally X it was 55 to 71% of
 * the game thread's time in the garage and the menus.
 *
 * nv2a_pb_wait_fence gives up the guest lock and sleeps instead, and the
 * walk wakes it when it writes a number that ends the wait. No wake-up is
 * lost: the waiter arms, then reads the word; the walk writes the word, then
 * looks for a waiter; with a full barrier on each side, one of them sees the
 * other, and the event keeps a wake-up that comes before the waiter sleeps.
 * One waiter at a time. Anyone else spins as before (it returns 0): a second
 * thread, a thread at raised IRQL, every thread until the walk has written a
 * fence, and everyone with RECOMP_FENCE_WAIT=0.
 */
struct PbFenceWait {
    int busy, armed;
    uint32_t top, time;
    HANDLE wake;
    unsigned long slept, spun;      /* for the report: waits asleep and spun, */
    unsigned long long us, longest_us;  /* and the time asleep */
};

struct PbLongWaits {
    unsigned long n, early, unseen;
    unsigned long long us, longest_us, ahead, bytes, early_us, early_most_us;
};

/* Shared between the units since the split. */
extern ptrdiff_t xbox_GetMemoryOffset(void);
int surface_hits_image(uint32_t base, uint32_t bytes);
uint32_t dma_resolve(uint32_t offset);
int surface_write_refused(uint32_t base, uint32_t bytes, const char *what);
extern struct PbGpu pb_gpu;
extern PbUnhandled pb_unhandled[PB_EXEC_MAX_UNHANDLED];
extern int pb_unhandled_count;
extern uint32_t pb_tex_reg[(NV_TEX_LAST - NV_TEX_FIRST) / 4 + 1];
extern uint8_t pb_tex_set[(NV_TEX_LAST - NV_TEX_FIRST) / 4 + 1];
int tex_size_from_format(uint32_t fmt);
void record_tex_reg(uint32_t method, uint32_t param);
extern PbTexUse pb_tex_use[PB_EXEC_MAX_TEXTURES];
extern int pb_tex_use_count;
void note_unhandled(uint32_t method);
void clear_surface(uint32_t param);
int pb_verbose(void);
void draw_primitive(void);
void draw_inline_array(void);
extern uint32_t pb_sem_offset;
extern uint32_t pb_sem_handle;
extern uint32_t pb_sem_base;
extern int pb_sem_base_known;
uint32_t dma_object_base(uint32_t handle, int *ok);
extern struct PbFenceWait pb_fw;
extern struct PbLongWaits pb_lw;
void fence_written(uint32_t value);

/* The executor's parts, called from nv2a_pb_exec.c. */
void nv2a_pb_fence_method(uint32_t subch, uint32_t method, uint32_t param);
void nv2a_pb_raster_method(uint32_t subch, uint32_t method, uint32_t param);
void nv2a_pb_fence_wait_report(void);
void nv2a_pb_long_wait_report(void);
void nv2a_pb_raster_report(void);

#endif /* NV2A_PB_UNITS_H */
