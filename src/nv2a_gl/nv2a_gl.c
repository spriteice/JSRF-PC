/*
 * nv2a_gl.c -- NV2A pushbuffer -> OpenGL.
 *
 * Structure: a state machine fed by nv2a_gl_method(), and a draw path that
 * runs when the title closes a primitive. The state machine is the boring
 * half and the one that has to be right; the draw path is where the NV2A's
 * conventions get converted into OpenGL's.
 *
 * Three of those conventions are worth naming here, because each one produces
 * a plausible-looking but wrong picture if it is missed:
 *
 *   - The viewport is applied *inside* the vertex program. What a program
 *     writes to oPos is already in screen coordinates, so the translated
 *     shader has to undo the title's viewport scale and offset to get back to
 *     clip space. See nv2a_vsh.c's epilogue.
 *
 *   - Texture coordinates are normalised for swizzled textures and in texels
 *     for linear ones. The same UV stream means different things depending on
 *     a bit in the format register.
 *
 *   - Primitive types are numbered from 1 (POINTS), so TRIANGLES is 5, not 4.
 *     Off by one here turns strips into lists and produces exactly the kind of
 *     smeared geometry that looks like a transform bug.
 *
 * Rendering goes to an FBO and is read back into the title's own surface in
 * guest memory, so everything downstream -- the framebuffer dumps, the
 * presentation window -- keeps working unchanged and the two rasterisers can
 * be compared frame for frame.
 */
#include "nv2a_gl_units.h"
#include "nv2a_flip.h"

/* The guest-thread lock, if this is linked into the runtime.
 *
 * Weak, because the GL backend also builds standalone for its own capture
 * test harness, where there is no guest and no lock. */
extern int  xbox_guest_lock_drop(void)   __attribute__((weak));
extern unsigned long g_vblank_count      __attribute__((weak));
extern void xbox_guest_lock_retake(int)  __attribute__((weak));

extern ptrdiff_t xbox_GetMemoryOffset(void);
extern uint32_t  xbox_ContiguousAllocatedBytes(void);
extern uint32_t  xbox_ContiguousBlockSerial(uint32_t va);

/* ---- NV097 methods ------------------------------------------------------ */

#define M_SET_SURFACE_CLIP_H        0x0200
#define M_SET_SURFACE_CLIP_V        0x0204
#define M_SET_SURFACE_FORMAT        0x0208
#define M_SET_SURFACE_PITCH         0x020C
#define M_SET_SURFACE_COLOR_OFFSET  0x0210
#define M_SET_SURFACE_ZETA_OFFSET   0x0214

#define M_SET_VIEWPORT_OFFSET       0x0A20   /* +0..0xC, four floats */
#define M_SET_VIEWPORT_SCALE        0x0AF0   /* +0..0xC, four floats */

/*
 * The viewport is not only pipeline state: the hardware mirrors it into two
 * fixed slots of the vertex constant file, and the D3D8 shader epilogue reads
 * it from there rather than being told about it.
 *
 * That is why nothing ever loads constants 58 and 59 through
 * NV097_SET_TRANSFORM_CONSTANT_LOAD -- the title never writes them, it writes
 * the viewport, and the silicon puts a copy where the program will look. A
 * backend that treats the constant file as write-only-by-the-title leaves both
 * at zero, and every program that ends with the standard
 *
 *      MUL R12.xyz, R12, c[58]
 *      MAD oPos.xyz, R12, 1/w, c[59]
 *
 * multiplies its finished position by nothing. Geometry is transformed
 * correctly, submitted correctly, and collapses to a single point.
 */
#define NV2A_XFCTX_VPSCL            58
#define NV2A_XFCTX_T0MAT 68   /* NV_IGRAPH_XF_XFCTX_T0MAT */
#define NV2A_XFCTX_VPOFF            59

#define M_SET_TRANSFORM_PROGRAM     0x0B00   /* +0..0x7C, 32 dwords    */
#define M_SET_TRANSFORM_CONSTANT    0x0B80   /* +0..0x7C, 32 dwords    */
#define M_SET_TRANSFORM_EXEC_MODE   0x1E94
#define M_SET_WINDOW_CLIP_TYPE      0x02B4   /* 0 inclusive, 1 exclusive */
#define M_SET_WINDOW_CLIP_HORZ      0x02C0   /* +i*4, 8 rectangles */
#define M_SET_WINDOW_CLIP_VERT      0x02E0   /* +i*4, 8 rectangles */
#define M_SET_CLIP_MIN              0x0394   /* screen-space z range */
#define M_SET_CLIP_MAX              0x0398
#define M_SET_LIGHTING_ENABLE       0x0314
#define M_SET_SKIN_MODE             0x0328   /* 0 off, else N-matrix blend */
#define M_SET_PROJECTION_MATRIX     0x0440   /* 16 floats */
#define M_SET_MODEL_VIEW_MATRIX     0x0480   /* 4 matrices of 16 floats */
#define M_SET_TEXTURE_MATRIX_ENABLE 0x0420   /* +i*4, 4 stages */
#define M_SET_TEXGEN_S              0x03C0   /* +0x10 a stage, S T R Q at +0 +4 +8 +C */
#define M_SET_TEXGEN_PLANE_S        0x0840   /* +0x40 a stage, S T R Q at +0 +0x10 ..., 4 floats */
#define M_SET_POINT_PARAMS_ENABLE   0x0318
#define M_SET_POINT_SMOOTH_ENABLE   0x031C
#define M_SET_POINT_SIZE            0x043C
#define M_SET_POINT_PARAMS          0x0A30   /* 8 floats */
#define M_SET_COMPOSITE_MATRIX      0x0680   /* 16 floats, model*view*proj */
#define M_SET_TEXTURE_MATRIX        0x06C0   /* +i*64, 4 matrices of 16 */
#define M_SET_TRANSFORM_PROGRAM_LD  0x1E9C
#define M_SET_TRANSFORM_PROGRAM_ST  0x1EA0
#define M_SET_TRANSFORM_CONSTANT_LD 0x1EA4

#define M_SET_VERTEX_DATA4UB        0x1940   /* +i*4,  constant attribute */
#define M_SET_VERTEX_DATA4F         0x1A00   /* +i*16, constant attribute */
#define M_SET_VERTEX_ARRAY_FORMAT   0x1760   /* +i*4 */
#define M_SET_BEGIN_END             0x17FC
#define M_ARRAY_ELEMENT16           0x1800
#define M_ARRAY_ELEMENT32           0x1808
#define M_DRAW_ARRAYS               0x1810
#define M_INLINE_ARRAY              0x1818

#define M_SET_TEXTURE_FORMAT        0x1B04
#define M_SET_TEXTURE_ADDRESS       0x1B08
#define M_SET_TEXTURE_CONTROL0      0x1B0C
#define M_SET_TEXTURE_CONTROL1      0x1B10
#define M_SET_TEXTURE_FILTER        0x1B14
#define M_SET_TEXTURE_IMAGE_RECT    0x1B1C

#define M_SET_COMBINER_ALPHA_ICW    0x0260   /* +i*4, 8 stages */
#define M_SET_COMBINER_SPECFOG_CW0  0x0288
#define M_SET_COMBINER_SPECFOG_CW1  0x028C
#define M_SET_COMBINER_FACTOR0      0x0A60   /* +i*4 */
#define M_SET_COMBINER_FACTOR1      0x0A80   /* +i*4 */
#define M_SET_COMBINER_ALPHA_OCW    0x0AA0   /* +i*4 */
#define M_SET_COMBINER_COLOR_ICW    0x0AC0   /* +i*4 */
#define M_SET_COMBINER_COLOR_OCW    0x1E40   /* +i*4 */
#define M_SET_COMBINER_CONTROL      0x1E60
/* Fog. FOG_COLOR was at 0x02FC, which is not an NV097 method at all -- the
 * register is 0x02A8 -- so the fog colour was never read and sat at zero.
 * The header also says its byte order is A-B-G-R, red in the LOW byte; the
 * old decode took the high byte as red. Both fixed. The other fog registers
 * were never decoded. */
#define M_SET_FOG_MODE              0x029C
#define M_SET_FOG_GEN_MODE          0x02A0
#define M_SET_FOG_ENABLE            0x02A4
#define M_SET_FOG_COLOR             0x02A8
#define M_SET_FOG_PARAMS            0x09C0   /* +0..+8, three floats */
#define M_SET_FOG_PLANE             0x09D0   /* +0..+C, four floats */
#define M_SET_SHADER_CLIP_PLANE_MODE 0x1E6C  /* per stage, per component: >= or < */
#define M_SET_SHADER_STAGE_PROGRAM  0x1E70   /* texture shader mode, 5 bits per stage */
#define M_SET_SHADER_OTHER_STAGE_INPUT 0x1E78
/* Depth behaviour registers the renderer never decoded. CONTROL0 carries the
 * w-buffering switch (Z_PERSPECTIVE_ENABLE) and the depth format; xemu reads
 * both into its shader state. ZMIN_MAX_CONTROL says whether a fragment past
 * the near or far plane is CULLED or CLAMPED to the plane -- xemu maps its
 * ZCLAMP_EN bit straight onto GL_DEPTH_CLAMP. A title that clamps, drawn by a
 * renderer that clips, loses everything beyond its far plane: the near half
 * of the world, and nothing else, which is the picture on screen. */
#define M_SET_CONTROL0              0x0290
#define M_SET_ZMIN_MAX_CONTROL      0x1D78

#define M_SET_COLOR_CLEAR_VALUE     0x1D90
#define M_CLEAR_SURFACE             0x1D94
/* The clear registers are consecutive: zstencil value, colour value, the
 * clear itself, then the rectangle. Reading the depth clear from the wrong
 * address leaves it at zero, and with the usual "less or equal" test that
 * rejects very nearly every pixel a title draws -- a black frame with a
 * healthy draw count and no error anywhere. */
#define M_SET_ZSTENCIL_CLEAR_VALUE  0x1D8C
#define M_SET_CLEAR_RECT_H          0x1D98
#define M_SET_CLEAR_RECT_V          0x1D9C

#define M_SET_DEPTH_TEST_ENABLE     0x030C
/* 0x035C, not 0x036C. The wrong one is NV097_SET_STENCIL_FUNC_MASK, which
 * this title never writes -- so every depth-write toggle it ever sent went
 * unseen, the mask sat at its "unknown" value for the whole run, and depth
 * was written for every draw regardless of what was asked. Found by a
 * census that printed write=-1 for 1,176,606 draws out of 1,176,606, which
 * is not a state a title leaves a register in; it is a register nobody is
 * reading. xemu's nv2a_regs.h had the right number all along. */
#define M_SET_DEPTH_MASK            0x035C
#define M_SET_COLOR_MASK            0x0358   /* per-channel write enables */
#define M_SET_DEPTH_FUNC            0x0354
#define M_SET_ALPHA_TEST_ENABLE     0x0300
#define M_SET_ALPHA_FUNC            0x033C
#define M_SET_ALPHA_REF             0x0340
#define M_SET_BLEND_ENABLE          0x0304
#define M_SET_BLEND_FUNC_SFACTOR    0x0344
#define M_SET_BLEND_FUNC_DFACTOR    0x0348
#define M_SET_CULL_FACE_ENABLE      0x0308
/* Both of these were one method too high, so the backend's "cull face" was
 * reading the front-face convention and its "front face" was reading the
 * register after it. Culling has never had correct inputs here. */
#define M_SET_CULL_FACE             0x039C   /* 0x404 front, 0x405 back */
#define M_SET_FRONT_FACE            0x03A0   /* 0x900 CW, 0x901 CCW */
/* Polygon offset, which a D3D z-bias becomes. The point and line enables
 * (0x0330, 0x0334) are not decoded: OpenGL ES has neither. */
#define M_SET_POLY_OFFSET_FILL_ENABLE     0x0338
#define M_SET_POLYGON_OFFSET_SCALE_FACTOR 0x0384   /* a float */
#define M_SET_POLYGON_OFFSET_BIAS         0x0388   /* a float */

#define M_NO_OPERATION              0x0100
#define M_FLIP_INCREMENT_WRITE      0x012C
#define M_FLIP_STALL                0x0130
#define M_SET_SEMAPHORE_OFFSET      0x1D6C   /* the fences */
#define M_BACK_END_WRITE_SEMAPHORE_RELEASE 0x1D70

/* Fields of the words those methods carry, by xemu's nv2a_regs.h names. */
#define SURFACE_FORMAT_ZETA(v)       (((v) >> 4) & 0xFu)  /* NV097_SET_SURFACE_FORMAT_ZETA */
#define SURFACE_FORMAT_ZETA_Z16      1u

/* ---- state -------------------------------------------------------------- */

struct Nv2aRegs S;

/* do_draw is drawing a batch sent one vertex at a time (see imm_draw). */
int g_imm_drawing;


/* ---- GL objects --------------------------------------------------------- */

int      nv2a_gl_ready;
static int      g_failed;

/* The device everything below draws through: OpenGL's (nv2a_gfx_gl.c), set up
 * once, in gfx_init(). */
const Nv2aGfx *G;
int g_is_gl;        /* G is OpenGL: the GL-only diagnostics may run */
int nv2a_gl_revz;         /* depth is reversed (revz_start) */
unsigned nv2a_gfx_gl_fbo(uint32_t rt);   /* nv2a_gfx_gl.c */
#if defined(NV2A_GL_USE_SDL)
SDL_Window   *nv2a_gl_window;
SDL_GLContext g_sdl_ctx;
/* The input latency log (nv2a_latency.h): the presses read, the flips, and
 * the frames handed over and swapped. Its flips are placed by the walk's
 * address (nv2a_pb_scan.c), and its presses by the title's DMA_PUT. */
Nv2aLat nv2a_gl_lat;
uint32_t xbox_Nv2aDmaPut(void);             /* xbox_memory_layout.c */
uint32_t nv2a_pb_scan_at(void);             /* nv2a_pb_scan.c */
void     nv2a_pb_scan_keep_at(int on);
#else
static EGLDisplay g_dpy;
static EGLContext g_ctx;
static EGLSurface g_egl_surf;
#endif

struct Nv2aSurf nv2a_gl_surf[SURF_CACHE];
int      g_dump_burst_left, g_dump_burst_every = 1;
int      g_cur_surf = -1;
/* nv2a_gl_trace_frames(): per-pass log for the next few frames. */
uint32_t g_pass_trace_until;
uint32_t nv2a_gl_cur_rt;            /* the bound surface's render target */
/* The surface the title is drawing into could not be made (a target the
 * device refused): its draws and clears go nowhere until a surface binds,
 * rather than landing on whichever surface was bound before. */
int      g_surf_lost;
uint32_t g_fbo_w, g_fbo_h;
uint32_t g_slot_draws[SLOTCENSUS_MAX];
/* Which frame the per-draw hunt should examine. Set either from the env at
 * the hunt itself, or by the end-of-frame brightness watcher below. */
int g_darkhunt_at = -1;
/* The current surface's raster, its real size (nv2a_gl_surf[].pw, ph). Equal to
 * the logical size at Display > Resolution's Default, and larger at the
 * others -- see gl_lines(). Everything the title can observe uses the
 * logical size; only the pixels use this one. */
uint32_t g_fbo_pw, g_fbo_ph;
uint8_t *nv2a_gl_readback;

/* RECOMP_GL_DUMP_SLOT=<n>: the program a particular cache slot holds, printed
 * once, together with the value of every constant it reads.
 *
 * Dumping every program buries the one that matters in two hundred others,
 * and the draw log already names the slot: the title's whole scene comes out
 * of one program, and what is wanted is that program and the numbers it is
 * working from, side by side. */
int dump_slot(void)
{
    const char *v = sw_text(SW_RECOMP_GL_DUMP_SLOT);
    return (int)(v ? atol(v) : -1);
}

/* RECOMP_GL_DUMP_BIG=<verts>: the same dump, chosen by the size of the batch
 * rather than by a cache slot number. Which slot a program lands in depends
 * on the order programs happen to be compiled, so a slot number read off one
 * run is not reliably the same program in the next; "the first batch with
 * five thousand vertices in it" is the scene either way. */
long dump_big(void)
{
    const char *v = sw_text(SW_RECOMP_GL_DUMP_BIG);
    return v ? atol(v) : -1;
}

struct Nv2aProgSlot nv2a_gl_pcache[PROG_CACHE];

struct Nv2aHitchFrame nv2a_gl_hf;
struct Nv2aHitchTotals nv2a_gl_ht;
struct Nv2aTexMade nv2a_gl_tmake;
/*
 * Internal resolution.
 *
 * The title asks for a 640x480 surface and everything it can observe stays
 * 640x480 -- the surface it thinks it is drawing into, the clip rectangles it
 * sets, the coordinates its screen-space passes use. What does not have to be
 * 640x480 is the raster: the transform ends in normalised coordinates, so the
 * number of samples taken along the way is free. The frame is drawn at as
 * many lines as Display > Resolution or F9's box chose (nv2a_scale.h): the
 * Xbox's own 480 (Default), 720 to 2160, or the height of the display the
 * window is on (Match screen); every surface at that many lines over 480
 * times its size, and a widened frame as wide as its shape at that height
 * (nv2a_wide_raster). A choice is asked for at any time, on the window's
 * thread, and taken at the next flip (res_take), every target resized with
 * what it holds; the settings file keeps it as resolution= (res_start).
 *
 * This is where an idle GPU goes. At 640x480 an M2 Pro is bounded entirely by
 * the CPU side of the emulation and the GPU has nothing to do.
 */
volatile int g_res_want = -1;   /* the choice asked for; -1 none read yet */
static int          g_res_now = -1;    /* and in use */
static uint32_t     g_res_lines;       /* the lines it gives now; 0 none read yet */
static void     res_start(void);

/* The lines the frame is drawn at now: its raster's height, the Xbox's 480
 * lines at Default. The choice is read at the first ask (res_start). */
uint32_t gl_lines(void)
{
    if (!g_res_lines) res_start();
    return g_res_lines;
}

/* A column or row v of the current surface, which is `logical` of the
 * title's pixels across, in its raster's (`raster` across), to the nearest:
 * the resolution's lines over 480 times it. */
