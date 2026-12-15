#ifndef NV2A_GL_INTERNAL_H
#define NV2A_GL_INTERNAL_H

#include "nv2a_gl_platform.h"
#include "nv2a_backend.h"
#include "nv2a_latency.h"

#ifndef XBOX_CONTIG_BASE
#define XBOX_CONTIG_BASE 0x80000000u
#endif

#define XBOX_CONTIG_SIZE 0x04000000u

uint32_t res_lines(int choice);

/*
 * Anti-aliasing, two kinds, either or both:
 *
 *   SMAA (nv2a_smaa.h): the frame is shown through three passes over it that
 *   find its edges and blend across them (the backend's target_smaa), into a
 *   copy. Switched on and off at any time, taken at the next flip.
 *
 *   Multisampling: every target drawn with 2, 4 or 8 samples a pixel (the
 *   backend's samples), which smooths what is drawn rather than the picture
 *   afterwards. A new count is taken at the next flip, carrying every target
 *   across.
 *
 * Nothing the title can observe changes with either -- its surfaces, their
 * sizes and the raster stay what they were. RECOMP_GL_SMAA=0|1 and
 * RECOMP_GL_MSAA=n win over the settings (the window's smaa= and msaa=). Both
 * are off by default: SMAA was on before b2.2 (spriteice, 2026-11-23: "smaa
 * off for engine defaults and performance").
 */
#define SMAA_DEFAULT 0
#define MSAA_DEFAULT 0          /* samples a pixel, as msaa= keeps them: 0, none */
#define MSAA_BALANCED 4         /* File > Presets > Balanced's (spriteice, 2026-11-23) */

/* Where the runtime's general heap begins (xbox_memory_layout.h: stacks end
 * at 0x00F80000 and the heap runs from there to the top of the map). A DMA
 * offset at or above this is a heap VA the title handed straight to the GPU
 * -- MmGetPhysicalAddress is the identity here -- and it can only be heap.
 * The contiguous arena's high-water mark is a byte count from physical 0, so
 * once the arena has grown past 15.5 MB every heap VA below the mark is
 * ambiguous with a contiguous offset, and the resolver, checking the arena
 * first, sends it to the window: fresh zeroed pages where the title's
 * vertices are not. RECOMP_GL_HEAP_FIRST=1 sends heap VAs to the heap. */
#define GL_HEAP_BASE 0x00F80000u

#define FNV32_PRIME  16777619u
/* Knuth's multiplicative hash: the prime nearest 2^32 over the golden ratio,
 * which spreads a small value over all 32 bits (a texture sample's start, and
 * the depth, viewport and character lines' keys). */
#define KNUTH_HASH   2654435761u

unsigned nv2a_gfx_gl_fbo(uint32_t rt);
int dump_slot(void);
long dump_big(void);
uint32_t gl_lines(void);
void smaa_take(void);
void msaa_take(void);
void nv2a_gl_uni1f(int id, float a);
float up_weight(void);
float up_edge(void);

const Nv2aUpClean *up_clean(uint32_t k, Nv2aUpClean *c);
int nv2a_gl_verbose(void);
uint32_t nv2a_gl_resolve(uint32_t off);
const uint8_t *nv2a_gl_guest(uint32_t va);
uint32_t nv2a_gl_fnv(const void *p, size_t n);
void res_take(void);

/* Bits in a depth value: the buffer every backend draws into, and a 16-bit
 * one the title can ask for. */
#define DEPTH_BITS                   24
#define DEPTH_BITS_Z16               16

uint32_t nv2a_gl_raster_x(uint32_t x);
uint32_t nv2a_gl_raster_y(uint32_t y);
void poly_offset_gl(float *factor, float *units);
void nv2a_gl_uni2f(int id, float a, float b);
void nv2a_gl_uni4f(int id, float a, float b, float c, float d);

struct Nv2aDisplayOptions {
    volatile int res_want;   /* the choice asked for; -1 none read yet */
    volatile int smaa_want;       /* asked for */
    int          smaa_now;        /* and in use */
    volatile int msaa_want;   /* samples a pixel asked for, 1 none */
    int          msaa_max;        /* the most the device offers; 0 not up yet */
    /*
     * Display > HUD (nv2a_hud_scale.h): the HUD scale in tenths, from the
     * window's hudscale= setting, 1x unless set otherwise
     * (NV2A_HUD_TENTHS_DEFAULT); and Disable HUD, from hudoff=, off unless set.
     * Either can change while the game runs (the in-game menu), and the next HUD
     * piece drawn takes it. Photo mode hides the HUD as Disable HUD does while
     * it holds the world (port/photo_mode.h), without changing hudoff=.
     */
    volatile int hud_tenths;
    volatile int hud_off;
    volatile int hud_held;
};

const Nv2aGfx *nv2a_gl_device(void);
void nv2a_gl_set_device(const Nv2aGfx *device);
int nv2a_gl_is_ready(void);
int nv2a_gl_is_opengl(void);
int nv2a_gl_reversed(void);
uint32_t nv2a_gl_vsh_generation(void);

#if defined(NV2A_GL_USE_SDL)
SDL_Window *nv2a_window(void);
SDL_GLContext nv2a_context(void);
Nv2aLat *nv2a_latency(void);
#endif

struct Nv2aDisplayOptions *nv2a_display_options(void);

#endif /* NV2A_GL_INTERNAL_H */