static uint32_t raster_px(uint32_t v, uint32_t logical, uint32_t raster)
{
    if (!logical || !raster) return nv2a_scale_px(v, gl_lines());
    return (uint32_t)(((uint64_t)v * raster + logical / 2) / logical);
}
uint32_t nv2a_gl_raster_x(uint32_t x) { return raster_px(x, g_fbo_w, g_fbo_pw); }
uint32_t nv2a_gl_raster_y(uint32_t y) { return raster_px(y, g_fbo_h, g_fbo_ph); }

/* How many of the raster's pixels one of the current surface's is across,
 * on the axis that has more of them: the resolution's lines over 480. */
static float raster_scale(void)
{
    float sx, sy;
    if (!g_fbo_w || !g_fbo_h || !g_fbo_pw || !g_fbo_ph)
        return (float)gl_lines() / (float)NV2A_SCALE_FRAME_H;
    sx = (float)g_fbo_pw / (float)g_fbo_w;
    sy = (float)g_fbo_ph / (float)g_fbo_h;
    return sx > sy ? sx : sy;
}

/* The title's polygon offset (NV097_SET_POLYGON_OFFSET_SCALE_FACTOR / _BIAS)
 * as glPolygonOffset takes it for the 24-bit depth buffer every backend draws
 * into, or zeros when the title has it off. The bias counts steps of the
 * title's own depth buffer, and a step of a 16-bit one is 2^8 steps of a
 * 24-bit one. The factor
 * multiplies a depth slope per pixel of the title's surface, and across a
 * pixel of this raster the slope is 1/scale of that: of the axis with the
 * more, where the two differ, so that no offset comes out smaller than the
 * title's. */
void poly_offset_gl(float *factor, float *units)
{
    int z16 = SURFACE_FORMAT_ZETA(S.surf_format) == SURFACE_FORMAT_ZETA_Z16;
    if (!S.poly_fill_en) { *factor = *units = 0.0f; return; }
    *factor = S.poly_factor * raster_scale();
    *units  = S.poly_bias * (z16 ? (float)(1u << (DEPTH_BITS - DEPTH_BITS_Z16)) : 1.0f);
}

volatile int g_smaa_want;       /* asked for */
int          g_smaa_now;        /* and in use */
volatile int g_msaa_want = 1;   /* samples a pixel asked for, 1 none */
static int          g_msaa_now = 1;    /* and in use */
int          g_msaa_max;        /* the most the device offers; 0 not up yet */

static int g_msaa_live;                /* the device takes a new count while running */

void smaa_take(void)
{
    if (g_smaa_want == g_smaa_now || !G->target_smaa) return;
    g_smaa_now = g_smaa_want;
    recomp_log("  [GL] SMAA: %s from present %u\n", g_smaa_now ? "on" : "off", S.flips);
}

void msaa_take(void)
{
    int want = g_msaa_want, was = g_msaa_now;
    if (want == was || !G->samples || !g_msaa_live) return;
    g_msaa_now = G->samples(want);
    recomp_log("  [GL] MSAA: %dx from present %u (was %dx%s)\n",
            g_msaa_now, S.flips, was, g_msaa_now != want ? "; fewer than asked" : "");
    g_msaa_want = g_msaa_now;
}

/* Bumped by every write to the vertex program pool, so that a draw whose
 * program is the one the last draw looked up skips decoding and hashing it
 * (program_for_current). */
uint32_t g_vsh_gen = 1;

/*
 * When each constant last changed, by a clock that ticks once per upload
 * that follows a change (see the upload in do_draw). A program is sent the
 * constants stamped at or after the tick it was last brought up to date at,
 * rather than all 192 whenever any one changed or the program did: this
 * title sends its matrices around nearly every draw and switches programs
 * twenty times a frame, and re-sending the whole file each time was three
 * hundred 3 KB uploads a frame -- most of it values the program already had.
 */
uint32_t nv2a_gl_cstamp[NV2A_VSH_NUM_CONSTS];
uint32_t nv2a_gl_cclock = 1;    /* the stamp a change gets now */
uint32_t nv2a_gl_clast;         /* the newest stamp given out */
static void const_changed(uint32_t i)
{
    nv2a_gl_cstamp[i] = nv2a_gl_cclock;
    nv2a_gl_clast = nv2a_gl_cclock;
}

/* Uniforms, by name (nv2a_backend.h), for the program in use.
 * `nv2a_gl_uses` is whether the program at a cache slot reads one at all:
 * work for one it does not is skipped, as it always was when a GL location
 * came back -1. */
int  nv2a_gl_uses(int slot, int id) { return G->prog_uses(nv2a_gl_pcache[slot].prog, id); }
void nv2a_gl_uni1f(int id, float a) { G->uniform_f(id, &a, 1); }
void nv2a_gl_uni2f(int id, float a, float b)
{ float v[2]; v[0] = a; v[1] = b; G->uniform_f(id, v, 1); }
void nv2a_gl_uni4f(int id, float a, float b, float c, float d)
{ float v[4]; v[0] = a; v[1] = b; v[2] = c; v[3] = d; G->uniform_f(id, v, 1); }

/* Find a compiled program by hash, or -1. Open addressing: a run of used slots
 * with different hashes is a collision chain, and an empty slot ends it. */
int pcache_find(uint32_t hash)
{
    uint32_t i;
    for (i = 0; i < PROG_CACHE; i++) {
        uint32_t k = (hash + i) & (PROG_CACHE - 1);
        if (!nv2a_gl_pcache[k].used) return -1;
        if (nv2a_gl_pcache[k].hash == hash) {
            nv2a_gl_pcache[k].last_draw = S.draws;
            return (int)k;
        }
    }
    return -1;
}

/* A slot to compile into. The first free one on the probe chain, or -- only if
 * the table is genuinely full -- the least recently drawn. */
int pcache_alloc(uint32_t hash)
{
    uint32_t i, oldest = 0xFFFFFFFFu;
    int victim = (int)(hash & (PROG_CACHE - 1));
    for (i = 0; i < PROG_CACHE; i++) {
        uint32_t k = (hash + i) & (PROG_CACHE - 1);
        if (!nv2a_gl_pcache[k].used) return (int)k;
        if (nv2a_gl_pcache[k].last_draw < oldest) {
            oldest = nv2a_gl_pcache[k].last_draw; victim = (int)k;
        }
    }
    return victim;
}

struct Nv2aLastSet nv2a_gl_last;
uint32_t g_frame_chars;       /* big skinned batches this frame */

struct Nv2aTexEntry nv2a_gl_tcache[TEX_CACHE];

volatile int g_aniso_want = ANISO_NONE;  /* the most samples asked for */
int          g_aniso_now = ANISO_NONE;   /* and in use */

/*
 * 2D upscaling (nv2a_upscale.h): the factor its copies are made at, 0 for
 * none, from the window's upscale_2d= setting, 4x unless set otherwise
 * (NV2A_UP_DEFAULT). It can change while the game runs: asked for at any
 * time (the in-game menu) and taken at the next flip (up_take). At
 * Display > Resolution's Default, the Xbox's own 480 lines, nothing is made
 * (up_factor), as the game's own art is drawn at its own size there; the
 * copies go as the resolution comes down to it, and are made again as it
 * goes above (up_take).
 */
volatile int g_up_want;  /* the factor asked for: 0, 2, 4 or 8 */
int          g_up_now;   /* and in use */
int          g_up_above; /* the resolution above Default, as up_take last saw it */

/*
 * 3D upscaling (nv2a_upscale.h): the same, from the window's upscale_3d=
 * setting, off unless set otherwise (NV2A_UP3_DEFAULT), and at every
 * resolution: a surface close to the camera magnifies its texture at
 * Default too.
 */
volatile int g_up3_want; /* the factor asked for: 0, 2, 4 or 8 */
int          g_up3_now;  /* and in use */

/*
 * Graffiti upscaling (nv2a_upscale.h): the same, from the window's
 * upscale_graffiti= setting, off unless set otherwise (NV2A_UPG_DEFAULT),
 * for the graffiti tags' sheets, with copies held under a cap of their own.
 */
volatile int g_upg_want; /* the factor asked for: 0, 2, 4 or 8 */
int          g_upg_now;  /* and in use */

/*
 * Buttons upscaling (nv2a_upscale.h): the button prompts' pictures from
 * Super-xBR copies of them, from the window's upscale_buttons= setting,
 * Off unless set otherwise (NV2A_UPB_DEFAULT), taken at the next flip
 * (prompts_copies_take, whose g_prompt_copies_f is the factor in use).
 */
volatile int g_upb_want; /* the factor asked for: 0, 2, 4 or 8 */

/*
 * Sharpness (nv2a_upscale.h): Super-xBR's filter weight for all
 * three rows' copies, from the window's upscale_sharpness= setting, Normal
 * unless set otherwise (NV2A_UP_SHARP_DEFAULT), taken at the next flip as
 * the rows are.
 */
volatile int g_up_sharp_want; /* the choice asked for: 0 Soft, 1 Normal, 2 Sharp */
int          g_up_sharp_now;  /* and in use */
float up_weight(void) { return nv2a_up_sharp_weight(g_up_sharp_now); }

/*
 * Edge strength (nv2a_upscale.h): Super-xBR's edge strength for all three
 * rows' copies, from the window's upscale_edge_strength= setting, Normal
 * unless set otherwise (NV2A_UP_EDGE_DEFAULT), taken at the next flip as
 * the rows are.
 */
volatile int g_up_edge_want; /* the choice asked for: 0 Soft, 1 Normal, 2 Strong */
int          g_up_edge_now;  /* and in use */
float up_edge(void) { return nv2a_up_edge_strength(g_up_edge_now); }

/*
 * Cleanup (nv2a_upscale.h): what is done to a texture before any row's copy
 * of it is made, from the window's upscale_deblock= and upscale_dedither=
 * settings, both off unless set otherwise (NV2A_UP_CLEAN_DEFAULT), taken at
 * the next flip as the rows are.
 */
volatile unsigned g_up_clean_want; /* the ticks: NV2A_UP_DEBLOCK, NV2A_UP_DEDITHER */
unsigned          g_up_clean_now;  /* and in use */

/* The cleanup the copy of the texture in cache slot k is made with, as its
 * format takes the ticks in use (nv2a_up_clean_of), into *c. */
const Nv2aUpClean *up_clean(uint32_t k, Nv2aUpClean *c)
{
    nv2a_up_clean_of(g_up_clean_now, nv2a_gl_tcache[k].format, c);
    return c;
}

/*
 * Display > HUD (nv2a_hud_scale.h): the HUD scale in tenths, from the
 * window's hudscale= setting, 1x unless set otherwise
 * (NV2A_HUD_TENTHS_DEFAULT); and Disable HUD, from hudoff=, off unless set.
 * Either can change while the game runs (the in-game menu), and the next HUD
 * piece drawn takes it. Photo mode hides the HUD as Disable HUD does while
 * it holds the world (port/photo_mode.h), without changing hudoff=.
 */
volatile int g_hud_tenths = NV2A_HUD_TENTHS_DEFAULT;
volatile int g_hud_off;
volatile int g_hud_held;

/* For the game side (port/overrides/widescreen.c): whether the HUD is drawn at
 * another size than its own, or not at all, so that its pieces are marked
 * at 4:3 too (port/widescreen_hud.h). */
int nv2a_hud_sized(void);
int nv2a_hud_sized(void) { return g_hud_off || g_hud_held || g_hud_tenths != NV2A_HUD_TENTHS_DEFAULT; }

/* For photo mode (port/photo_mode.c): the HUD hidden, as Disable HUD hides
 * it, while on. */
void nv2a_hud_hold(int on);
void nv2a_hud_hold(int on)
{
    g_hud_held = on != 0;
    recomp_log("  [HUD] HUD %s for photo mode\n", on ? "hidden" : "back");
}

/* ---- helpers ------------------------------------------------------------ */

int nv2a_gl_enabled(void)
{
    return sw_int(SW_RECOMP_GL) != 0;   /* on unless =0 */
}

int nv2a_gl_verbose(void)
{
    return sw_given(SW_RECOMP_GL_VERBOSE);
}

/* RECOMP_GL_VP_TRACE: log viewport register writes that change the value in
 * the slot, with the method address each arrived on. Printing every write
 * drowns in the thousands of identical ones a frame; printing only changes
 * gives the whole run's history in a few dozen lines, which is what
 * distinguishes "the title never set this" from "we mis-tracked the run". */
static int vp_trace(void)
{
    return sw_given(SW_RECOMP_GL_VP_TRACE);
}

int g_world_dump_pending;   /* set by nv2a_present() when a frame dump is taken */

uint32_t nv2a_gl_resolve(uint32_t off)
{
    extern uint32_t nv2a_dma_resolve(uint32_t) __attribute__((weak));
    if (sw_int(SW_RECOMP_GL_HEAP_FIRST) && off >= GL_HEAP_BASE && off < XBOX_CONTIG_SIZE)
        return off;
    if (nv2a_dma_resolve) return nv2a_dma_resolve(off);
    if (off < xbox_ContiguousAllocatedBytes()) return XBOX_CONTIG_BASE + off;
    return off;
}

const uint8_t *nv2a_gl_guest(uint32_t va)
{
    return (const uint8_t *)xbox_GetMemoryOffset() + va;
}

/* FNV-1a, 32 bits: its offset basis and its prime. The prime also joins one
 * hash to the next in the programs' keys and the viewport line's. */
#define FNV32_OFFSET 2166136261u

uint32_t nv2a_gl_fnv(const void *p, size_t n)
{
    const uint8_t *b = (const uint8_t *)p;
    uint32_t h = FNV32_OFFSET;
    while (n--) { h ^= *b++; h *= FNV32_PRIME; }
    return h;
}

/* ---- context ------------------------------------------------------------ */

#if defined(NV2A_GL_USE_SDL)
#ifndef GL_LOWER_LEFT
#  define GL_LOWER_LEFT      0x8CA1
#endif
#ifndef GL_ZERO_TO_ONE
#  define GL_ZERO_TO_ONE     0x935F
#endif
#ifndef GL_CLIP_DEPTH_MODE
#  define GL_CLIP_DEPTH_MODE 0x935D
#endif
/* glClipControl is core from OpenGL 4.5 (major * 10 + minor). */
#define REVZ_CORE_VERSION 45
void nv2a_gfx_gl_set_revz(int on);   /* nv2a_gfx_gl.c */
/* Reversed depth, wherever OpenGL has clip control.
 *
 * Clip control gives OpenGL the console's 0..w depth range, and the emitters
 * then count depth down from the far end rather than up from the near one,
 * so that the far end -- where this title layers its decals and menus a
 * step or two apart -- is where floats are finest (nv2a_vsh.c). The backend
 * turns its depth comparisons, clear, polygon offset and readback round to
 * match. Desktop OpenGL only, with 4.5 or ARB_clip_control; anywhere else
 * depth is as before, and the log says so. With it comes the precise
 * fixed-function depth (nv2a_vsh.c).
 * Before init and before any program is emitted: the shader cache's programs
 * are made with it. */
static void revz_start(void)
{
    typedef void (APIENTRY *ClipControlFn)(GLenum, GLenum);
    ClipControlFn fn = NULL;
    GLint maj = 0, min = 0, mode = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &maj);
    glGetIntegerv(GL_MINOR_VERSION, &min);
    if (maj * 10 + min >= REVZ_CORE_VERSION || SDL_GL_ExtensionSupported("GL_ARB_clip_control"))
        fn = (ClipControlFn)SDL_GL_GetProcAddress("glClipControl");
    if (fn) {
        fn(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
        glGetIntegerv(GL_CLIP_DEPTH_MODE, &mode);
    }
    if (mode != GL_ZERO_TO_ONE) {
        recomp_log("  [GL] reversed depth: not available on OpenGL %d.%d"
                " (no clip control); depth as usual\n", (int)maj, (int)min);
        return;
    }
    nv2a_gl_revz = 1;
    nv2a_glsl_set_revz(1);
    nv2a_gfx_gl_set_revz(1);
    recomp_log("  [GL] reversed depth: on, with clip control (0..w)\n");
    nv2a_glsl_set_precz(1);
    recomp_log("  [GL] precise depth: on, fixed-function depth worked out in double\n");
}
#endif

/* Everything that is the same whichever way the context was obtained. */
static int gl_init_common(uint32_t w, uint32_t h)
{
    (void)w; (void)h;
    /* Through the see-through fix's wrapper (nv2a_seethru.h), which holds
     * see-through pixels back to the end of their pass. */
    G = nv2a_seethru_wrap(nv2a_gfx_gl());
    g_is_gl = 1;
#if defined(NV2A_GL_USE_SDL)
    revz_start();
#endif
    return G->init();
}

#if defined(NV2A_GL_USE_SDL)

static int gl_init(uint32_t w, uint32_t h)
{
    int minimized;
    /* A real window, sized to the guest surface. The frame is still built in
     * an FBO exactly as the headless path builds it -- what the window adds
     * is somewhere to show it and, on a machine with a GPU, a driver worth
     * rendering with. */
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        recomp_log("  [GL] SDL_Init failed: %s\n", SDL_GetError());
        return 0;
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK,
                        SDL_GL_CONTEXT_PROFILE_CORE);
    /* Forward-compatible: nothing deprecated in the context. macOS gave 3.3
     * core only when asked this way (2.1 otherwise, and no shader compiled),
     * and every driver the game runs on since has been asked the same. */
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS,
                        SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);

    /* The window is not the game's resolution: the game draws 640x480, the
     * renderer works at Display > Resolution's lines (gl_lines), and the window
     * is whatever size the player makes it -- each frame is fitted into it
     * (sdl_present). It opens at 1280x960, or the wide shape at that height
     * when widescreen is on, shrunk to fit the screen. Match screen's shape
     * is the first display's until the window is on one (sdl_wide_display). */
    {
        int ww = 1280, wh = 960;
        Uint32 flags = SDL_WINDOW_OPENGL | SDL_WINDOW_ALLOW_HIGHDPI | SDL_WINDOW_RESIZABLE;
        SDL_Rect usable;
        const char *e;
        SDL_DisplayMode dm;
        (void)w; (void)h;
        if (SDL_GetDesktopDisplayMode(0, &dm) == 0) nv2a_set_wide_display(dm.w, dm.h);
        if (nv2a_widescreen()) ww = (int)((float)wh * nv2a_wide_aspect() + 0.5f);
        if (SDL_GetDisplayUsableBounds(0, &usable) == 0 && usable.h > 0 && usable.w > 0) {
            int maxh = usable.h * 9 / 10, maxw = usable.w * 9 / 10;
            if (wh > maxh) { ww = ww * maxh / wh; wh = maxh; }
            if (ww > maxw) { wh = wh * maxw / ww; ww = maxw; }
        }
        if ((e = sw_text(SW_RECOMP_WINDOW_W)) && atoi(e) >= 320) ww = atoi(e);
        if ((e = sw_text(SW_RECOMP_WINDOW_H)) && atoi(e) >= 240) wh = atoi(e);
        /* Minimized, with RECOMP_MINIMIZED: the launchers' --minimized, or a
         * restart while the window was (sdl_restart). A window for this
         * start, made hidden and then shown minimized (sdl_show_minimized):
         * full screen as kept is left for the next. Otherwise full screen as
         * the player last left it (sdl_choose_fullscreen), and full screen
         * until they choose, unless RECOMP_FULLSCREEN says otherwise: the
         * launchers' --fullscreen, or a restart's (sdl_restart). */
        minimized = (e = sw_text(SW_RECOMP_MINIMIZED)) && atoi(e);
        if (minimized)
            flags |= SDL_WINDOW_HIDDEN;
        else if ((e = sw_text(SW_RECOMP_FULLSCREEN)) && *e ? atoi(e) : sdl_cfg_get("fullscreen", SDL_CFG_FULLSCREEN_DEFAULT))
            flags |= SDL_WINDOW_FULLSCREEN_DESKTOP;
        nv2a_gl_window = SDL_CreateWindow("JSRF-PC",
                                    SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                    ww, wh, flags);
        if (nv2a_gl_window && minimized) sdl_show_minimized();
    }
    if (!nv2a_gl_window) {
        recomp_log("  [GL] SDL_CreateWindow failed: %s\n", SDL_GetError());
        return 0;
    }
    SDL_SetWindowMinimumSize(nv2a_gl_window, 320, 240);
    g_sdl_ctx = SDL_GL_CreateContext(nv2a_gl_window);
    if (!g_sdl_ctx) {
        recomp_log("  [GL] no 3.3 core context: %s\n", SDL_GetError());
        return 0;
    }
    SDL_GL_MakeCurrent(nv2a_gl_window, g_sdl_ctx);
    /* No waiting for the display's refresh by default: the frame is paced
     * by the emulated vblank (RECOMP_FPS), and the swap happens on the
     * thread that runs the GPU. RECOMP_VSYNC=1 asks for it anyway. */
    { const char *v = sw_text(SW_RECOMP_VSYNC);
      SDL_GL_SetSwapInterval(v && atoi(v) ? 1 : 0); }
    /* The input latency log places each flip by its command's address. */
    if (nv2a_lat_on()) nv2a_pb_scan_keep_at(1);
    /* Or, on Windows, a presenter thread swaps in step with the display. */
    pres_start();
#if defined(NV2A_DISPLAY_CLOCK)
    /* Or, on Linux, frame_pace hands frames over in step with the display's
     * refreshes as the kernel counts them (nv2a_display_clock.c). */
    if (nv2a_presenter != 1) {
        SDL_DisplayMode mode;
        nv2a_dclock_open(SDL_GetWindowDisplayMode(nv2a_gl_window, &mode) == 0 ? mode.refresh_rate : 0);
    }
#endif
    if (SDL_GetWindowFlags(nv2a_gl_window) & SDL_WINDOW_FULLSCREEN_DESKTOP)
        SDL_ShowCursor(SDL_DISABLE);
    { char shape[48];
      if (nv2a_widescreen())
          snprintf(shape, sizeof shape, "%s (%.3f:1)", nv2a_wide_shape_names[nv2a_wide_shape()],
                   (double)nv2a_wide_aspect());
      else
          snprintf(shape, sizeof shape, "4:3");
      recomp_log("  [WIN] SDL window (%s video), %s%s%s\n", SDL_GetCurrentVideoDriver(), shape,
              (SDL_GetWindowFlags(nv2a_gl_window) & SDL_WINDOW_FULLSCREEN_DESKTOP) ? ", full screen" : "",
              minimized ? ", minimized (RECOMP_MINIMIZED)" : ""); }

    recomp_log("  [GL] %s | %s | GLSL %s\n",
            (const char *)glGetString(GL_VERSION),
            (const char *)glGetString(GL_RENDERER),
            (const char *)glGetString(GL_SHADING_LANGUAGE_VERSION));
#if defined(XBOXRECOMP_MENU)
    {   /* File > About's graphics card and OpenGL, kept for the life of the window. */
        static char about_gpu[160], about_gl[160];
        snprintf(about_gpu, sizeof about_gpu, "%s", (const char *)glGetString(GL_RENDERER));
        snprintf(about_gl, sizeof about_gl, "%s", (const char *)glGetString(GL_VERSION));
        if (xbox_MenuInit(nv2a_gl_window, g_sdl_ctx, about_gpu, about_gl)) sdl_menu_display();
    }
#endif

    return gl_init_common(w, h);
}

/* ---- the SDL window: settings, keyboard, presenting, events --------------
 *
 * The frame fitted into a resizable window, the keyboard as a pad, full
 * screen, and Widescreen with its choice remembered. All of it on
 * the thread that created the window, which is the one that presents. */

int  nv2a_widescreen(void);
int  nv2a_wide_scene(void);
float nv2a_wide_aspect(void);

_Static_assert(NV_MOUSE_BUTTONS == SDL_BUTTON_X2 - SDL_BUTTON_LEFT + 1, "the mouse's buttons are SDL's");

/* For the input latency log (nv2a_latency.h): when the window's events were
 * last pumped and the time before that (sdl_pump), and as each key or mouse
 * button went down, those two: when SDL had it, and the pump it came in
 * after. */
volatile double g_sdl_pump_at, g_sdl_pump_before;

#else

static int gl_init(uint32_t w, uint32_t h)
{
    static const EGLint cfga[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_DEPTH_SIZE, 24, EGL_NONE
    };
    static const EGLint pba[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE };
    static const EGLint ctxa[] = {
        EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 3,
        EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT,
        EGL_NONE
    };
    EGLConfig cfg;
    EGLint n, maj, min;

    g_dpy = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA,
                                  EGL_DEFAULT_DISPLAY, NULL);
    if (g_dpy == EGL_NO_DISPLAY || !eglInitialize(g_dpy, &maj, &min)) {
        recomp_log("  [GL] no EGL display; GL backend disabled\n");
        return 0;
    }
    eglBindAPI(EGL_OPENGL_API);
    if (!eglChooseConfig(g_dpy, cfga, &cfg, 1, &n) || n < 1) {
        recomp_log("  [GL] no usable EGL config\n");
        return 0;
    }
    g_egl_surf = eglCreatePbufferSurface(g_dpy, cfg, pba);
    g_ctx  = eglCreateContext(g_dpy, cfg, EGL_NO_CONTEXT, ctxa);
    if (g_ctx == EGL_NO_CONTEXT) {
        recomp_log("  [GL] cannot create a 3.3 core context (0x%x)\n",
                eglGetError());
        return 0;
    }
    eglMakeCurrent(g_dpy, g_egl_surf, g_egl_surf, g_ctx);

    recomp_log("  [GL] %s | %s | GLSL %s\n",
            (const char *)glGetString(GL_VERSION),
            (const char *)glGetString(GL_RENDERER),
            (const char *)glGetString(GL_SHADING_LANGUAGE_VERSION));

    return gl_init_common(w, h);
}

#endif /* NV2A_GL_USE_SDL */


struct Nv2aDrawRing nv2a_gl_ring[DRAW_RING];
uint32_t nv2a_gl_ring_n;

/* ---- internal resolution (gl_lines) -------------------------------------- */

/* The lines a choice gives on the display the window is on now: Match
 * screen's is its height, which the window says (nv2a_set_wide_display). */
uint32_t res_lines(int choice)
{
    return nv2a_scale_lines(choice, g_wide_disp_h);
}

/* The resolution from the start: the window's resolution= or scale= from
 * before it (sdl_res_pref), else the engine's default, Match screen
 * (NV2A_SCALE_DEFAULT). */
static void res_start(void)
{
    const char *from = "the engine's default";
    int c = NV2A_SCALE_DEFAULT;
#if defined(NV2A_GL_USE_SDL)
    c = sdl_res_pref(&from);
#endif
    g_res_want = g_res_now = c;
    g_res_lines = res_lines(c);
    recomp_log("  [GL] resolution: %s (%u lines) from %s\n", nv2a_scale_names[c],
            (unsigned)g_res_lines, from);
}

/* A choice asked for (Display > Resolution, F9's box, File > Presets), or
 * Match screen's display a new height: taken at the flip, between frames and
 * before this one is shown, as a new count of samples is (msaa_take). Every
 * target the title has drawn into is resized to its raster at the new lines,
 * with what it holds (the backend's target_resize), so nothing is lost: the
 * frame shown now is the last one, rescaled, and the next is drawn at the
 * new size. Where the device won't have a target's new size, the choice in
 * use stays: the targets already resized go back, and the choice asked for
 * is put back, so the menu and F9 show the one in use. A backend with no
 * target_resize has each target made again at its next bind instead
 * (surface_bind), empty until the title draws it. */
void res_take(void)
{
    /* Match screen's new height, refused: not asked again each flip. */
    static int refused = -1;
    static uint32_t refused_lines;
    int want = g_res_want, was = g_res_now, i, bad = -1;
    uint32_t lines, was_lines = gl_lines(), fw, fh;
    uint32_t pw[SURF_CACHE], ph[SURF_CACHE];
    float shape;
    if (want < 0 || want >= NV2A_SCALE_CHOICES) return;
    lines = res_lines(want);
    if (want == was && (lines == was_lines || (want == refused && lines == refused_lines))) return;
    for (i = 0; i < SURF_CACHE; i++) {
        pw[i] = nv2a_gl_surf[i].pw; ph[i] = nv2a_gl_surf[i].ph;
        if (!nv2a_gl_surf[i].used || !nv2a_gl_surf[i].rt) continue;
        nv2a_wide_raster(nv2a_gl_surf[i].w, nv2a_gl_surf[i].h, lines, nv2a_gl_surf[i].shape, &pw[i], &ph[i], &shape);
        if (!G->target_resize || (pw[i] == nv2a_gl_surf[i].pw && ph[i] == nv2a_gl_surf[i].ph)) continue;
        if (!G->target_resize(nv2a_gl_surf[i].rt, pw[i], ph[i])) { bad = i; break; }
    }
    if (bad >= 0) {
        recomp_log("  [GL] resolution: the device refused %s (%u lines) for surface %08X "
                "at %ux%u; %s stays\n", nv2a_scale_names[want], (unsigned)lines,
                nv2a_gl_surf[bad].offset, (unsigned)pw[bad], (unsigned)ph[bad], nv2a_scale_names[was]);
        for (i = 0; i < bad; i++) {
            if (!nv2a_gl_surf[i].used || !nv2a_gl_surf[i].rt || (pw[i] == nv2a_gl_surf[i].pw && ph[i] == nv2a_gl_surf[i].ph))
                continue;
            /* One that won't go back keeps its new size, which its next
             * bind finds isn't the raster it wants, and makes again. */
            if (!G->target_resize(nv2a_gl_surf[i].rt, nv2a_gl_surf[i].pw, nv2a_gl_surf[i].ph)) {
                nv2a_gl_surf[i].pw = pw[i]; nv2a_gl_surf[i].ph = ph[i];
            }
        }
        refused = want; refused_lines = lines;
        if (want != was && g_res_want == want) {
            g_res_want = was;
#if defined(NV2A_GL_USE_SDL)
            sdl_cfg_put(SDL_CFG_RES, nv2a_scale_key(was));     /* and kept so */
#endif
        }
        return;
    }
    for (i = 0; i < SURF_CACHE; i++)
        if (nv2a_gl_surf[i].used && nv2a_gl_surf[i].rt && G->target_resize) { nv2a_gl_surf[i].pw = pw[i]; nv2a_gl_surf[i].ph = ph[i]; }
    if (g_cur_surf >= 0 && nv2a_gl_surf[g_cur_surf].used) {
        g_fbo_pw = nv2a_gl_surf[g_cur_surf].pw; g_fbo_ph = nv2a_gl_surf[g_cur_surf].ph;
    }
    g_res_now = want;
    g_res_lines = lines;
    refused = -1;
    nv2a_wide_raster(NV2A_SCALE_FRAME_W, NV2A_SCALE_FRAME_H, lines,
                     nv2a_wide_scene() ? nv2a_wide_aspect() : 0.0f, &fw, &fh, &shape);
    recomp_log("  [GL] resolution: %s (%ux%u) from present %u (was %s, %u lines)%s\n",
            nv2a_scale_names[want], (unsigned)fw, (unsigned)fh, S.flips, nv2a_scale_names[was],
            (unsigned)was_lines, G->target_resize ? "" : "; targets made again as bound");
}

uint32_t g_prompt_mark[NV2A_PROMPT_MARK_WORDS];
struct Nv2aPromptLine g_prompt_line;

/* ---- clear and present -------------------------------------------------- */

static void do_clear(uint32_t param)
{
    unsigned mask = 0;
    float rgba[4] = { 0, 0, 0, 1 };
    float depth = 1.0f;
    uint32_t rect[4], *rectp = NULL;

    if (!nv2a_gl_ready) return;
    surface_sync();

    /* A clear that covers the surface ends the previous frame.
     *
     * Which flip method a title uses to mark the end of a frame varies -- some
     * stall at the end, some at the start of the next one -- so keying the
     * capture to FLIP_STALL alone loses the frame on any title that stalls
     * first and then clears. The clear itself is unambiguous: whatever was on
     * the surface a moment ago was the finished frame, and this is the last
     * instant it exists. Capture it, then wipe. */
    if ((param & 0xF0) && S.since_present) {
        nv2a_pace_fliplog("clear");
        /* Not a displayed frame, unless this title never stalls -- see the
         * note on S.seen_flip_stall. */
        nv2a_present(!S.seen_flip_stall);
        S.since_present = 0;
    }
    if (param & 0xF0) {
        float a, r, g, b;
        /*
         * The clear value is in the SURFACE's format, not in ARGB8888.
         *
         * JSRF renders into a 16-bit R5G6B5 surface, and clears it to white
         * by writing 0x0000FFFF -- sixteen bits of white in the low half.
         * Read as ARGB8888 that is (0, 255, 255): cyan. The Smilebit logo
         * screen, which is white on the console, came out on a cyan field,
         * and every fade from it scaled that cyan rather than white.
         *
         * Nothing about it looks like a bug in the frame: a solid, smooth,
         * correctly-fading colour is exactly what a working clear produces.
         */
        switch (S.surf_format & 0xF) {
        case 1: case 2: {          /* X1R5G5B5 -- 5 bits each, no alpha */
            uint32_t v = S.clear_color & 0xFFFFu;
            r = ((v >> 10) & 0x1F) / 31.0f;
            g = ((v >> 5)  & 0x1F) / 31.0f;
            b = ( v        & 0x1F) / 31.0f;
            a = 1.0f;
            break;
        }
        case 3: {                  /* R5G6B5 -- green gets the spare bit */
            uint32_t v = S.clear_color & 0xFFFFu;
            r = ((v >> 11) & 0x1F) / 31.0f;
            g = ((v >> 5)  & 0x3F) / 63.0f;
            b = ( v        & 0x1F) / 31.0f;
            a = 1.0f;
            break;
        }
        default:                   /* the 32-bit formats */
            a = ((S.clear_color >> 24) & 0xFF) / 255.0f;
            r = ((S.clear_color >> 16) & 0xFF) / 255.0f;
            g = ((S.clear_color >> 8)  & 0xFF) / 255.0f;
            b = ( S.clear_color        & 0xFF) / 255.0f;
            break;
        }
        rgba[0] = r; rgba[1] = g; rgba[2] = b; rgba[3] = a;
        mask |= 1u;
    }
    if (param & 0x01) {
        /* Z is the top 24 bits of the combined z/stencil clear value. */
        depth = (float)((double)(S.clear_zstencil >> 8) / 16777215.0);
        mask |= 2u;
    }
    /* NV097_CLEAR_SURFACE_STENCIL, bit 1, is its own request: this used to
     * clear depth for it too, so a stencil-only clear wiped the depth. */
    if (param & 0x02)
        mask |= 4u;
    if (!mask) return;

    /* A clear is bounded by the clear rectangle, not by the surface -- the
     * device applies it. An empty rectangle means the whole surface, which
     * the interface spells as no rectangle at all. In raster pixels: the
     * title's own, times the internal resolution (nv2a_gl_raster_x,
     * nv2a_gl_raster_y).
     *
     * The rectangle's far corner is INCLUSIVE, as the console has it (xemu
     * clears xmax - xmin + 1 pixels): this title clears 0..639 x 0..479.
     * Taken as exclusive, the last column and the last row were never
     * cleared and kept whatever the target was made with -- the "1-pixel
     * dark line along the right edge" (and the bottom one, less seen). */
    if (S.clear_x1 > S.clear_x0 && S.clear_y1 > S.clear_y0) {
        rect[0] = nv2a_gl_raster_x(S.clear_x0);     rect[1] = nv2a_gl_raster_y(S.clear_y0);
        rect[2] = nv2a_gl_raster_x(S.clear_x1 + 1); rect[3] = nv2a_gl_raster_y(S.clear_y1 + 1);
        rectp = rect;
    }
    if (!g_surf_lost) {
        G->clear(mask, rgba, depth, S.clear_zstencil & 0xFFu, rectp);
        /* The see-through fix keeps what is drawn over the finished
         * picture, after a later depth clear, as it is (nv2a_seethru.h). */
        if (mask & 2u) nv2a_seethru_depth_clear(S.color_offset, S.frames);
    }
    up_over_clear((mask & 1u) != 0, (mask & 2u) != 0);
    S.clears++;
}

/* ---- the state machine -------------------------------------------------- */


/*
 * A batch ends where the geometry's state changes, not only where Begin/End
 * does -- and that means the vertex ARRAYS as much as the constants.
 *
 * The console runs vertices through the transform as they arrive. Writing a
 * vertex program constant between two DRAW_ARRAYS inside one Begin/End is
 * therefore legal and meaningful: the ranges before the write are
 * transformed by the old matrix and the ranges after by the new one. That is
 * how this title puts many objects on screen inside one primitive block --
 * one upload and one range per object.
 *
 * This renderer buffered the whole block and drew it once, with whatever the
 * constants happened to be at the end. Every object in the block therefore
 * got the LAST object's matrix. The last one lands correctly and the rest
 * land wherever their neighbour was, which is not a wild error -- it is a
 * plausible position, a few metres out, which is exactly what "the people
 * and the buses are floating" looks like. Static world geometry is immune
 * because it shares one transform for the whole block, so the buildings and
 * the roads have been right all along, which is the split the player described.
 *
 * So: before new geometry joins a batch whose state has moved since the last
 * vertex arrived, draw what is already there. The check is at the geometry
 * end rather than at the write because a matrix is sixteen dwords and
 * splitting sixteen times per object would be its own bug.
 *
 * The constants turned out not to move mid-block in this title -- measured,
 * zero splits in two runs. The VERTEX ARRAYS are the real case, and the
 * evidence for them is much better than a hunch. SKINDBG catches draws whose
 * address register comes out at 943, or 662, or 80, when a bone index in
 * this title cannot exceed about twenty; the vertices that produce those
 * numbers decode to zeros or to bytes that are plainly not a unit normal,
 * while their neighbours a few source indices earlier decode perfectly.
 * That is an index reading past the end of the data it belongs to -- which
 * is what happens when the title re-points an array part way through a
 * block and every index in the block is then resolved against the last
 * pointer. The vertices belonging to the final chunk come out right and the
 * earlier ones read whatever lies past its end. A character whose vertices
 * pick a wrong bone matrix does not fall apart when they all pick the SAME
 * wrong one: it just moves, somewhere plausible, a few metres off. Which is
 * what a bus hanging in the air looks like.
 *
 * Strips and fans are not split: a strip's later triangles are built from
 * earlier vertices, so cutting one invents geometry that was never drawn.
 * Nothing observed here changes constants mid-strip, and a wrong picture is
 * worth less than a wrong picture that also disagrees with itself.
 */
static void ensure_ready(void);   /* defined just below */
static int gfx_init(uint32_t w, uint32_t h);

static void split_batch_if_state_moved(void)
{
    if (!S.consts_since_geom && !S.arrays_since_geom) return;
    { int by_array = S.arrays_since_geom;
      S.consts_since_geom = 0;
      S.arrays_since_geom = 0;
      if (!S.prim || (S.idx_count == 0 && S.inline_count == 0)) return;
      if (by_array) S.midbatch_array_splits++; }
    /* 5 = triangle strip, 6 = triangle fan, 2 = line strip, 3 = line loop,
     * 9 = quad strip, 10 = polygon: all carry state between primitives. */
    if (S.prim == 2 || S.prim == 3 || S.prim == 5 || S.prim == 6
     || S.prim == 9 || S.prim == 10) return;
    ensure_ready();
    do_draw();
    S.idx_count = 0;
    S.inline_count = 0;
    S.draw_count = 0;
    S.midbatch_splits++;
}

static void ensure_ready(void)
{
    if (nv2a_gl_ready || g_failed) return;
    if (!S.clip_w || !S.clip_h) return;      /* wait for a surface */
    if (!gfx_init(S.clip_w, S.clip_h)) { g_failed = 1; return; }
    nv2a_gl_ready = 1;
    surface_bind(S.color_offset, S.clip_w, S.clip_h);
    /* This thread on the P cores, with Developer > Performance > Use P cores
     * (port/pcores.c): once the context is made, so the driver's own
     * threads, which it starts, run anywhere. */
    { extern void pcores_thread(const char *who) __attribute__((weak));
      if (pcores_thread) pcores_thread("the renderer"); }
    /* And the one whose core the [HOST] line follows as the renderer's
     * (src/platform/host_info.h). */
    host_info_thread(HOST_THREAD_RENDERER);
}

/*
 * RECOMP_GL_METHVAL=<s>: which VALUES the title writes to a set of methods
 * this backend ignores or only half-handles -- texture coordinate generation
 * (0x03C0..0x03FC per stage S/T/R/Q), stencil (0x032C..0x0378), polygon
 * offset (0x0330..0x0338, 0x0384/0x0388), point sprites (0x0318/0x031C,
 * 0x043C) and the texgen planes (0x0840..0x093C) -- each distinct value
 * with a count, printed every s seconds. The counts alone (RECOMP_GL_UNHANDLED)
 * cannot say whether a feature is ever switched ON, and that is the question.
 */
static void methval_note(uint32_t method, uint32_t param)
{
    enum { NM = 96, NV = 6 };
    static int on = -1; static double every, next;
    static uint32_t meth[NM], val[NM][NV], cnt[NM][NV]; static int nm, nv[NM];
    int i, j;
    if (on < 0) { const char *v = sw_text(SW_RECOMP_GL_METHVAL);
                  on = v ? 1 : 0; every = v ? atof(v) : 0.0; if (every <= 0) every = 10.0;
                  next = mono_now() + every; }
    if (!on) return;
    if (!((method >= 0x0318 && method <= 0x0390) || (method >= 0x03C0 && method < 0x0400)
          || method == 0x043C || (method >= 0x0840 && method < 0x0940))) return;
    for (i = 0; i < nm; i++) if (meth[i] == method) break;
    if (i == nm) { if (nm >= NM) return; meth[nm++] = method; }
    for (j = 0; j < nv[i]; j++) if (val[i][j] == param) break;
    if (j == nv[i]) { if (nv[i] >= NV) j = NV - 1; else { val[i][j] = param; nv[i]++; } }
    cnt[i][j]++;
    if (mono_now() >= next) {
        next = mono_now() + every;
        recomp_log("[METHVAL] draw %u:", S.draws);
        for (i = 0; i < nm; i++) {
            recomp_log(" %04X{", meth[i]);
            for (j = 0; j < nv[i]; j++) recomp_log("%s%X:%u", j ? "," : "", val[i][j], cnt[i][j]);
            recomp_log("}");
        }
        recomp_log("\n");
    }
}

/* RECOMP_GL_METHTRACE=<from>-<to>: in the frames RECOMP_GL_DRAW_LOG follows,
 * every method between those draws of the frame (the vertex program and
 * constant uploads and the vertex data itself left out). */
static void methtrace_note(uint32_t method, uint32_t param)
{
    const char *v = sw_text(SW_RECOMP_GL_METHTRACE);
    long lo = -1, hi = -1;
    float f;
    if (v) { const char *d = strchr(v, '-'); lo = atol(v); hi = d ? atol(d + 1) : lo; }
    if (lo < 0 || g_draw_log_flip < 0) return;
    if ((long)S.flips < g_draw_log_flip || (long)S.flips >= g_draw_log_flip + 2) return;
    if ((long)S.since_present < lo || (long)S.since_present > hi) return;
    if ((method >= 0x0B00 && method < 0x0C00) || method == 0x1800 || method == 0x1808
        || method == 0x1818) return;
    memcpy(&f, &param, 4);
    recomp_log("[MT] f%u d%u %04X = %08X (%g)\n", S.flips, S.since_present, method, param, f);
}

/* The sizes of the windows of methods pb_kind takes whole, as the M_ list
 * gives them: methods are a word apart. */
#define PB_WORD             4
#define PB_CONST_WINDOW     (32 * PB_WORD)  /* the transform constants */
#define PB_MATRIX_BYTES     (16 * PB_WORD)  /* a matrix of 16 floats */
#define PB_TEX_STAGE_BYTES  0x40            /* a texture stage's methods */

/* RECOMP_GL_PROFILE: the pushbuffer walk outside the draws, by kind of
 * method.
 *
 * On the Ally X at 99th Street the walk outside the draws took more of a
 * frame than the draws did, a steady 25 ns or so for each of 250,000 to
 * 330,000 words a frame, and the profile could not say on what. Each kind is
 * counted, and one call of each kind in PB_KIND_EVERY is timed, net of the
 * draws and presents it sets off, and scaled up.
 *
 * A clock read costs about as much as a cheap method. Timing every call of
 * the rarer kinds read the clock four to nine million times a second in
 * Shibuya Terminal's crowd, a quarter to a third of the renderer thread's
 * time, which the profile then showed as the walk's own. So each timed
 * call's two reads, at the cost measured once, come off its own time and
 * the walk's, and the report gives them a figure of their own. */
static int pb_kind(uint32_t m)
{
    if (m == M_INLINE_ARRAY)                                     return PBK_INLINE;
    if ((m >= M_SET_TRANSFORM_CONSTANT && m < M_SET_TRANSFORM_CONSTANT + PB_CONST_WINDOW)
     || m == M_SET_TRANSFORM_CONSTANT_LD)                        return PBK_CONST;
    if (attr_method(m))                                          return PBK_ATTR;
    if (m >= M_ARRAY_ELEMENT16 && m < M_INLINE_ARRAY)            return PBK_INDEX;
    /* the projection matrix up to the end of the texture matrices */
    if (m >= M_SET_PROJECTION_MATRIX
     && m < M_SET_TEXTURE_MATRIX + NUM_STAGES * PB_MATRIX_BYTES) return PBK_MATRIX;
    if (m >= M_SET_VERTEX_ARRAY_OFFSET
     && m < M_SET_VERTEX_ARRAY_FORMAT + NUM_ATTRS * PB_WORD)     return PBK_ARRAYS;
    if (m == M_SET_BEGIN_END)                                    return PBK_BEGIN;
    if ((m >= M_SET_TRANSFORM_PROGRAM && m < M_SET_TRANSFORM_CONSTANT)
     || (m >= M_SET_TRANSFORM_EXEC_MODE && m <= M_SET_TRANSFORM_PROGRAM_ST))
        return PBK_PROG;
    if (m >= M_SET_TEXTURE_OFFSET && m < M_SET_TEXTURE_OFFSET + NUM_STAGES * PB_TEX_STAGE_BYTES)
        return PBK_TEX;
    /* SET_SURFACE_CLIP_HORIZONTAL up to the zeta offset, and the clears */
    if ((m >= M_SET_SURFACE_CLIP_H && m <= M_SET_SURFACE_ZETA_OFFSET)
     || (m >= M_SET_ZSTENCIL_CLEAR_VALUE && m <= M_SET_CLEAR_RECT_V)) return PBK_SURFACE;
    /* the no-operation (software methods) and the flips, and the fences */
    if ((m >= M_NO_OPERATION && m <= M_FLIP_STALL)
     || m == M_SET_SEMAPHORE_OFFSET || m == M_BACK_END_WRITE_SEMAPHORE_RELEASE)
        return PBK_FLIP;
    return PBK_OTHER;
}

static void gl_method(uint32_t method, uint32_t param);
static void gl_run(uint32_t method, const uint32_t *p, uint32_t n);

#define PB_CLOCK_READS 1000     /* the clock reads pb_clock_cost averages */
static double pb_clock_cost(void)
{
    static double cost = -1.0;
    if (cost < 0.0) {
        double t0 = prof_now(), t = t0;
        int i;
        for (i = 0; i < PB_CLOCK_READS; i++) t = prof_now();
        cost = (t - t0) / PB_CLOCK_READS;
    }
    return cost;
}

/* One method, or a run of index words (gl_run), which is counted by its
 * words and timed as one call. */
static void pb_kind_method(uint32_t method, const uint32_t *p, uint32_t n)
{
    static unsigned skip[PB_KINDS];
    int k = pb_kind(method);
    double cost, nested, t0;
    nv2a_prof.pbk_words[k] += n;
    if (++skip[k] < PB_KIND_EVERY) { gl_run(method, p, n); return; }
    skip[k] = 0;
    cost = pb_clock_cost();
    nested = nv2a_prof.whole_draw + nv2a_prof.present + nv2a_prof.pace;
    t0 = prof_now();
    gl_run(method, p, n);
    nv2a_prof.pbk_t[k] += PB_KIND_EVERY * (prof_now() - t0 - cost
                       - (nv2a_prof.whole_draw + nv2a_prof.present + nv2a_prof.pace - nested));
    nv2a_prof.pbk_clock += 2 * cost;
}

void nv2a_gl_method(uint32_t method, uint32_t param)
{
    if (PROF_ON()) pb_kind_method(method, &param, 1);
    else           gl_method(method, param);
}

void nv2a_gl_indices(uint32_t method, const uint32_t *p, uint32_t n)
{
    if (PROF_ON()) pb_kind_method(method, p, n);
    else           gl_run(method, p, n);
}

/*
 * A run of index words in one call.
 *
 * In 99th Street the walk reads about 13 million words a second, and 55% of
 * them are indices: ARRAY_ELEMENT16 or 32, one method written
 * non-incrementing with up to 2047 words. Each word went through three calls
 * and every check gl_method makes ahead of its switch, to land in S.idx.
 *
 * The first word still goes through gl_method, which starts the batch, or
 * draws what it holds if a constant or an array moved since. The rest are
 * appended here as gl_method would append them, dropped the same way once
 * S.idx is full. Nothing gl_method checks can change between two words of
 * one run: only another method moves a constant or an array, and the
 * per-method logs (methval_note, methtrace_note) skip the index methods.
 */
static void gl_run(uint32_t method, const uint32_t *p, uint32_t n)
{
    uint32_t room, i;
    gl_method(method, p[0]);
    if (n < 2 || !nv2a_gl_enabled() || g_failed) return;
    p++;
    n--;
    if (method == M_ARRAY_ELEMENT16) {
        room = (MAX_INDICES - S.idx_count) / 2;     /* two indices a word */
        if (n > room) n = room;
        for (i = 0; i < n; i++) {
            S.idx[S.idx_count++] = p[i] & 0xFFFF;
            S.idx[S.idx_count++] = p[i] >> 16;
        }
    } else if (method == M_ARRAY_ELEMENT32) {
        room = MAX_INDICES - S.idx_count;
        if (n > room) n = room;
        memcpy(&S.idx[S.idx_count], p, n * sizeof *p);
        S.idx_count += n;
    }
}

static void gl_method(uint32_t method, uint32_t param)
{
    if (!nv2a_gl_enabled() || g_failed) return;
    methval_note(method, param);
    methtrace_note(method, param);

    if (!S.const_attr_init) {
        int i;
        S.const_attr_init = 1;
        for (i = 0; i < NUM_ATTRS; i++) {
            S.const_attr[i][0] = S.const_attr[i][1] = S.const_attr[i][2] = 0.0f;
            S.const_attr[i][3] = 1.0f;
        }
        /* Diffuse and specular latch to white, which is what an untextured
         * surface with no colour stream is meant to come out as. */
        S.const_attr[3][0] = S.const_attr[3][1] = S.const_attr[3][2] = 1.0f;
        S.const_attr[4][0] = S.const_attr[4][1] = S.const_attr[4][2] = 1.0f;
        memcpy(S.const_set, S.const_attr, sizeof S.const_set);
    }

    /* Ranged methods first: they are the ones a title spends its bandwidth on. */
    /* Both of these arrive as a run of dwords, and which component each dword
     * belongs to must be counted rather than derived from the method address.
     *
     * The pushbuffer has two ways to send a run: incrementing, where the
     * method advances with each dword, and non-incrementing, where every dword
     * arrives at the same address. Deriving the component from the address
     * works for the first and silently drops all but one dword in four for the
     * second -- and the XDK uses non-incrementing writes for exactly the
     * constants a title never re-uploads, including the viewport scale and
     * offset the vertex program multiplies by. The result is a program that
     * multiplies every position by zero, which draws nothing at all and looks
     * like the whole renderer being broken. */
    if (method >= M_SET_TRANSFORM_PROGRAM && method <= M_SET_TRANSFORM_PROGRAM + 0x7C) {
        if (S.prog_load < NV2A_VSH_MAX_INSNS) {
            S.prog[S.prog_load * 4 + S.prog_sub] = param;
            g_vsh_gen++;
        }
        if (++S.prog_sub == 4) { S.prog_sub = 0; S.prog_load++; S.prog_dirty = 1; }
        return;
    }
    if (method >= M_SET_TRANSFORM_CONSTANT && method <= M_SET_TRANSFORM_CONSTANT + 0x7C) {
        /* RECOMP_GL_WATCH_CONST=<n>: report every write to one constant.
         * A program that reads a constant the title never writes is either a
         * capture bug or a genuinely absent upload, and only watching the
         * slot separates the two. */
        { const char *w = sw_text(SW_RECOMP_GL_WATCH_CONST);
          const int wc = w ? atoi(w) : -1;
          if (wc >= 0 && (int)S.const_load == wc) {
              static int n;
              float fv; memcpy(&fv, &param, 4);
              if (n++ < 40)
                  recomp_log("  [GL] c[%d].%u <- %08X (%.4f)\n",
                          wc, S.const_sub, param, fv);
          } }
        /* RECOMP_GL_CONST_OWNER=1: who writes which constant slot.
         *
         * The fixed-function matrices are mirrored into the low end of this
         * same file, because that is where the hardware puts them. That is
         * only safe if the title's own vertex programs never read from there,
         * and D3D8 says they do not -- an application's c[0] is file index 96.
         * If this title writes below 96, every fixed-function draw is
         * overwriting something one of its programs is about to read, and its
         * characters would transform with the road's matrix. Counting who
         * writes where settles it. */
        { static unsigned char who[NV2A_VSH_NUM_CONSTS];
          static int reported;
          if (sw_given(SW_RECOMP_GL_CONST_OWNER) && S.const_load < NV2A_VSH_NUM_CONSTS) {
              who[S.const_load] |= 1;              /* written by the title */
              if (++reported % 200000 == 0) {
                  int k, lo = -1, hi = -1, n = 0;
                  for (k = 0; k < NV2A_VSH_NUM_CONSTS; k++)
                      if (who[k] & 1) { if (lo < 0) lo = k; hi = k; n++; }
                  recomp_log("  [CONST] the title writes %d slots, "
                          "c[%d]..c[%d]; the fixed-function mirror writes "
                          "c[0..3] (composite), c[8/16/24/32] (model-view), "
                          "c[58,59] (viewport), c[68..83] (texture)\n",
                          n, lo, hi);
                  { int clash = 0;
                    for (k = 0; k < 4; k++)  clash |= who[k] & 1;
                    for (k = 8; k <= 32; k += 8) clash |= who[k] & 1;
                    for (k = 68; k < 84; k++) clash |= who[k] & 1;
                    recomp_log("  [CONST] collision with the mirror: %s\n",
                            clash ? "YES -- the mirror is destroying the "
                                    "title's own constants"
                                  : "no"); }
              }
          } }
        if (S.const_load < NV2A_VSH_NUM_CONSTS
            && memcmp(&S.u.c[S.const_load][S.const_sub], &param, 4) != 0) {
            memcpy(&S.u.c[S.const_load][S.const_sub], &param, 4);
            const_changed(S.const_load);
        }
        if (++S.const_sub == 4) { S.const_sub = 0; S.const_load++; }
        S.consts_dirty = 1;
        S.consts_since_geom = 1;
        return;
    }
    if (method >= M_SET_FOG_PARAMS && method < M_SET_FOG_PARAMS + 12) {
        memcpy(&S.fog_params[(method - M_SET_FOG_PARAMS) / 4], &param, 4);
        return;
    }
    if (method >= M_SET_FOG_PLANE && method < M_SET_FOG_PLANE + 16) {
        memcpy(&S.fog_plane[(method - M_SET_FOG_PLANE) / 4], &param, 4);
        return;
    }
    if (method >= M_SET_WINDOW_CLIP_HORZ && method < M_SET_WINDOW_CLIP_HORZ + 32) {
        S.wclip_h[(method - M_SET_WINDOW_CLIP_HORZ) / 4] = param;
        S.wclip_valid = 1; return;
    }
    if (method >= M_SET_WINDOW_CLIP_VERT && method < M_SET_WINDOW_CLIP_VERT + 32) {
        S.wclip_v[(method - M_SET_WINDOW_CLIP_VERT) / 4] = param;
        S.wclip_valid = 1; return;
    }
    if (method >= M_SET_COMBINER_ALPHA_ICW && method < M_SET_COMBINER_ALPHA_ICW + 32) {
        S.psh.alpha_icw[(method - M_SET_COMBINER_ALPHA_ICW) / 4] = param; return;
    }
    if (method >= M_SET_COMBINER_FACTOR0 && method < M_SET_COMBINER_FACTOR0 + 32) {
        S.psh.c0[(method - M_SET_COMBINER_FACTOR0) / 4] = param; return;
    }
    if (method >= M_SET_COMBINER_FACTOR1 && method < M_SET_COMBINER_FACTOR1 + 32) {
        S.psh.c1[(method - M_SET_COMBINER_FACTOR1) / 4] = param; return;
    }
    if (method >= M_SET_COMBINER_ALPHA_OCW && method < M_SET_COMBINER_ALPHA_OCW + 32) {
        S.psh.alpha_ocw[(method - M_SET_COMBINER_ALPHA_OCW) / 4] = param; return;
    }
    if (method >= M_SET_COMBINER_COLOR_ICW && method < M_SET_COMBINER_COLOR_ICW + 32) {
        S.psh.rgb_icw[(method - M_SET_COMBINER_COLOR_ICW) / 4] = param; return;
    }
    if (method >= M_SET_COMBINER_COLOR_OCW && method < M_SET_COMBINER_COLOR_OCW + 32) {
        S.psh.rgb_ocw[(method - M_SET_COMBINER_COLOR_OCW) / 4] = param; return;
    }
    /* The fixed-function matrices arrive by their own methods rather than
     * through the constant file, and the hardware mirrors them into fixed
     * constant slots -- the same arrangement as the viewport registers at 58
     * and 59, which is the one place this backend already had to learn.
     * Putting them where the hardware puts them means the fixed-function
     * shader reads its matrix exactly the way a translated program reads
     * anything else. */
    if (method >= M_SET_COMPOSITE_MATRIX && method < M_SET_COMPOSITE_MATRIX + 64) {
        uint32_t k = (method - M_SET_COMPOSITE_MATRIX) / 4;
        /* The shader transforms with dp4 against these four vectors, so they
         * have to be the matrix's columns. Whether the sixteen floats arrive
         * in that order or the other one is a property of the driver, not
         * something to be reasoned out from a convention -- RECOMP_GL_FF_T
         * swaps it, so both can be looked at rather than argued about. */
        const int tr = sw_given(SW_RECOMP_GL_FF_T);
        if (tr) memcpy(&S.u.ff_mat[k & 3][k / 4], &param, 4);
        else    memcpy(&S.u.ff_mat[k / 4][k & 3], &param, 4);
        S.ff_mats_dirty = 1;
        return;
    }
    if (method >= M_SET_MODEL_VIEW_MATRIX
     && method < M_SET_MODEL_VIEW_MATRIX + 4 * 64) {
        /* The four model-view matrices are not contiguous in the constant
         * file: each is followed by its own inverse, so they sit at 8, 16,
         * 24 and 32 with IMMAT0..3 in the gaps. The hardware blends between
         * them when skinning is on; the composite matrix alone is only the
         * rigid case. */
        /* Not written into the constant file -- the composite matrix covers
         * the transform, and zero of this title's fixed-function batches
         * enable skinning; writing them there was pure damage. Matrix 0 is
         * kept for the lighting, which needs eye-space positions. Stored as
         * sent, four groups of four, each the vector a component is dotted
         * with -- the composite matrix's own arrangement (xemu: no
         * transpose). */
        uint32_t k = (method - M_SET_MODEL_VIEW_MATRIX) / 4;
        if (k < 16) memcpy(&S.ff_mv[k / 4][k & 3], &param, 4);
        return;
    }
    if (method >= 0x0580 && method < 0x0580 + 4 * 64) {  /* NV097_SET_INVERSE_MODEL_VIEW_MATRIX */
        /* Its matrix 0 turns normals into eye space for the lighting:
         * tNormal = (normal, 0) against these, as xemu's vsh-ff does. */
        uint32_t k = (method - 0x0580) / 4;
        if (k < 16) memcpy(&S.ff_imv[k / 4][k & 3], &param, 4);
        return;
    }
    if (method >= M_SET_TEXTURE_MATRIX && method < M_SET_TEXTURE_MATRIX + 4 * 64) {
        uint32_t k = (method - M_SET_TEXTURE_MATRIX) / 4;   /* 0..63 */
        memcpy(&S.u.ff_texmat[(k / 16) * 4 + ((k / 4) & 3)][k & 3], &param, 4);
        S.ff_mats_dirty = 1;
        return;
    }
    if (method >= M_SET_TEXTURE_MATRIX_ENABLE
     && method < M_SET_TEXTURE_MATRIX_ENABLE + 16) {
        uint32_t i = (method - M_SET_TEXTURE_MATRIX_ENABLE) / 4;
        if (param) S.ff_texmat_enable |= 1u << i;
        else       S.ff_texmat_enable &= ~(1u << i);
        return;
    }
    if (method >= M_SET_TEXGEN_S && method < M_SET_TEXGEN_S + 0x40) {
        S.texgen[(method - M_SET_TEXGEN_S) >> 4][((method - M_SET_TEXGEN_S) >> 2) & 3] = param;
        return;
    }
    if (method >= M_SET_TEXGEN_PLANE_S && method < M_SET_TEXGEN_PLANE_S + 0x100) {
        uint32_t k = (method - M_SET_TEXGEN_PLANE_S) >> 2;   /* stage*16 + comp*4 + element */
        memcpy(&S.texgen_plane[k >> 2][k & 3], &param, 4);
        return;
    }
    if (method == M_SET_POINT_PARAMS_ENABLE) { S.point_params_enable = param; return; }
    if (method == M_SET_POINT_SMOOTH_ENABLE) { S.point_smooth_enable = param; return; }
    if (method == M_SET_POINT_SIZE)          { S.point_size = param; return; }
    if (method >= M_SET_POINT_PARAMS && method < M_SET_POINT_PARAMS + 32) {
        memcpy(&S.point_params[(method - M_SET_POINT_PARAMS) >> 2], &param, 4);
        return;
    }
    /* RECOMP_GL_INLINELOG=1: the named per-vertex constant methods
     * (NV097_SET_NORMAL3F 0x1530, _NORMAL3S 0x1540, _DIFFUSE_COLOR* 0x1550..,
     * _SPECULAR_COLOR* ...) -- which of them the title sends, with values. */
    if ((method >= 0x1500 && method < 0x1600 && (method < 0x1500 || method >= 0x1530))
        || method == 0x1890 || method == 0x1894 || method == 0x1908 || method == 0x1948
        || method == 0x1990 || method == 0x1994 || (method >= 0x1A20 && method < 0x1A30)) {
        /* (the inline vertex positions, 0x1500..0x152C, are left out) --
         * and every route to the normal's constant, attribute 2. */
        static int n;
        if (sw_given(SW_RECOMP_GL_INLINELOG) && n < 200) { float fv; memcpy(&fv, &param, 4); n++;
            recomp_log("[INLINE] m %04X = %08X (%g) at draw %u flip %u\n", method, param, fv, S.draws, S.flips); }
    }
    /* Every per-vertex attribute method: the attribute's current value, and
     * inside Begin/End the position's last component sends a vertex. */
    if (imm_method(method, param)) return;
    if (method >= M_SET_VERTEX_ARRAY_OFFSET && method < M_SET_VERTEX_ARRAY_OFFSET + 0x40) {
        uint32_t ai = (method - M_SET_VERTEX_ARRAY_OFFSET) / 4;
        if (S.attr[ai].offset != param) S.arrays_since_geom = 1;
        S.attr[ai].offset = param;
        return;
    }
    if (method >= M_SET_VERTEX_ARRAY_FORMAT && method < M_SET_VERTEX_ARRAY_FORMAT + 0x40) {
        Attr *a = &S.attr[(method - M_SET_VERTEX_ARRAY_FORMAT) / 4];
        if (a->raw != param) S.arrays_since_geom = 1;
        a->raw    = param;
        a->seen   = 1;
        a->type   = param & 0xF;
        a->size   = (param >> 4) & 0xF;
        /* STRIDE is 24 bits, not 8. A fat vertex -- position, normal, two
         * texture coordinate sets -- passes 255 bytes easily, and truncating
         * it makes every vertex after the first read from inside its
         * predecessor. */
        a->stride = (param >> 8) & 0xFFFFFF;
        return;
    }
    if (method >= M_SET_TEXTURE_OFFSET && method < M_SET_TEXTURE_OFFSET + NUM_STAGES * 0x40) {
        uint32_t stage = (method - M_SET_TEXTURE_OFFSET) / 0x40;
        uint32_t reg   = (method - M_SET_TEXTURE_OFFSET) % 0x40;
        TexStage *t = &S.tex[stage];
        switch (reg) {
        case 0x00: t->offset = param; break;
        case 0x04:
            t->format = param;
            t->color  = (param >> 8) & 0xFF;
            t->levels = (param >> 16) & 0xF;
            /* A swizzled or compressed texture carries its size as log2 in
             * the format register; a linear one gets it from IMAGE_RECT. */
            if (fmt_is_swz(t->color) || fmt_is_dxt(t->color)) {
                t->width  = 1u << ((param >> 20) & 0xF);
                t->height = 1u << ((param >> 24) & 0xF);
            }
            break;
        case 0x08: t->addr = param; break;
        case 0x0C: t->control0 = param;
                   t->enabled = (int)((param >> 30) & 1); break;
        case 0x10: t->control1 = param; t->pitch = param >> 16; break;
        case 0x14: t->filter = param; break;
        case 0x28: case 0x2C: case 0x30: case 0x34:
            memcpy(&t->bump_mat[(reg - 0x28) / 4], &param, 4); break;
        case 0x38: memcpy(&t->bump_scale, &param, 4); break;
        case 0x3C: memcpy(&t->bump_off, &param, 4); break;
        case 0x1C: t->image_rect = param;
                   if (!fmt_is_swz(t->color) && !fmt_is_dxt(t->color)) {
                       t->width  = param >> 16;
                       t->height = param & 0xFFFF;
                   }
                   break;
        default: break;
        }
        return;
    }
    /* The viewport is four floats, and like the constant bank it can arrive
     * as a non-incrementing run -- every dword at the same method address.
     * Deriving the component from the address then writes all four to the
     * first one and leaves the rest stale, which produces a viewport that is
     * almost right and a picture that is scaled by a few hundred. */
    /* The per-light block: NV097_SET_LIGHT_* at 0x1000 + light * 0x80.
     * Colours and vectors are three floats, the spot direction four. Light 0's
     * values are logged the first few times they change, to see what the
     * title's sun looks like. */
    if (method >= 0x1000 && method < 0x1000 + 8 * 0x80) {
        /* The fields are three floats apiece (the spot direction four), so
         * they do not sit on 16-byte boundaries: ambient 0x00, diffuse 0x0C,
         * specular 0x18, range 0x24, infinite half vector 0x28, infinite
         * direction 0x34, spot falloff 0x40, spot direction 0x4C, local
         * position 0x5C, attenuation 0x68 (xemu nv2a_regs.h). This used to
         * decode by masking off bits 2-3, which only finds fields that start
         * on 16 bytes: everything but the ambient colour was dropped, and
         * every light read as black -- the "null light" of the earlier
         * notes was this decoder. */
        uint32_t li = (method - 0x1000) / 0x80, off = (method - 0x1000) % 0x80; float fv;
        memcpy(&fv, &param, 4);
        if      (off < 0x0C) S.light_amb[li][off / 4] = fv;
        else if (off < 0x18) S.light_dif[li][(off - 0x0C) / 4] = fv;
        else if (off < 0x24) S.light_spc[li][(off - 0x18) / 4] = fv;
        else if (off < 0x28) S.light_range[li] = fv;
        else if (off < 0x34) S.light_half[li][(off - 0x28) / 4] = fv;
        else if (off < 0x40) S.light_dir[li][(off - 0x34) / 4] = fv;
        else if (off < 0x4C) S.light_spot_falloff[li][(off - 0x40) / 4] = fv;
        else if (off < 0x5C) S.light_spot_dir[li][(off - 0x4C) / 4] = fv;
        else if (off < 0x68) S.light_pos[li][(off - 0x5C) / 4] = fv;
        else if (off < 0x74) S.light_att[li][(off - 0x68) / 4] = fv;
        if (li == 0 && off == 0x3C) { static int said; if (said++ < 4)
            recomp_log("  [LIGHT] light0 amb %.2f %.2f %.2f dif %.2f %.2f %.2f spc %.2f %.2f %.2f dir %.3f %.3f %.3f half %.3f %.3f %.3f at draw %u\n",
                    S.light_amb[0][0], S.light_amb[0][1], S.light_amb[0][2], S.light_dif[0][0], S.light_dif[0][1], S.light_dif[0][2],
                    S.light_spc[0][0], S.light_spc[0][1], S.light_spc[0][2], S.light_dir[0][0], S.light_dir[0][1], S.light_dir[0][2],
                    S.light_half[0][0], S.light_half[0][1], S.light_half[0][2], S.draws); }
        return;
    }
    if (method >= 0x0A50 && method < 0x0A50 + 16) {   /* NV097_SET_EYE_POSITION (was 0x181C: wrong) */
        memcpy(&S.eye_position[(method - 0x0A50) / 4], &param, 4); return;
    }
    if (method >= 0x09E0 && method < 0x09E0 + 24) {   /* NV097_SET_SPECULAR_PARAMS, six floats */
        memcpy(&S.specular_params[(method - 0x09E0) / 4], &param, 4); return;
    }

    if (method >= M_SET_VIEWPORT_OFFSET && method < M_SET_VIEWPORT_OFFSET + 0x10) {
        static uint32_t last, sub;
        sub = (method == last) ? ((sub + 1) & 3)
                               : ((method - M_SET_VIEWPORT_OFFSET) / 4);
        last = method;
        if (vp_trace()) { float fv; memcpy(&fv, &param, 4);
            if (fv != S.u.vp_off[sub])
                recomp_log("[VP] off m=%04X sub=%u %.5f (draw %u)\n",
                        method, sub, fv, S.draws); }
        /* Interleaved with the per-frame draw log, so the order of viewport
         * writes and draws inside one frame is visible. A value that arrives
         * and a value that is live at the draw are different things. */
        if (g_draw_log_flip >= 0 && (long)S.flips >= g_draw_log_flip
         && (long)S.flips < g_draw_log_flip + 6) {
            float fv; memcpy(&fv, &param, 4);
            recomp_log("[VPW] f%ld after draw %u  off sub=%u %.5f\n",
                    (long)S.flips, S.since_present, sub, fv);
        }
        /* RECOMP_GL_VP_FORCE: ignore an offset that arrives without a scale
         * to go with it.
         *
         * Across a whole run the scale is written 543 times and is always
         * (320, -240, 16777215, 0); the offset is written 543 times as
         * (320.53, 240.53) -- one per scale write, a matched pair -- and 117
         * further times as (0.53, 0.53) with no scale write beside it. The
         * second combination puts NDC zero at pixel 0.53 of a 640x480 target,
         * which is half a screen out. This is a probe, not a fix: if holding
         * the paired offset makes the scene appear, the unpaired writes are
         * reaching geometry they should not, and the real question becomes
         * what they are. */
        { const int force = sw_given(SW_RECOMP_GL_VP_FORCE);
          if (force && sub < 2) {
              float fv; memcpy(&fv, &param, 4);
              if (fv < 100.0f && S.u.vp_scale[0] > 100.0f) return;
          } }
        memcpy(&S.u.vp_off[sub], &param, 4);
        memcpy(&S.vp_off_reg[sub], &param, 4);
        /* Only dirty the bank on a real change: the title rewrites the
         * viewport around most draws, and re-uploading 192 vec4s each time
         * costs more than the draw does. */
        if (memcmp(&S.u.c[NV2A_XFCTX_VPOFF][sub], &param, 4) != 0) {
            memcpy(&S.u.c[NV2A_XFCTX_VPOFF][sub], &param, 4);
            const_changed(NV2A_XFCTX_VPOFF);
            S.consts_dirty = 1;
        }
        return;
    }
    if (method >= M_SET_VIEWPORT_SCALE && method < M_SET_VIEWPORT_SCALE + 0x10) {
        static uint32_t last, sub;
        sub = (method == last) ? ((sub + 1) & 3)
                               : ((method - M_SET_VIEWPORT_SCALE) / 4);
        last = method;
        if (vp_trace()) { float fv; memcpy(&fv, &param, 4);
            if (fv != S.u.vp_scale[sub])
                recomp_log("[VP] scl m=%04X sub=%u %.5f (draw %u)\n",
                        method, sub, fv, S.draws); }
        if (g_draw_log_flip >= 0 && (long)S.flips >= g_draw_log_flip
         && (long)S.flips < g_draw_log_flip + 6) {
            float fv; memcpy(&fv, &param, 4);
            recomp_log("[VPW] f%ld after draw %u  scl sub=%u %.5f\n",
                    (long)S.flips, S.since_present, sub, fv);
        }
        memcpy(&S.u.vp_scale[sub], &param, 4);
        if (memcmp(&S.u.c[NV2A_XFCTX_VPSCL][sub], &param, 4) != 0) {
            memcpy(&S.u.c[NV2A_XFCTX_VPSCL][sub], &param, 4);
            const_changed(NV2A_XFCTX_VPSCL);
            S.consts_dirty = 1;
        }
        return;
    }

#if defined(NV2A_GL_USE_SDL)
    /* A flip reached, for the input latency log (nv2a_latency.h): the case
     * below then paces its frame and hands it over. */
    if (method == M_FLIP_STALL && nv2a_gl_window && nv2a_lat_on())
        nv2a_lat_flip(&nv2a_gl_lat, nv2a_pb_scan_at(), mono_now());
#endif

    switch (method) {
    case M_SET_SURFACE_CLIP_H:
        S.clip_x = param & 0xFFFF; S.clip_w = (param >> 16) & 0xFFFF; break;
    case M_SET_SURFACE_CLIP_V:
        S.clip_y = param & 0xFFFF; S.clip_h = (param >> 16) & 0xFFFF;
        ensure_ready();
        /* Bound at the next draw or clear, not here: see surface_sync. */
        S.surf_dirty = 1;
        break;
    case M_SET_SURFACE_FORMAT:       S.surf_format = param; break;
    case M_SET_SURFACE_PITCH:        S.surf_pitch = param & 0xFFFF; break;
    case M_SET_SURFACE_COLOR_OFFSET:
        /* Which surfaces a title draws into, and how big they are. More than
         * two means render-to-texture: the scene is being built off-screen and
         * composited, and a backend with a single framebuffer silently merges
         * all of them -- which looks like the final frame being empty. */
        if (S.color_offset != param) {
            static struct { uint32_t off, w, h, n; } seen[16];
            static int nseen;
            int i;
            for (i = 0; i < nseen; i++)
                if (seen[i].off == param) break;
            if (i == nseen && nseen < 16) {
                seen[nseen].off = param; seen[nseen].w = S.clip_w;
                seen[nseen].h = S.clip_h; nseen++;
                if (nv2a_gl_verbose())
                    recomp_log("  [GL] surface %d: offset %08X  %ux%u\n",
                            i, param, S.clip_w, S.clip_h);
            }
            if (i < 16) seen[i].n++;
            S.surface_switches++;
        }
        S.color_offset = param;
        S.surf_dirty = 1;     /* see surface_sync */
        break;
    case M_SET_SURFACE_ZETA_OFFSET:  S.zeta_offset = param; break;

    case M_SET_COMBINER_CONTROL:     S.psh.control = param; break;
    case M_SET_COMBINER_SPECFOG_CW0: S.psh.final_abcd = param; break;
    case M_SET_COMBINER_SPECFOG_CW1: S.psh.final_efg = param; break;
    case 0x1E20: S.psh.final_c0 = param; break;   /* NV097_SET_SPECULAR_FOG_FACTOR */
    case 0x1E24: S.psh.final_c1 = param; break;
    case M_SET_FOG_COLOR:            S.fog_color = param; break;
    /* The texture shaders: what each of the four stages does with its
     * coordinates before the combiners see it. Not decoded before -- every
     * bound stage was a plain 2D sample. Logged per distinct value first,
     * because a stage set to CLIPPLANE discards fragments and a stage set
     * to NONE is never sampled, and either would explain a title screen
     * that flashes whole quads the console never shows. */
    case M_SET_SHADER_STAGE_PROGRAM:
        if (param != S.shader_stage_prog) {
            static uint32_t seen[16]; static int nseen; int i, fresh = 1;
            for (i = 0; i < nseen; i++) if (seen[i] == param) { fresh = 0; break; }
            if (fresh && nseen < 16) { seen[nseen++] = param;
                recomp_log("  [GL] shader stage program #%d: 0x%05X = stages %u/%u/%u/%u"
                                " (0 none 1 2D 4 passthru 5 clipplane 6 bumpenv) at draw %u\n",
                        nseen, param, param & 31, (param >> 5) & 31, (param >> 10) & 31,
                        (param >> 15) & 31, S.draws); }
        }
        S.shader_stage_prog = param; break;
    case M_SET_SHADER_CLIP_PLANE_MODE:
        if (param != S.shader_clip_mode) {
            static int said; if (said++ < 8) recomp_log("  [GL] shader clip plane mode 0x%08X at draw %u\n", param, S.draws); }
        S.shader_clip_mode = param; break;
    case M_SET_SHADER_OTHER_STAGE_INPUT: S.shader_other_input = param; break;
    case M_SET_FOG_MODE:             S.fog_mode = param; break;
    case M_SET_FOG_GEN_MODE:         S.fog_gen_mode = param; break;
    case M_SET_FOG_ENABLE:           S.fog_enable = param; break;
    case M_SET_CONTROL0: {
        static uint32_t said = 0xFFFFFFFFu;
        S.control0 = param;
        if (param != said) {
            said = param;
            recomp_log("  [GL] CONTROL0 = %08X at draw %u, flip %u: z_format=%s  "
                    "w-buffering(Z_PERSPECTIVE)=%s  stencil_write=%s\n", param,
                    S.draws, S.flips,
                    (param & (1u << 12)) ? "float" : "fixed",
                    (param & (1u << 16)) ? "ON" : "off",
                    (param & 1u) ? "on" : "off");
        }
        break; }
    case M_SET_ZMIN_MAX_CONTROL: {
        static uint32_t said = 0xFFFFFFFFu;
        S.zminmax = param;
        if (param != said) {
            said = param;
            recomp_log("  [GL] ZMIN_MAX_CONTROL = %08X at draw %u: past the near/far "
                    "plane a fragment is %s\n", param, S.draws,
                    (param & 0xF0u) ? "CLAMPED to it (GL_DEPTH_CLAMP)"
                                    : "culled");
        }
        break; }
    case M_SET_COLOR_CLEAR_VALUE:    S.clear_color = param; break;
    case M_SET_ZSTENCIL_CLEAR_VALUE: S.clear_zstencil = param; break;
    case M_SET_CLEAR_RECT_H:
        S.clear_x0 = param & 0xFFFF; S.clear_x1 = (param >> 16) & 0xFFFF; break;
    case M_SET_CLEAR_RECT_V:
        S.clear_y0 = param & 0xFFFF; S.clear_y1 = (param >> 16) & 0xFFFF; break;
    case M_CLEAR_SURFACE:            ensure_ready(); do_clear(param); break;

    /* Fixed-function transform.
     *
     * The NV2A has a hardware T&L unit as well as the programmable one, and
     * D3D8 uses it for every FVF draw -- SetVertexShader(D3DFVF_...) rather
     * than a real shader. Nothing here has ever read this register, so a
     * fixed-function batch has always been drawn with whatever program
     * happened to be loaded last. That would leave position roughly right
     * (fixed mode keeps its composite matrix in the vertex constant file, so
     * a stale program transforming by those slots still lands) while every
     * other output came from instructions written for different inputs --
     * which is exactly the shape of the flat backdrop: right place, right
     * texture, coordinate stuck at zero. Count it first, before building a
     * fixed-function emitter on a guess. */
    case M_SET_TRANSFORM_EXEC_MODE:   S.xf_mode = param & 3; break;
    case M_SET_WINDOW_CLIP_TYPE: S.wclip_type = param; break;
    case 0x1E98:   /* NV097_SET_TRANSFORM_PROGRAM_CXT_WRITE_EN */
        /* Whether writes to the transform context are enabled.
         *
         * The title sets this a hundred and four thousand times a run -- about
         * once per programmable draw -- and this backend has been ignoring it
         * and writing every constant regardless. If the hardware is dropping
         * some of those writes, the constant file here does not match the one
         * the title's programs actually read, and an object transformed by the
         * wrong constants is an object in the wrong place. Worth knowing what
         * values it carries before assuming either way. */
        { static int said; static uint32_t was = 0xFFFFFFFFu;
          static uint32_t n_on, n_off;
          if (param) n_on++; else n_off++;
          if (param != was && said < 6) {
              said++; was = param;
              recomp_log("  [GL] transform context writes %s "
                      "(enabled %u times, disabled %u so far)\n",
                      param ? "ENABLED" : "DISABLED", n_on, n_off);
          } }
        break;
    case M_SET_CLIP_MIN: memcpy(&S.u.z_clip[0], &param, 4); break;
    case M_SET_CLIP_MAX:
        memcpy(&S.u.z_clip[1], &param, 4);
        { static int said; static float lo = -1, hi = -1;
          if (said < 6 && (S.u.z_clip[0] != lo || S.u.z_clip[1] != hi)) {
              said++; lo = S.u.z_clip[0]; hi = S.u.z_clip[1];
              recomp_log("  [GL] depth clip range %.1f .. %.1f "
                      "(the backend assumed 0 .. 16777215)\n",
                      (double)S.u.z_clip[0], (double)S.u.z_clip[1]);
          } }
        break;
    case 0x03BC: /* NV097_SET_LIGHT_ENABLE_MASK */
        if (param != S.light_enable_mask) { static int said;
            if (said++ < 6) recomp_log("  [LIGHT] enable mask %08X (light0 %u light1 %u light2 %u light3 %u) at draw %u\n",
                                    param, param & 3, (param >> 2) & 3, (param >> 4) & 3, (param >> 6) & 3, S.draws); }
        S.light_enable_mask = param; break;
    case 0x0298: /* NV097_SET_COLOR_MATERIAL */
        if (param != S.color_material) { static int said;
            if (said++ < 6) recomp_log("  [LIGHT] color material %08X at draw %u\n", param, S.draws); }
        S.color_material = param; break;
    case 0x0294: /* NV097_SET_LIGHT_CONTROL */
        if (param != S.light_control) { static int said;
            if (said++ < 6) recomp_log("  [LIGHT] light control %08X at draw %u\n", param, S.draws); }
        S.light_control = param; break;
    case 0x03A4: S.normalization = param; break;   /* NV097_SET_NORMALIZATION_ENABLE */
    case 0x03B8: S.specular_enable = param; break; /* NV097_SET_SPECULAR_ENABLE */
    case 0x03B4: memcpy(&S.material_alpha, &param, 4); break;
    case 0x0A10: case 0x0A14: case 0x0A18:
        memcpy(&S.scene_ambient[(method - 0x0A10) / 4], &param, 4);
        if (method == 0x0A18) { static int said; if (said++ < 4)
            recomp_log("  [LIGHT] scene ambient %.3f %.3f %.3f at draw %u\n", S.scene_ambient[0], S.scene_ambient[1], S.scene_ambient[2], S.draws); }
        break;
    case 0x03A8: case 0x03AC: case 0x03B0:
        memcpy(&S.material_emission[(method - 0x03A8) / 4], &param, 4);
        if (method == 0x03B0) { static int said; if (said++ < 4)
            recomp_log("  [LIGHT] material emission %.3f %.3f %.3f at draw %u\n", S.material_emission[0], S.material_emission[1], S.material_emission[2], S.draws); }
        break;
    case M_SET_LIGHTING_ENABLE:
        /* Whether the hardware T&L unit is lighting these vertices.
         *
         * If it is, the vertex colour in the stream is only part of the
         * answer and a shader that just passes it through renders the scene
         * at whatever the unlit term happens to be -- which for a title that
         * expects a sun is dark. This scene comes out about two and a half
         * times darker than the reference, so it is worth knowing which. */
        { static int said, was = -1;
          if (S.ff_lighting != (int)param || was < 0) {
              if (said++ < 4)
                  recomp_log("  [GL] fixed-function lighting %s\n",
                          param ? "ENABLED by the title" : "off");
              was = (int)param;
          } }
        S.ff_lighting = (int)param; break;
    case M_SET_SKIN_MODE:             S.ff_skin_mode = param; break;
    case M_SET_TRANSFORM_PROGRAM_LD:  S.prog_load = param; S.prog_sub = 0; break;
    case M_SET_TRANSFORM_PROGRAM_ST:  S.prog_start = param; break;
    case M_SET_TRANSFORM_CONSTANT_LD:
        /* A histogram of where a title loads constants, reported once. Which
         * slots are written, and how many at a time, is the only way to line
         * the uploads up against the slots the programs read. */
        { static uint32_t hist[192], counts[192]; static uint32_t prev; static int have;
          const int on = sw_given(SW_RECOMP_GL_CONST_MAP);
          if (on) {
              if (have && prev < 192) {
                  hist[prev]++;
                  counts[prev] = S.const_load > prev ? S.const_load - prev : 0;
              }
              prev = param; have = 1;
              { static uint64_t n;
                if (++n % 20000 == 0) {
                    int k;
                    recomp_log("  [GL] constant loads seen:\n");
                    for (k = 0; k < 192; k++)
                        if (hist[k])
                            recomp_log("        load %3d: %u times, %u at a time\n",
                                    k, hist[k], counts[k]);
                } }
          } }
        S.const_load = param; S.const_sub = 0; break;

    case M_SET_BEGIN_END:
        if (param) {
            S.prim = param;
            S.idx_count = 0;
            S.inline_count = 0;
            S.draw_count = 0;
            S.consts_since_geom = 0;
            S.arrays_since_geom = 0;
            g_imm_n = 0;
            g_imm_dropped = 0;
        } else {
            ensure_ready();
            /* No array or inline vertices, but some sent one at a time. */
            if (g_imm_n && !S.idx_count && !S.inline_count) imm_draw();
            else do_draw();
            S.prim = 0;
            S.idx_count = 0;
            S.inline_count = 0;
            g_imm_n = 0;
        }
        break;
    case M_ARRAY_ELEMENT16:
        split_batch_if_state_moved();
        if (S.idx_count + 2 <= MAX_INDICES) {
            S.idx[S.idx_count++] = param & 0xFFFF;
            S.idx[S.idx_count++] = param >> 16;
        }
        break;
    case M_ARRAY_ELEMENT32:
        split_batch_if_state_moved();
        if (S.idx_count < MAX_INDICES) S.idx[S.idx_count++] = param;
        break;
    case M_DRAW_ARRAYS:
        split_batch_if_state_moved();
        {
        /*
         * A run of ranges, not one range.
         *
         * NV097_DRAW_ARRAYS carries a start and a count in a single dword,
         * and the count is eight bits -- at most 256 vertices. Anything
         * larger arrives as a run of these, non-incrementing, one after
         * another inside the same Begin/End, and the hardware concatenates
         * them into one primitive stream. This used to keep the last pair
         * and draw that alone, so a mesh sent as thirteen ranges came out as
         * its final 256 vertices and the other three thousand were simply
         * absent. With a triangle strip that does not leave a hole, it leaves
         * whatever the surviving range happens to span.
         *
         * Appending them to the same index list the element path uses puts
         * both kinds of batch through one piece of code, which is also the
         * only way a title that mixes them in one Begin/End comes out right.
         */
        uint32_t first = param & 0xFFFFFF;
        uint32_t count = ((param >> 24) & 0xFF) + 1;
        uint32_t q;
        for (q = 0; q < count && S.idx_count < MAX_INDICES; q++)
            S.idx[S.idx_count++] = first + q;
        S.draw_first = first;
        S.draw_count = 0;
    }
        break;
    case M_INLINE_ARRAY:
        split_batch_if_state_moved();
        if (S.inline_count < MAX_INLINE) S.inline_buf[S.inline_count++] = param;
        break;

    case M_SET_DEPTH_TEST_ENABLE: S.depth_test = (int)param; break;
    case M_SET_DEPTH_MASK:        S.depth_mask = (int)param; break;
    /* Was never decoded. A title that draws a depth-only pass -- colour
     * writes off, to prime the depth buffer or to lay down an invisible
     * occluder -- had that pass painted in full here. */
    case M_SET_COLOR_MASK:        S.color_mask = param; break;
    case 0x032C: S.stencil_en = param;              /* SET_STENCIL_TEST_ENABLE */
        if (g_draw_log_flip >= 0 && (long)S.flips >= g_draw_log_flip
         && (long)S.flips < g_draw_log_flip + 6)
            recomp_log("[STW] f%ld after draw %u: stencil test %u (func %X ref %X ops %X/%X/%X)\n",
                    (long)S.flips, S.since_present, param, S.stencil_func, S.stencil_ref,
                    S.stencil_op[0], S.stencil_op[1], S.stencil_op[2]);
        break;
    case 0x0360: S.stencil_wmask = param; break;    /* SET_STENCIL_MASK (writes) */
    case 0x0364: S.stencil_func = param;            /* SET_STENCIL_FUNC */
        if (g_draw_log_flip >= 0 && (long)S.flips >= g_draw_log_flip
         && (long)S.flips < g_draw_log_flip + 6)
            recomp_log("[STW] f%ld after draw %u: stencil func %X (test %u)\n",
                    (long)S.flips, S.since_present, param, S.stencil_en);
        break;
    case 0x0368: S.stencil_ref = param; break;      /* SET_STENCIL_FUNC_REF */
    case 0x036C: S.stencil_fmask = param; break;    /* SET_STENCIL_FUNC_MASK */
    case 0x0370: S.stencil_op[0] = param; break;    /* SET_STENCIL_OP_FAIL */
    case 0x0374: S.stencil_op[1] = param; break;    /* SET_STENCIL_OP_ZFAIL */
    case 0x0378: S.stencil_op[2] = param; break;    /* SET_STENCIL_OP_ZPASS */
    case M_SET_POLY_OFFSET_FILL_ENABLE:     S.poly_fill_en = param; break;
    case M_SET_POLYGON_OFFSET_SCALE_FACTOR: memcpy(&S.poly_factor, &param, sizeof param); break;
    case M_SET_POLYGON_OFFSET_BIAS:         memcpy(&S.poly_bias, &param, sizeof param); break;
    case M_SET_DEPTH_FUNC:        S.depth_func = (int)param; break;
    case M_SET_ALPHA_TEST_ENABLE: S.alpha_test = (int)param; break;
    case M_SET_ALPHA_FUNC:        S.alpha_func = (int)param; break;
    case M_SET_ALPHA_REF:         S.alpha_ref = (float)param / 255.0f; break;
    case M_SET_BLEND_ENABLE:      S.blend_enable = (int)param; break;
    case M_SET_BLEND_FUNC_SFACTOR:S.blend_src = (int)param; break;
    case M_SET_BLEND_FUNC_DFACTOR:S.blend_dst = (int)param; break;
    case M_SET_CULL_FACE_ENABLE:  S.cull_enable = (int)param; break;
    case M_SET_CULL_FACE:         S.cull_face = (int)param; break;
    case M_SET_FRONT_FACE:        S.front_face = (int)param; break;

    case NV2A_PROMPT_MARK_METHOD:
    case NV2A_PROMPT_MARK_METHOD + 4u:
    case NV2A_PROMPT_MARK_METHOD + 8u:
    case NV2A_PROMPT_MARK_METHOD + 4u * (NV2A_PROMPT_MARK_WORDS - 1u):
        /* A flat button's mark, or an upright size's (nv2a_prompts.h):
         * taken on its last word. */
        g_prompt_mark[(method - NV2A_PROMPT_MARK_METHOD) / 4u] = param;
        if (method == NV2A_PROMPT_MARK_METHOD + 4u * (NV2A_PROMPT_MARK_WORDS - 1u)) prompts_mark();
        break;

    case NV2A_WIDE_HUD_METHOD:
        /* A HUD piece's mark (nv2a_wide.h): the draws up to the next are
         * its, on its side, or none. Any other value is left alone. */
        { unsigned piece, flags; int side;
          if (nv2a_wide_hud_read(param, &piece, &side, &flags)) {
              /* A plain menu's: the frame's, not a piece's (the side fill). */
              if (side == NV2A_WIDE_HUD_FILL) {
                  g_wide_fill = 1;
                  g_wide_fill_piece = piece;
              } else if (side == NV2A_WIDE_HUD_STRIP) {
                  g_wide_strip = piece + 1u;
              } else {
                  g_hud_side = side; g_hud_piece = piece; g_hud_flags = flags;
                  g_hud_whole = nv2a_wide_hud_whole_view(S.u.vp_scale[0]);
                  /* A part over a filled frame's sides moves nothing to an
                   * edge: the frame is still filled, under it. Nor does a
                   * part whose bars go across, the pause map, or a HUD
                   * piece in the middle. */
                  if (side != NV2A_WIDE_HUD_NONE && side != NV2A_WIDE_HUD_OVER
                      && side != NV2A_WIDE_HUD_BARS && side != NV2A_WIDE_HUD_LINES
                      && side != NV2A_WIDE_HUD_MIDDLE)
                      g_wide_moved = 1;
              }
          } else {
              static int told;
              if (!told++)
                  recomp_log("[WIDE] method 0x%04X came with 0x%08X, not a HUD mark: "
                          "left alone\n", method, param);
          } }
        break;

    case M_FLIP_STALL:
        /*
         * The end of a displayed frame, as opposed to the end of a pass.
         *
         * nv2a_present() also runs on a full-surface clear, because a title
         * that stalls at the start of the next frame instead of the end of this
         * one would otherwise lose its last pass -- but a title with off-screen
         * targets clears several times a frame, and JSRF clears a scratch
         * surface twice per frame on top of the two display buffers it
         * alternates. Everything paced by "a frame" was therefore running
         * three times too often: capping the frame rate at 60 gave the title
         * 20 frames a second and stretched its boot sequence from twenty
         * seconds to two minutes.
         *
         * So the stall is the frame, when a title uses one, and the clear
         * stays the frame for a title that does not.
         */
        S.seen_flip_stall = 1;
        /* Which surface the window shows, and whether there is a frame to
         * show (nv2a_flip.c). */
        { const struct Nv2aFlipRegs r = {
              .color_offset = S.color_offset, .clip_w = S.clip_w, .clip_h = S.clip_h,
              .surf_format = S.surf_format, .draws = S.draws,
              .since_present = S.since_present, .clear_color = S.clear_color };
          if (nv2a_flip(nv2a_gl_surf, &r)) {
              nv2a_pace_fliplog("flip_stall"); nv2a_present(1);
          }
          else {
              /* Nothing drawn since the last frame, not even a copy into a
               * display buffer, but the title still flipped, and on the
               * console that flip waits for the display like any other.
               *
               * Unpaced, these ran at 500 to 1,500 a second. The DJ K scene
               * has seven of them in bursts, one each time it loads a line of
               * speech: its subtitles and animation count frames, its speech
               * plays in real time, so each burst put the picture up to ten
               * seconds ahead of the voice -- the subtitles showed the next
               * line while he was still saying this one, and his mouth moved
               * to the wrong words. Paced, the two stay together. (Those
               * frames copy into a display buffer, so they are shown above
               * now, and nv2a_present() paces them the same way.) */
              nv2a_pace_fliplog("stall(nodraw)");
              frame_pace();
          } }
        break;
    default:
        /* RECOMP_GL_UNHANDLED=1: every method this backend ignores, ranked.
         *
         * "The characters are in the wrong place" has a short list of possible
         * causes and most of them are a method the title sends and this file
         * drops on the floor. Counting them is the only way to look at that
         * list rather than guess at it -- and the count matters as much as the
         * method, because a transform method sent once at startup and one sent
         * before every character is not the same suspect. */
        { static unsigned char seen[0x800];
          static uint32_t count[0x800];
          static int reported;
          if (sw_given(SW_RECOMP_GL_UNHANDLED)) {
              uint32_t k = (method >> 2) & 0x7FF;
              seen[k] = 1; count[k]++;
              if (++reported % 400000 == 0) {
                  int q, shown;
                  recomp_log("  [UNHANDLED] methods this backend "
                                  "ignores, most frequent first:\n");
                  for (shown = 0; shown < 14; shown++) {
                      int best = -1;
                      for (q = 0; q < 0x800; q++)
                          if (seen[q] == 1
                           && (best < 0 || count[q] > count[best])) best = q;
                      if (best < 0 || !count[best]) break;
                      recomp_log("  [UNHANDLED]   0x%04X  x%u\n",
                              (unsigned)(best << 2), count[best]);
                      seen[best] = 2;
                  }
                  for (q = 0; q < 0x800; q++) if (seen[q] == 2) seen[q] = 1;
              }
          } }
        break;
    }
}

/* One cached render target, for the end-of-run report. */
static const char *surf_desc(int i)
{
    static char buf[8][96];
    if (i < 0 || i >= (int)(sizeof buf / sizeof buf[0]) || !nv2a_gl_surf[i].used) return "";
    snprintf(buf[i], sizeof buf[i], " [%d]%08X %ux%u (target %u: %u draws depth- or "
             "stencil-tested, %u not)",
             i, nv2a_gl_surf[i].offset, nv2a_gl_surf[i].w, nv2a_gl_surf[i].h, nv2a_gl_surf[i].rt,
             nv2a_gl_surf[i].dtest, nv2a_gl_surf[i].dother);
    return buf[i];
}

/* One number that must keep changing while the picture is alive.
 *
 * Presents, not draws: a title that has stopped can still be issuing draws
 * into a buffer nobody shows, and a title that is merely slow still presents.
 * And every frame put in the window, whoever drew it: the start-up shader
 * build shows its box there for seconds before the title's first present
 * (known bug 45 was a freeze reported in the middle of one). Both, as a
 * present that is told not to reach the window is still the title alive.
 * The freeze watchdog in the kernel bridge reads this and nothing else; the
 * frame its report names is the title's own (nv2a_gl_flips). */
unsigned long nv2a_gl_progress(void);
unsigned long nv2a_gl_progress(void) { return (unsigned long)S.flips + S.shows; }

void nv2a_gl_report(void)
{
    if (!nv2a_gl_enabled()) return;
    vc_report("");
#if defined(NV2A_SDL_PRESENTER)
    if (nv2a_presenter == 1) ps_line("the whole run", nv2a_present_ps.on, nv2a_present_ps.shown, nv2a_present_ps.dropped);
#endif
    if (g_pace_st.frames) {
        uint64_t n = g_pace_st.iv[0] + g_pace_st.iv[1] + g_pace_st.iv[2]
                   + g_pace_st.iv[3] + g_pace_st.iv[4];
        recomp_log("  [PACE] %llu frames paced at the flip: %llu reached it late "
                "(worst %.1f ms), %llu let go late by the wait (worst %.1f ms), %llu restarts; "
                "flip to flip: under 14 ms %llu, "
                "a 60th of a second %llu, 19-30 ms %llu, 30-45 ms %llu, longer %llu (%llu)",
                (unsigned long long)g_pace_st.frames, (unsigned long long)g_pace_st.late,
                g_pace_st.late_max, (unsigned long long)g_pace_st.overslept,
                1000.0 * g_pace_st.overslept_max, (unsigned long long)g_pace_st.restarts,
                (unsigned long long)g_pace_st.iv[0], (unsigned long long)g_pace_st.iv[1],
                (unsigned long long)g_pace_st.iv[2], (unsigned long long)g_pace_st.iv[3],
                (unsigned long long)g_pace_st.iv[4], (unsigned long long)n);
#if defined(PACE_ABSOLUTE)
        if (g_pace_margin >= 0.0)
            recomp_log("; spinning the last %.2f ms (at most %.2f, widened %llu times; "
                    "a sleep ran up to %.2f ms past the spin's start)",
                    1000.0 * g_pace_margin, 1000.0 * g_pace_st.margin_max,
                    (unsigned long long)g_pace_st.widened, 1000.0 * g_pace_st.ran_over_max);
#endif
        recomp_log("%c", '\n');
    }
    /* The vblanks the game has been given (nv2a_intr.c), in all and a second
     * since the last report: the rate as the game sees it, on both systems,
     * which row 13's clock is held to. A line of its own, so the [PACE] line
     * above reads as it always has. */
    if (&g_vblank_count) {
        static unsigned long vprev;
        static double tprev;
        unsigned long v = g_vblank_count;
        double now = mono_now();
        if (tprev > 0.0 && now > tprev)
            recomp_log("  [PACE] %lu vblanks, %.2f a second in the last %.1f s\n",
                    v, (double)(v - vprev) / (now - tprev), now - tprev);
        else
            recomp_log("  [PACE] %lu vblanks\n", v);
        vprev = v;
        tprev = now;
    }
#if defined(NV2A_DISPLAY_CLOCK)
    if (g_pace_st.frames) nv2a_dclock_report();
#endif
    if (nv2a_gl_ht.compiles)
        recomp_log("  [HITCH] %llu frames half again the period or longer; %llu programs "
                "built in %.0f ms in all (%.1f ms each, worst %.1f)\n",
                nv2a_gl_ht.hitches, nv2a_gl_ht.compiles, 1000.0 * nv2a_gl_ht.compile_s,
                1000.0 * nv2a_gl_ht.compile_s / (double)nv2a_gl_ht.compiles, 1000.0 * nv2a_gl_ht.compile_worst);
    recomp_log(
        "  [GL] %u draws, %llu triangles, %u clears, %u presents, "
        "%u programs compiled\n"
        "  [GL] %u batches split mid-block (%u of them because the vertex "
        "arrays moved, the rest the constants)\n"
        "  [GL] skipped: %u without a vertex program, %u without positions, "
        "%u shader failures\n"
        "  [GL] %u inline batches, %u array batches, %u with depth testing\n"
        "  [GL] %u surface switches, %u scene draws\n"
        "  [GL] transform mode: %u fixed-function, %u program (%u/%u other)\n"
        "  [GL] triangles by pipeline: %llu fixed-function (%llu of them lit), %llu program\n"
        "  [GL] %u draws confined by a window clip rectangle\n"
        "  [GL] %u fixed-function draws asked for vertex blending\n"
        "  [GL] surfaces:%s%s%s%s%s%s%s%s\n"
        "  [GL] stage 0 not textured: %u disabled, %u no offset, %u no size; "
        "stage 1: %u/%u/%u\n",
        S.draws, (unsigned long long)S.tris, S.clears, S.flips, S.prog_switches,
        S.midbatch_splits, S.midbatch_array_splits,
        S.skipped_no_prog, S.skipped_no_pos, S.shader_fails,
        S.draws_inline, S.draws_array, S.draws_depth_on, S.surface_switches,
        S.draws_3d,
        S.draws_xf[0], S.draws_xf[1], S.draws_xf[2], S.draws_xf[3],
        (unsigned long long)S.tris_ff, (unsigned long long)S.tris_ff_lit,
        (unsigned long long)S.tris_pm, S.wclip_applied,
        S.draws_skinned,
        surf_desc(0), surf_desc(1), surf_desc(2), surf_desc(3),
        surf_desc(4), surf_desc(5), surf_desc(6), surf_desc(7),
        g_tex_dead[0][0], g_tex_dead[0][1], g_tex_dead[0][2],
        g_tex_dead[1][0], g_tex_dead[1][1], g_tex_dead[1][2]);
    if (nv2a_gl_tmake.n)
        recomp_log("  [GL] %u textures made in %.0f ms: %.0f ms decoding, %.0f ms handing "
                "them to the device; %.2f ms each, the longest %.1f ms; DXT: %u as they are "
                "(%.0f ms), %u decoded (%.0f ms)\n",
                nv2a_gl_tmake.n, 1000.0 * (nv2a_gl_tmake.decode_s + nv2a_gl_tmake.upload_s),
                1000.0 * nv2a_gl_tmake.decode_s, 1000.0 * nv2a_gl_tmake.upload_s,
                1000.0 * (nv2a_gl_tmake.decode_s + nv2a_gl_tmake.upload_s) / (double)nv2a_gl_tmake.n,
                1000.0 * nv2a_gl_tmake.worst, nv2a_gl_tmake.dxt, 1000.0 * nv2a_gl_tmake.dxt_s,
                nv2a_gl_tmake.dxt_dec, 1000.0 * nv2a_gl_tmake.dxt_dec_s);
    if (G) G->report();
}


/* ---- the device ---------------------------------------------------------
 *
 * nv2a_backend.h draws the line between "what the NV2A was asked to do" and
 * "how this machine does it". Everything above is one copy of the pushbuffer
 * translation; below it is the device that draws it, OpenGL's (nv2a_gfx_gl.c).
 */

/* The shader cache (nv2a_shader_cache.h), in <JSRF_SAVE_DIR>/shaders: every
 * launcher sets the save folder, and a run without one has no cache. Its files
 * are named for the backend and for the translator -- a hash of a reference
 * pair of shaders generated now -- so that what an older engine built is
 * never loaded; its programs are made again from their NV2A states
 * (shader_cache_states). Graphics > Shader cache: shaders= in the
 * settings file, on when it is not there; RECOMP_SHADER_CACHE=0 or 1 wins.
 * Read at start-up, the only time the cache is opened, so a change applies
 * from the next one. */
#define SHADER_CACHE_DEFAULT 1
static int g_shaders = -1;

static int shader_cache_on(void)
{
    if (g_shaders < 0) {
        const char *e = sw_text(SW_RECOMP_SHADER_CACHE);
#if defined(NV2A_GL_USE_SDL)
        g_shaders = e ? atoi(e) != 0 : sdl_cfg_get("shaders", SHADER_CACHE_DEFAULT) != 0;
#else
        g_shaders = e ? atoi(e) != 0 : SHADER_CACHE_DEFAULT;
#endif
    }
    return g_shaders;
}

#if defined(XBOXRECOMP_MENU)
/* Kept for the next start, the only time the cache is opened. */
static void shader_cache_keep(int on)
{
    g_shaders = on;
    sdl_cfg_set("shaders", g_shaders);
}

/* Graphics > Shader cache, once its box has had OK: kept, and the game
 * started again for it, as File > Restart starts it. Where it cannot start
 * again, from the next start. */
static void shader_cache_toggle(void)
{
    shader_cache_keep(!shader_cache_on());
    if (recomp_restart_self) {
        recomp_log("  [SHADERS] shader cache %s; restarting\n", g_shaders ? "on" : "off");
        sdl_restart(sdl_is_fullscreen());
    }
    recomp_log("  [SHADERS] shader cache %s, from the next start\n", g_shaders ? "on" : "off");
}

/* Developer > Purge shaders (Restart), once its box has had OK: asked for as
 * purge_shaders=1, and the game started again for it, as for Shader cache.
 * The start does it, before it opens the cache (shader_cache_purge): this run
 * has the cache's files open. Where it cannot start again, at the next
 * start. */
static void shader_cache_purge_ask(void)
{
    sdl_cfg_set("purge_shaders", 1);
    if (recomp_restart_self) {
        recomp_log("  [SHADERS] purge asked for; restarting\n");
        sdl_restart(sdl_is_fullscreen());
    }
    recomp_log("  [SHADERS] purge asked for: the shader cache and states.dat go at the next start\n");
}

/* Graphics > Shader cache (Restart), and Developer > Purge shaders (Restart):
 * added from shader_cache_start, Graphics' first row, before Anisotropic
 * filtering's, and after Developer's own rows (port/developer.c). */
static void sdl_menu_shaders(void)
{
    const XBOX_MENU_ITEM rows[] = {
        /* File > Presets leave it, so that none restarts the game
         * (menu_window.cpp, preset_pick): it changes nothing on screen, and
         * off only stutters, as the Xbox never did. */
        { .menu = XBOX_MENU_GRAPHICS, .kind = XBOX_ITEM_TOGGLE, .label = "Shader cache (Restart)",
          .state = shader_cache_on, .run = shader_cache_toggle,
          .confirm = "Apply selection and restart, losing unsaved progress?",
          .presets = XBOX_PRESETS_LEFT,
          .hint = "Builds a locally stored shader cache, reducing stutter on later plays." },
        { .menu = XBOX_MENU_DEVELOPER, .kind = XBOX_ITEM_ACTION, .label = "Purge shaders (Restart)",
          .run = shader_cache_purge_ask,
          .confirm = "Delete the shader cache, losing unsaved progress?",
          .hint = "Deletes the shader cache, and restarts the game." },
    };
    if (G->cache_open) xbox_MenuAdd(rows, (int)(sizeof rows / sizeof rows[0]));
}

/*
 * With the cache open, every program in it built again from its sources
 * before the game's first frame -- whether or not this driver kept a binary
 * of it, so that each run starts from programs this driver has just
 * compiled -- with a box saying how far it has got. No cache
 * yet: nothing to build, no box. A run like that reads no other driver's
 * binaries file, and no older engine's files, so those are removed first.
 *
 * The game is not stopped for it: it waits for its first frame as it would
 * for a slow GPU. The box is shown at most once a display refresh: a
 * compositor that holds each swap to the refresh (gamescope can) would
 * otherwise add a refresh to every program.
 */
static void sdl_shader_cache(void)
{
    static const float black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    SDL_DisplayMode mode;
    int total, left, held;
    uint32_t rt;
    double t0, period = 0.0, shown = 0.0;
    if (!nv2a_sc_is_open() || !G->cache_idle || !G->cache_rebuild) return;
    nv2a_sc_sweep();
    if ((total = G->cache_rebuild()) <= 0) return;
    /* Black behind the box: nothing of the game's has been drawn yet. It is
     * only cleared, so any size would do; 640x480 is the console's own. */
    if (!(rt = G->target_new(640, 480))) return;
    G->target_bind(rt);
    G->clear(1u, black, 1.0f, 0, NULL);
    if (SDL_GetWindowDisplayMode(nv2a_gl_window, &mode) == 0 && mode.refresh_rate > 0)
        period = 1.0 / mode.refresh_rate;
    t0 = mono_now();
    held = xbox_guest_lock_drop ? xbox_guest_lock_drop() : 0;
    for (left = total; left > 0; left = G->cache_idle(0.0)) {       /* one program a call */
        if (shown > 0.0 && mono_now() - shown < period) continue;
        xbox_MenuBusy("Building shaders", total - left, total);
        sdl_show(nv2a_gfx_gl_fbo(rt), 640, 480, 0.0f);
        shown = mono_now();
    }
    xbox_MenuBusy(NULL, 0, 0);
    if (held && xbox_guest_lock_retake) xbox_guest_lock_retake(held);
    G->target_free(rt);
    G->state_invalidate();
    recomp_log("  [SHADERS] rebuilt %d programs from the cache before the first frame, in %.0f ms\n",
            total, 1000.0 * (mono_now() - t0));
}
#endif

/*
 * Every program the cache keeps, made again by this translator from its NV2A
 * state, before the backend builds any: a program it now translates
 * differently is kept under its new key, and every program no state makes --
 * an older translator's, or one kept before its state was -- is forgotten.
 * So is every state of another SC_LAYOUT, which this engine cannot read.
 * Without a states file, the programs stay as they are.
 */
static void shader_cache_states(void)
{
    int i, n = nv2a_sc_state_count(), made = 0, added = nv2a_sc_count(), gone, dropped;
    double t0 = mono_now();
    char *v, *f;
    uint64_t *keys;
    if (n < 0) return;
    v = (char *)malloc(96 * 1024);
    f = (char *)malloc(96 * 1024);
    keys = (uint64_t *)malloc((size_t)(n ? n : 1) * sizeof *keys);
    if (v && f && keys) {
        for (i = 0; i < n; i++) {
            uint32_t layout, kind, len;
            const void *st;
            if (!nv2a_sc_state(i, &layout, &kind, &st, &len) || layout != SC_LAYOUT
                || !sc_state_emit(kind, (const unsigned char *)st, len, v, f)) continue;
            keys[made] = nv2a_sc_key(v, f);
            nv2a_sc_add(keys[made++], v, f);
        }
        added = nv2a_sc_count() - added;
        gone = nv2a_sc_keep(keys, made);
        dropped = nv2a_sc_state_keep(SC_LAYOUT);
        recomp_log("  [SHADERS] %d NV2A states of %d made into programs (%d added to the cache), "
                "%d programs without a state forgotten, %d states of another layout dropped, in %.1f ms\n",
                made, n, added, gone, dropped, 1000.0 * (mono_now() - t0));
    }
    free(v);
    free(f);
    free(keys);
}

#if defined(NV2A_GL_USE_SDL)
/* Developer > Purge shaders, asked for in an earlier run: every file of the
 * cache goes, states.dat with them, before it is opened -- whether or not it
 * is on. */
static void shader_cache_purge(const char *dir)
{
    if (!sdl_cfg_get("purge_shaders", 0)) return;
    sdl_cfg_set("purge_shaders", 0);
    recomp_log("  [SHADERS] purged %d files of the shader cache, as asked\n", nv2a_sc_purge(dir));
}
#endif

static void shader_cache_start(void)
{
    const char *save = sw_text(SW_JSRF_SAVE_DIR);
    char dir[1024], tag[96];
    char *v, *f;
    uint64_t fp = 0;
    Nv2aVshFixed f0;
    Nv2aPshState p0;
#if defined(XBOXRECOMP_MENU)
    if (G) sdl_menu_shaders();
#endif
    if (!G || !G->cache_open || !save || !*save) return;
    snprintf(dir, sizeof dir, "%s/shaders", save);
#if defined(NV2A_GL_USE_SDL)
    shader_cache_purge(dir);
#endif
    if (!shader_cache_on()) return;
    v = (char *)malloc(96 * 1024);
    f = (char *)malloc(96 * 1024);
    memset(&f0, 0, sizeof f0);
    f0.inputs_read = 1;
    memset(&p0, 0, sizeof p0);
    if (v && f && nv2a_vsh_emit_ff_glsl(&f0, v, 96 * 1024) && nv2a_psh_emit_glsl(&p0, f, 96 * 1024))
        fp = nv2a_sc_key(v, f);
    free(v);
    free(f);
    snprintf(tag, sizeof tag, "%s-%08X", G->name, (unsigned)(fp ^ (fp >> 32)));
    if (nv2a_sc_open(dir, tag)) shader_cache_states();
    G->cache_open(dir, tag);
}

/* Anti-aliasing from the start: RECOMP_GL_SMAA and RECOMP_GL_MSAA, else the
 * window's settings (smaa=, msaa=). */
static void aa_start(void)
{
    const char *vs = sw_text(SW_RECOMP_GL_SMAA), *vm = sw_text(SW_RECOMP_GL_MSAA);
    int smaa = SMAA_DEFAULT, msaa = MSAA_DEFAULT;
#if defined(NV2A_GL_USE_SDL)
    smaa = sdl_cfg_get("smaa", SMAA_DEFAULT) != 0;
    msaa = sdl_cfg_get("msaa", MSAA_DEFAULT);
#endif
    if (vs && *vs) smaa = atoi(vs) != 0;
    if (vm && *vm) msaa = atoi(vm);
    g_msaa_max = G->samples_max ? G->samples_max() : 1;
    g_msaa_live = g_is_gl && G->samples != NULL;
    if (G->samples) g_msaa_now = G->samples(msaa > 1 ? msaa : 1);
    else if (msaa > 1) recomp_log("  [GL] MSAA: not on the %s backend\n", G->name);
    g_msaa_want = g_msaa_now;
    if (G->target_smaa) g_smaa_now = g_smaa_want = smaa;
    else if (smaa) recomp_log("  [GL] SMAA: not on the %s backend\n", G->name);
    recomp_log("  [GL] anti-aliasing: SMAA %s, MSAA %dx (from %s; up to %dx here%s)\n",
            g_smaa_now ? "on" : "off", g_msaa_now,
            (vs && *vs) || (vm && *vm) ? "the environment" : "the settings", g_msaa_max,
            g_msaa_live ? ", changed while running" : ", changed at the next start");
}

/* Anisotropic filtering from the start, before the first texture is made:
 * RECOMP_GL_ANISO, else the window's setting, else none (ANISO_DEFAULT), as
 * the most samples the device takes at or below it, in powers of two; and
 * its menu row. */
static void aniso_start(void)
{
    const char *v = sw_text(SW_RECOMP_GL_ANISO);
    int n = (v && *v) ? atoi(v) : ANISO_DEFAULT, max = 16, a = 1;
#if defined(NV2A_GL_USE_SDL)
    if (!(v && *v)) n = sdl_cfg_get("aniso", ANISO_DEFAULT);
#endif
    if (G->aniso_max) max = G->aniso_max();
    while (a * 2 <= n && a * 2 <= max) a *= 2;
    g_aniso_now = g_aniso_want = a;
    recomp_log("  [GL] anisotropic filtering: %dx from %s (1x is none; up to %dx here)\n",
            a, (v && *v) ? "RECOMP_GL_ANISO" : "the settings", max);
#if defined(XBOXRECOMP_MENU)
    if (G->aniso_max) sdl_menu_aniso();
#endif
}

/* The see-through fix from the start: the window's setting (seethru=), on
 * by default (NV2A_SEE_DEFAULT); and its menu row. */
static void seethru_start(void)
{
    int on = NV2A_SEE_DEFAULT;
#if defined(NV2A_GL_USE_SDL)
    on = sdl_cfg_get("seethru", NV2A_SEE_DEFAULT) != 0;
#endif
    nv2a_seethru_set(on);
    recomp_log("  [SEETHRU] see through fix %s (settings)\n", on ? "on" : "off");
#if defined(XBOXRECOMP_MENU)
    sdl_menu_seethru();
#endif
}

/* Display > HUD from the start: the window's hudscale=, else 1x
 * (NV2A_HUD_TENTHS_DEFAULT), a number from 0.5 to 1.5 taken to the nearest
 * tenth; any other is 1x, and the log says so. And hudoff=: the HUD
 * disabled for 1 (any number but 0), shown without it. Their rows are the
 * window's (sdl_menu_display). */
static void hud_start(void)
{
    int tenths = NV2A_HUD_TENTHS_DEFAULT, off = 0;
#if defined(NV2A_GL_USE_SDL)
    double v = 0.0;
    int got = nv_window_pref_num("hudscale", &v);
    int t = got > 0 ? nv2a_hud_parse(v) : -1;
    if (t >= 0) tenths = t;
    else if (got)
        recomp_log("  [HUD] hudscale= isn't from 0.5 to 1.5: 1.0x\n");
    v = 0.0;
    off = nv_window_pref_num("hudoff", &v) > 0 && v != 0.0;
#endif
    g_hud_tenths = tenths;
    g_hud_off = off;
    recomp_log("  [HUD] HUD scale %.1fx, the HUD %s (settings)\n", tenths / 10.0,
            off ? "disabled" : "shown");
}

/* 2D upscaling from the start: the window's setting, else 4x
 * (NV2A_UP_DEFAULT). Its menu row, Menus and HUD, is Upscaling's first
 * (gfx_init). */
static void up_start(void)
{
    int n = NV2A_UP_DEFAULT;
#if defined(NV2A_GL_USE_SDL)
    n = sdl_cfg_get("upscale_2d", NV2A_UP_DEFAULT);
#endif
    g_up_now = g_up_want = nv2a_up_factor(n);
    g_up_above = up_res_above();
    if (g_up_now && !G->tex_upscale)
        recomp_log("  [GL] 2D upscaling: not on the %s backend\n", G->name);
    else
        recomp_log("  [GL] 2D upscaling: %dx from the settings (0 is off)%s\n", g_up_now,
                g_up_now && !g_up_above ? ", nothing made at Default's resolution" : "");
}

/* 3D upscaling from the start: the window's setting, else off
 * (NV2A_UP3_DEFAULT). Its menu row, Textures, comes after Buttons'
 * (gfx_init). */
static void up3_start(void)
{
    int n = NV2A_UP3_DEFAULT;
#if defined(NV2A_GL_USE_SDL)
    n = sdl_cfg_get("upscale_3d", NV2A_UP3_DEFAULT);
#endif
    g_up3_now = g_up3_want = nv2a_up_factor(n);
    if (g_up3_now && !G->tex_upscale)
        recomp_log("  [GL] 3D upscaling: not on the %s backend\n", G->name);
    else
        recomp_log("  [GL] 3D upscaling: %dx from the settings (0 is off)\n", g_up3_now);
}

/* Graffiti upscaling from the start: the window's setting, else off
 * (NV2A_UPG_DEFAULT). Its menu row, Graffiti, comes after Textures'
 * (gfx_init). */
static void upg_start(void)
{
    int n = NV2A_UPG_DEFAULT;
#if defined(NV2A_GL_USE_SDL)
    n = sdl_cfg_get("upscale_graffiti", NV2A_UPG_DEFAULT);
#endif
    g_upg_now = g_upg_want = nv2a_up_factor(n);
    if (g_upg_now && !G->tex_upscale)
        recomp_log("  [GL] graffiti upscaling: not on the %s backend\n", G->name);
    else
        recomp_log("  [GL] graffiti upscaling: %dx from the settings (0 is off)\n", g_upg_now);
}

/* Buttons upscaling from the start: the window's setting, else Off
 * (NV2A_UPB_DEFAULT), with Sharpness and Edge strength as they start
 * (after up_sharp_start and up_edge_start), so the first flip has nothing
 * to change. Its menu row, Buttons, comes after Menus and HUD's (gfx_init).
 * Only with the window, whose input layer the pictures are for. */
static void upb_start(void)
{
#if defined(NV2A_GL_USE_SDL)
    int n = sdl_cfg_get("upscale_buttons", NV2A_UPB_DEFAULT);
    g_upb_want = nv2a_up_factor(n);
    g_prompt_copies_mu = SDL_CreateMutex();
    if (g_upb_want && !G->tex_upscale) {
        recomp_log("  [GL] button prompts: no upscaled pictures on the %s backend\n", G->name);
        return;
    }
    if (!g_prompt_copies_mu) {
        recomp_log("  [GL] button prompts: no upscaled pictures (%s)\n", SDL_GetError());
        return;
    }
    g_prompt_copies_f = g_upb_want;
    g_prompt_copies_w = up_weight();
    g_prompt_copies_e = up_edge();
    recomp_log("  [GL] button prompts: pictures at %dx from the settings (0 is off)\n", g_prompt_copies_f);
#endif
}

/* Sharpness from the start: the window's setting, else Normal
 * (NV2A_UP_SHARP_DEFAULT). Its menu row comes after Graffiti's (gfx_init). */
static void up_sharp_start(void)
{
    int n = NV2A_UP_SHARP_DEFAULT;
#if defined(NV2A_GL_USE_SDL)
    n = sdl_cfg_get("upscale_sharpness", NV2A_UP_SHARP_DEFAULT);
#endif
    g_up_sharp_now = g_up_sharp_want = nv2a_up_sharp(n);
    recomp_log("  [GL] upscale sharpness: %s from the settings (weight %.1f)\n",
            nv2a_up_sharp_names[g_up_sharp_now], (double)up_weight());
}

/* Edge strength from the start: the window's setting, else Normal
 * (NV2A_UP_EDGE_DEFAULT). Its menu row comes after Sharpness's (gfx_init). */
static void up_edge_start(void)
{
    int n = NV2A_UP_EDGE_DEFAULT;
#if defined(NV2A_GL_USE_SDL)
    n = sdl_cfg_get("upscale_edge_strength", NV2A_UP_EDGE_DEFAULT);
#endif
    g_up_edge_now = g_up_edge_want = nv2a_up_edge(n);
    recomp_log("  [GL] upscale edge strength: %s from the settings (strength %.1f)\n",
            nv2a_up_edge_names[g_up_edge_now], (double)up_edge());
}

/* Cleanup from the start: the window's two settings, else both off
 * (NV2A_UP_CLEAN_DEFAULT). Its menu row comes after Edge strength's
 * (gfx_init). */
static void up_clean_start(void)
{
    unsigned c = NV2A_UP_CLEAN_DEFAULT;
#if defined(NV2A_GL_USE_SDL)
    c = nv2a_up_clean(sdl_cfg_get("upscale_deblock", (NV2A_UP_CLEAN_DEFAULT & NV2A_UP_DEBLOCK) != 0),
                      sdl_cfg_get("upscale_dedither", (NV2A_UP_CLEAN_DEFAULT & NV2A_UP_DEDITHER) != 0));
#endif
    g_up_clean_now = g_up_clean_want = c;
    recomp_log("  [GL] upscale cleanup: %s from the settings\n", nv2a_up_clean_said(c));
}

static int gfx_init(uint32_t w, uint32_t h)
{
    if (!gl_init(w, h)) return 0;     /* the context, then the device */
    recomp_log("  [GL] backend: %s\n", G->name);
    draw_probes_arm();
    aa_start();
    shader_cache_start();
    aniso_start();
    seethru_start();
    up_start();
    up3_start();
    upg_start();
    up_sharp_start();
    up_edge_start();
    up_clean_start();
    upb_start();
    hud_start();
#if defined(XBOXRECOMP_MENU)
    sdl_menu_smaa();
    sdl_menu_msaa();
    sdl_menu_up();
    sdl_menu_upb();
    sdl_menu_up3();
    sdl_menu_upg();
    sdl_menu_up_sharp();
    sdl_menu_up_edge();
    sdl_menu_up_clean();
    sdl_shader_cache();
#endif
    return 1;
}

/* The present count -- the same number RECOMP_GL_DUMP_AFTER counts in -- for
 * diagnostics outside this file that want to act on one particular frame. */
uint32_t nv2a_gl_flips(void) { return S.flips; }
/* The see-through fix's second draws so far, for the [DRAW] line (read on the
 * game's thread: a figure a moment old at worst). */
unsigned long long nv2a_gl_seethru_second(void) { return (unsigned long long)S.see_second; }

/* Test hooks for the game side (port/overrides/input.c): capture a burst
 * of frames (every surface, as RECOMP_GL_DUMP_FB does) starting now, and
 * log every pass of the next few frames. */
void nv2a_gl_dump_burst(int shots, int every)
{
    g_dump_burst_every = every > 0 ? every : 1;
    g_dump_burst_left = shots;
    recomp_log("  [GL] dump burst: %d shots every %d frames from frame %u\n",
            shots, g_dump_burst_every, S.frames);
}
void nv2a_gl_trace_frames(int n)
{
    g_pass_trace_until = S.frames + (uint32_t)n;
    recomp_log("  [GL] pass trace for frames %u..%u\n", S.frames, g_pass_trace_until);
}
