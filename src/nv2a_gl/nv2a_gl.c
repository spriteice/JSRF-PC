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
/* Bits in a depth value: the buffer every backend draws into, and a 16-bit
 * one the title can ask for. */
#define DEPTH_BITS                   24
#define DEPTH_BITS_Z16               16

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
static uint32_t raster_x(uint32_t x) { return raster_px(x, g_fbo_w, g_fbo_pw); }
static uint32_t raster_y(uint32_t y) { return raster_px(y, g_fbo_h, g_fbo_ph); }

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
static void poly_offset_gl(float *factor, float *units)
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

static uint32_t g_cur_prog;
static int      g_cur_slot = -1;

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
static uint32_t g_cstamp[NV2A_VSH_NUM_CONSTS];
static uint32_t g_cclock = 1;    /* the stamp a change gets now */
static uint32_t g_clast;         /* the newest stamp given out */
static void const_changed(uint32_t i)
{
    g_cstamp[i] = g_cclock;
    g_clast = g_cclock;
}

/* Uniforms, by name (nv2a_backend.h), for the program in use.
 * `nv2a_gl_uses` is whether the program at a cache slot reads one at all:
 * work for one it does not is skipped, as it always was when a GL location
 * came back -1. */
int  nv2a_gl_uses(int slot, int id) { return G->prog_uses(nv2a_gl_pcache[slot].prog, id); }
void nv2a_gl_uni1f(int id, float a) { G->uniform_f(id, &a, 1); }
static void nv2a_gl_uni2f(int id, float a, float b)
{ float v[2]; v[0] = a; v[1] = b; G->uniform_f(id, v, 1); }
static void nv2a_gl_uni4f(int id, float a, float b, float c, float d)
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

/* ---- vertex fetch ------------------------------------------------------- */

static void fetch(const Attr *a, uint32_t index, float out[4], int inl)
{
    const uint8_t *p;
    uint32_t i;

    out[0] = out[1] = out[2] = 0.0f; out[3] = 1.0f;
    if (!a->size || !a->stride) {
        memcpy(out, S.const_attr[a - S.attr], sizeof(float) * 4);
        return;
    }

    if (inl)
        p = (const uint8_t *)S.inline_buf + a->offset + index * a->stride;
    else {
        if (!a->offset) return;
        p = nv2a_gl_guest(nv2a_gl_resolve(a->offset)) + (size_t)index * a->stride;
    }

    switch (a->type) {
    case 0:  /* D3DCOLOR: one dword, B,G,R,A in memory order */
        out[0] = p[2] / 255.0f; out[1] = p[1] / 255.0f;
        out[2] = p[0] / 255.0f; out[3] = p[3] / 255.0f;
        break;
    case 1:  /* signed short, normalised */
        for (i = 0; i < a->size && i < 4; i++)
            out[i] = ((const int16_t *)p)[i] / 32767.0f;
        break;
    case 2:  /* float */
        for (i = 0; i < a->size && i < 4; i++)
            out[i] = ((const float *)p)[i];
        break;
    case 4:  /* unsigned byte, normalised, RGBA order */
        for (i = 0; i < a->size && i < 4; i++) out[i] = p[i] / 255.0f;
        break;
    case 5:  /* signed short, not normalised */
        for (i = 0; i < a->size && i < 4; i++)
            out[i] = (float)((const int16_t *)p)[i];
        break;
    case 6: { /* packed 11/11/10, signed and normalised */
        uint32_t v = *(const uint32_t *)p;
        int32_t x = (int32_t)(v << 21) >> 21;
        int32_t y = (int32_t)(v << 10) >> 21;
        int32_t z = (int32_t)(v) >> 22;
        out[0] = x / 1023.0f; out[1] = y / 1023.0f; out[2] = z / 511.0f;
        break;
    }
    default:
        break;
    }
}

/* ---- draw --------------------------------------------------------------- */

static int nv2a_prim(uint32_t p, uint32_t *fan_expand)
{
    *fan_expand = 0;
    switch (p) {
    case PRIM_POINTS:         return NV2A_PRIM_POINTS;
    case PRIM_LINES:          return NV2A_PRIM_LINES;
    case PRIM_LINE_LOOP:      return NV2A_PRIM_LINE_LOOP;
    case PRIM_LINE_STRIP:     return NV2A_PRIM_LINE_STRIP;
    case PRIM_TRIANGLES:      return NV2A_PRIM_TRIANGLES;
    case PRIM_TRIANGLE_STRIP: return NV2A_PRIM_TRIANGLE_STRIP;
    case PRIM_TRIANGLE_FAN:   return NV2A_PRIM_TRIANGLE_FAN;
    case PRIM_POLYGON:        return NV2A_PRIM_TRIANGLE_FAN;
    /* Quads have no core-profile equivalent, so they are
     * expanded into two triangles per quad on the way to the buffer rather
     * than emulated with a geometry shader. */
    case PRIM_QUADS:          *fan_expand = 1; return NV2A_PRIM_TRIANGLES;
    case PRIM_QUAD_STRIP:     *fan_expand = 2; return NV2A_PRIM_TRIANGLES;
    default:                  return 0;
    }
}

/* The same in GL's terms, for the GL-only probes below. */
static GLenum gl_mode_of(int prim)
{
    switch (prim) {
    case NV2A_PRIM_LINES:          return GL_LINES;
    case NV2A_PRIM_LINE_LOOP:      return GL_LINE_LOOP;
    case NV2A_PRIM_LINE_STRIP:     return GL_LINE_STRIP;
    case NV2A_PRIM_TRIANGLE_STRIP: return GL_TRIANGLE_STRIP;
    case NV2A_PRIM_TRIANGLE_FAN:   return GL_TRIANGLE_FAN;
    case NV2A_PRIM_POINTS:         return GL_POINTS;
    default:                       return GL_TRIANGLES;
    }
}

static GLenum gl_blend(uint32_t f)
{
    switch (f) {
    case 0x0000: return GL_ZERO;
    case 0x0001: return GL_ONE;
    case 0x0300: return GL_SRC_COLOR;
    case 0x0301: return GL_ONE_MINUS_SRC_COLOR;
    case 0x0302: return GL_SRC_ALPHA;
    case 0x0303: return GL_ONE_MINUS_SRC_ALPHA;
    case 0x0304: return GL_DST_ALPHA;
    case 0x0305: return GL_ONE_MINUS_DST_ALPHA;
    case 0x0306: return GL_DST_COLOR;
    case 0x0307: return GL_ONE_MINUS_DST_COLOR;
    case 0x0308: return GL_SRC_ALPHA_SATURATE;
    default:     return GL_ONE;
    }
}

static GLenum gl_depth_func(uint32_t f)
{
    switch (f) {
    case 0x0200: return GL_NEVER;   case 0x0201: return GL_LESS;
    case 0x0202: return GL_EQUAL;   case 0x0203: return GL_LEQUAL;
    case 0x0204: return GL_GREATER; case 0x0205: return GL_NOTEQUAL;
    case 0x0206: return GL_GEQUAL;  case 0x0207: return GL_ALWAYS;
    default:     return GL_LEQUAL;
    }
}

/* A depth comparison set here behind the backend's back, turned round when
 * depth is reversed (nv2a_gl_revz), as the backend turns its own. */
static GLenum depth_dir(GLenum f)
{
    if (!nv2a_gl_revz) return f;
    switch (f) {
    case GL_LESS:    return GL_GREATER;
    case GL_LEQUAL:  return GL_GEQUAL;
    case GL_GREATER: return GL_LESS;
    case GL_GEQUAL:  return GL_LEQUAL;
    default:         return f;
    }
}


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

Nv2aRenderState g_draw_rs;   /* the state this draw was given */
static float g_wide_ext[4];  /* its x and y extent, for the draw log */

static void do_draw_body(void);

/* A draw, timed whole for the profile (it has a great many ways out), and
 * every DRAW_STEP_EVERY-th one step by step. */
void do_draw(void)
{
    if (PROF_ON()) {
        static unsigned nth;
        double t0 = prof_now(), t1;
        g_step_on = (nth++ % DRAW_STEP_EVERY) == 0;
        g_step_cur = STEP_SETUP;
        g_step_t = t0;
        do_draw_body();
        t1 = prof_now();
        nv2a_prof.whole_draw += t1 - t0;
        if (g_step_on) {
            nv2a_prof.step[g_step_cur] += t1 - g_step_t;
            nv2a_prof.n_step++;
            g_step_on = 0;
        }
    } else {
        do_draw_body();
    }
}

/* The reversed depth row for the precise depth (nv2a_vsh.c): far * row w
 * minus row z, over the range, in double, so the cancellation near the far
 * end is exact. The far end and range are REVZ_FROM_RANGE's. */
static void ff_revz_row(float out[4])
{
    double far_end, range;
    int c;
    if (S.u.z_clip[1] > S.u.z_clip[0]) {
        far_end = S.u.z_clip[1];
        range = (double)S.u.z_clip[1] - S.u.z_clip[0];
    } else {
        range = S.u.vp_scale[2] != 0.0f ? S.u.vp_scale[2] : 1.0;
        far_end = (double)S.u.vp_off[2] + range;
    }
    for (c = 0; c < 4; c++)
        out[c] = (float)((far_end * S.u.ff_mat[3][c] - S.u.ff_mat[2][c]) / range);
}

/* The posMode a draw's program is given (draw_pos_fog_uniforms, "Which space the
 * program left its position in"): 0, or RECOMP_GL_POSMODE's, 9 asking for
 * one mode per pipeline. */
int draw_pos_mode(void)
{
    const int mode = sw_int(SW_RECOMP_GL_POSMODE);
    return mode == 9 ? (S.xf_mode == NV2A_XF_MODE_FIXED ? 0 : 1) : mode;
}

/* Whether the draw, through program cache slot `slot`, comes through D3D's
 * screen-space (XYZRHW) pass-through program: the title's 2D -- the HUD,
 * text, menus, and its copies of whole frames (nv2a_wide.h). */
int draw_screen_space(int slot)
{
    return S.xf_mode != NV2A_XF_MODE_FIXED
        && nv2a_gl_pcache[slot].inputs == NV2A_WIDE_SCREEN_SPACE_INPUTS;
}

/* RECOMP_GL_STICKYLOG=1: every lit fixed-function draw with no normal
 * array, and the normal it inherits; and the fixed-function draws with
 * no diffuse array whose inherited diffuse is not white. */
static void probe_sticky_unset(uint32_t n)
{
    { static int nl;
      if (sw_given(SW_RECOMP_GL_STICKYLOG) && nl < 120 && S.xf_mode == NV2A_XF_MODE_FIXED) {
          if (S.ff_lighting && !S.attr[2].size) {
              nl++;
              recomp_log("[STICKY] draw %u flip %u lit, no normal array: "
                      "normal (%.3f %.3f %.3f %.3f) n=%u\n", S.draws, S.flips,
                      S.const_attr[2][0], S.const_attr[2][1],
                      S.const_attr[2][2], S.const_attr[2][3], n);
          }
          if (!S.attr[3].size && (S.const_attr[3][0] != 1.0f || S.const_attr[3][1] != 1.0f
                                  || S.const_attr[3][2] != 1.0f || S.const_attr[3][3] != 1.0f)) {
              nl++;
              recomp_log("[STICKY] draw %u flip %u %s, no diffuse array: "
                      "diffuse (%.3f %.3f %.3f %.3f)\n", S.draws, S.flips,
                      S.ff_lighting ? "lit" : "unlit",
                      S.const_attr[3][0], S.const_attr[3][1],
                      S.const_attr[3][2], S.const_attr[3][3]);
          }
      } }
}

/* The debugging filters that leave a draw out, in turn, with texgen_note's
 * (RECOMP_GL_SKIP_TEXGEN) among them: 1 when one does. */
static int draw_left_out(uint32_t n)
{
    /* RECOMP_GL_NO_TEX1: drop every draw that has a second texture stage.
     * JSRF paints its cel shading as a second blended pass over the same
     * geometry, so this shows what is underneath -- which separates "the base
     * pass is wrong" from "the overlay is covering it". */
    { const int no_t1 = sw_given(SW_RECOMP_GL_NO_TEX1);
      if (no_t1 && S.tex[1].enabled) return 1; }
    /* RECOMP_GL_ONLY_UNTEX / _ONLY_TEX: show one half of the frame's draws.
     * Most of this screen is covered by geometry drawn with no texture stage
     * bound, and the question that matters is what that geometry IS -- the
     * city, which would mean we are losing its texture, or sky and effect
     * planes, which are meant to be flat. Drawing one set without the other
     * answers it in one frame. */
    { const int half = sw_given(SW_RECOMP_GL_ONLY_UNTEX) ? 1
                     : sw_given(SW_RECOMP_GL_ONLY_TEX)   ? 2 : 0;
      if (half == 1 && S.psh.tex_bound[0]) return 1;
      if (half == 2 && !S.psh.tex_bound[0]) return 1; }
    /* RECOMP_GL_ONLY_XF=<mode>: draw only the batches that went through one
     * of the two transform pipelines.
     *
     * The scenery is fixed-function and the characters are programmable, so
     * this separates them cleanly -- which is the question behind the people
     * standing in mid-air. Drawing the level alone says whether the surface
     * they should be on is missing; drawing the characters alone says
     * whether they are where the level would have put them. One frame each
     * answers it, and neither answer can be reached by looking at the two
     * drawn on top of each other. */
    { const char *v = sw_text(SW_RECOMP_GL_ONLY_XF);
      const long only_xf = v ? atol(v) : -1;
      if (only_xf >= 0 && (long)S.xf_mode != only_xf) return 1; }
    if (S.xf_mode == NV2A_XF_MODE_FIXED && texgen_note(n)) return 1;
    /* RECOMP_GL_SKIPVOL=1 / =2 (a probe): leave out the shadow volumes drawn
     * by vertex programs (the characters') / by the fixed-function pipeline
     * (the scenery's): the batches that only count in the stencil buffer. */
    { const int sv = sw_int(SW_RECOMP_GL_SKIPVOL);
      if (sv && S.stencil_en && S.stencil_func == 0x207
          && (S.stencil_op[2] == 0x1E02 || S.stencil_op[2] == 0x1E03)
          && (sv == 1) == (S.xf_mode != NV2A_XF_MODE_FIXED)) return 1; }
    /* RECOMP_GL_SKIP_LIT=1: leave out the fixed-function batches the T&L
     * unit lights (=ab: every other displayed frame), to see what they are. */
    { const char *k = sw_text(SW_RECOMP_GL_SKIP_LIT);
      const int sk = !k ? 0 : (*k == 'a' || *k == 'A') ? 2 : 1;
      if (sk && S.xf_mode == NV2A_XF_MODE_FIXED && S.ff_lighting
          && (sk == 1 || (S.frames & 1u))) return 1; }
    return 0;
}

/* RECOMP_GL_ONLY_A0=1 draws only the batches that pick their transform
 * out of the constant palette; =0 draws only the rest.
 *
 * ONLY_XF above splits by transform pipeline, which for this title turns
 * out not to be the interesting line -- almost everything in the 3D
 * scene is programmable, so it separates the 2D screens from the world
 * and nothing else. The line that matters is the one the player drew: the
 * things that move against the things that do not. A moving object picks
 * its matrix with the address register and a piece of the city does not,
 * so that flag is the split, exactly.
 *
 * And it settles the question every theory so far has quietly assumed
 * one way. Draw the world alone and see whether the road under the bus
 * is there. Draw the moving things alone and see where they sit in an
 * empty frame. Five theories have died assuming the objects were
 * misplaced; not one of them checked that the world was complete.
 *
 * 1 when it leaves the draw out. */
static int draw_left_out_slot(int slot)
{
    { const int only_a0 = sw_int(SW_RECOMP_GL_ONLY_A0);   /* -1 unless set */
      if (only_a0 >= 0 && (nv2a_gl_pcache[slot].uses_a0 ? 1 : 0) != only_a0) return 1; }
    return 0;
}

/* RECOMP_GL_STICKYLOG: the draws that read an inherited attribute value
 * different from the one the title last set -- everything the sticky
 * attributes change. A line each for the first few, then a count per
 * attribute every 120 flips. */
static void probe_sticky_inherited(uint32_t n, int slot, uint32_t const_mask)
{
    uint32_t i;
    { const int sl = sw_given(SW_RECOMP_GL_STICKYLOG);
      static int nl; static uint32_t cnt[NUM_ATTRS], since = 0, any;
      if (sl && const_mask) {
          for (i = 0; i < NUM_ATTRS; i++) {
              if (!(const_mask & (1u << i))) continue;
              if (!memcmp(S.const_attr[i], S.const_set[i], sizeof S.const_set[i])) continue;
              cnt[i]++; any = 1;
              /* One line per program and attribute the first time it is
               * seen, with the program's disassembly once per program. */
              { static uint32_t seen_key[64]; static int nseen;
                static int seen_slot[64]; static int nslots;
                uint32_t key = ((uint32_t)slot << 8) | i;
                int q, found = 0;
                for (q = 0; q < nseen; q++) if (seen_key[q] == key) { found = 1; break; }
                if (!found && nseen < 64 && nl < 80) {
                    seen_key[nseen++] = key; nl++;
                    recomp_log("[STICKY] draw %u flip %u %s slot %d start %u n %u attr %u inherited "
                            "(%.3f %.3f %.3f %.3f), set (%.3f %.3f %.3f %.3f); arrays",
                            S.draws, S.flips,
                            S.xf_mode == NV2A_XF_MODE_FIXED ? "ff" : "prog", slot,
                            S.prog_start, n, i,
                            S.const_attr[i][0], S.const_attr[i][1],
                            S.const_attr[i][2], S.const_attr[i][3],
                            S.const_set[i][0], S.const_set[i][1],
                            S.const_set[i][2], S.const_set[i][3]);
                    for (q = 0; q < NUM_ATTRS; q++)
                        if (S.attr[q].size)
                            recomp_log(" v%d(t%u s%u)", q, S.attr[q].type, S.attr[q].size);
                    recomp_log(" inputs %04X\n", nv2a_gl_pcache[slot].inputs);
                    found = 0;
                    for (q = 0; q < nslots; q++) if (seen_slot[q] == slot) { found = 1; break; }
                    if (!found && nslots < 64) {
                        seen_slot[nslots++] = slot;
                        if (nv2a_gl_pcache[slot].dis) recomp_log("%s", nv2a_gl_pcache[slot].dis);
                    }
                } }
          }
      }
      if (sl && any && S.flips - since >= 120u) {
          recomp_log("[STICKY] flips %u..%u, draws reading an inherited value:", since, S.flips);
          for (i = 0; i < NUM_ATTRS; i++)
              if (cnt[i]) recomp_log(" attr%u=%u", i, cnt[i]);
          recomp_log("\n");
          memset(cnt, 0, sizeof cnt); any = 0; since = S.flips;
      } }
}

/*
 * RECOMP_GL_DMACENSUS=1: where every draw's position array is routed.
 *
 * The DMA offset the title puts in SET_VERTEX_DATA_ARRAY_OFFSET is
 * whatever MmGetPhysicalAddress gave it, and here that is the VA itself.
 * A contiguous allocation is a VA in the window (0x80000000 + P, or P if
 * D3D masked it), a heap allocation is a VA from 0x00F80000 up. The
 * resolver decides by "is it below the arena's high-water mark", which
 * is right for P and wrong for a heap VA the moment the arena passes
 * 15.5 MB. Count the draws in each class, with the mark, so the size of
 * the ambiguous class -- heap VA, below the mark, currently read from
 * the window -- is a number and not a theory. For those, also say
 * whether the window bytes it reads are zero (fresh pages: geometry
 * silently absent) and whether the heap bytes it should read are not.
 */
static void probe_dma_census(uint32_t out_n, int inl)
{
    { const int dc = sw_given(SW_RECOMP_GL_DMACENSUS); static uint64_t tri[5], nd[5], zwin, nzheap;
      static uint32_t dlast, mark;
      if (dc && !inl) {
          uint32_t off = S.attr[0].offset; int cls;
          mark = xbox_ContiguousAllocatedBytes();
          if (off & 0x80000000u)      cls = 0;   /* window VA outright */
          else if (off < GL_HEAP_BASE) cls = off < mark ? 1 : 4;
          else                         cls = off < mark ? 2 : 3;
          tri[cls] += out_n / 3; nd[cls]++;
          if (cls == 2) {
              const uint32_t *w = (const uint32_t *)nv2a_gl_guest(XBOX_CONTIG_BASE + off);
              const uint32_t *h = (const uint32_t *)nv2a_gl_guest(off);
              int q, wz = 1, hz = 1;
              for (q = 0; q < 16; q++) { if (w[q]) wz = 0; if (h[q]) hz = 0; }
              zwin += wz; nzheap += !hz;
          }
      }
      if (dc && S.draws - dlast >= 200000u) {
          dlast = S.draws;
          recomp_log("  [DMA] position arrays by route (arena mark %u bytes = 0x%08X, heap from 0x%08X):\n",
                  mark, mark, GL_HEAP_BASE);
          recomp_log("  [DMA]   window VA (bit31)      : %8llu draws %10llu tris\n"
                          "  [DMA]   contiguous offset      : %8llu draws %10llu tris\n"
                          "  [DMA]   HEAP VA BELOW MARK     : %8llu draws %10llu tris  (window bytes zero: %llu, heap bytes nonzero: %llu)\n"
                          "  [DMA]   heap VA above mark     : %8llu draws %10llu tris\n"
                          "  [DMA]   low VA above mark      : %8llu draws %10llu tris\n",
                  (unsigned long long)nd[0], (unsigned long long)tri[0],
                  (unsigned long long)nd[1], (unsigned long long)tri[1],
                  (unsigned long long)nd[2], (unsigned long long)tri[2],
                  (unsigned long long)zwin, (unsigned long long)nzheap,
                  (unsigned long long)nd[3], (unsigned long long)tri[3],
                  (unsigned long long)nd[4], (unsigned long long)tri[4]);
      } }
}

/* The program behind a slot, and the constants it reads, printed once.
 *
 * Every measurement so far has said the texture coordinate arrives in the
 * vertex buffer correct and leaves the shader zero. Between those two
 * facts sits exactly one program, and the only thing it can be doing is
 * transforming the coordinate by constants that are not what the title
 * thinks they are. Printing the instructions and the numbers together is
 * the whole question in one page. */
static void probe_program_dump(const float *vbuf, uint32_t out_n, int slot)
{
    if ((dump_slot() >= 0 && slot == dump_slot())
     || (dump_big() > 0 && (long)out_n >= dump_big())) {
        static int done;
        const char *v = sw_text(SW_RECOMP_GL_DUMP_N), *x = sw_text(SW_RECOMP_GL_DUMP_XF);
        const long want_n = v ? atol(v) : 1, want_xf = x ? atol(x) : -1;
        if (done < want_n && (want_xf < 0 || (long)S.xf_mode == want_xf)) {
            done++;
            recomp_log("===== slot %d, inputs %04X, prog_start %u, "
                    "xf_mode %u, %u verts =====\n",
                    slot, nv2a_gl_pcache[slot].inputs, S.prog_start,
                    S.xf_mode, out_n);
            /* The fixed-function pipeline keeps its matrices in the same
             * constant file the programs read, at slots the hardware fixes:
             * c[0..3] is the composite (model x view x projection) matrix,
             * c[58]/c[59] the viewport scale and offset. Printing them
             * unconditionally says whether a fixed-function batch has a real
             * matrix waiting for it or nothing at all. */
            { int k;
              for (k = 0; k < 4; k++)
                  recomp_log("  CMAT row %d  c[%d] = %12.4f %12.4f %12.4f %12.4f\n",
                          k, k, S.u.c[k][0], S.u.c[k][1],
                          S.u.c[k][2], S.u.c[k][3]);
              recomp_log("  VPSCL  c[58] = %12.4f %12.4f %12.4f %12.4f\n"
                              "  VPOFF  c[59] = %12.4f %12.4f %12.4f %12.4f\n"
                              "  T0MAT  c[68] = %12.4f %12.4f %12.4f %12.4f\n",
                      S.u.c[58][0], S.u.c[58][1], S.u.c[58][2], S.u.c[58][3],
                      S.u.c[59][0], S.u.c[59][1], S.u.c[59][2], S.u.c[59][3],
                      S.u.c[68][0], S.u.c[68][1], S.u.c[68][2], S.u.c[68][3]); }
            if (nv2a_gl_pcache[slot].dis) recomp_log("%s", nv2a_gl_pcache[slot].dis);
            else recomp_log("  (no disassembly kept)\n");
            recomp_log("----- constants this program names -----\n");
            if (nv2a_gl_pcache[slot].dis) {
                const char *q = nv2a_gl_pcache[slot].dis;
                int seen[NV2A_VSH_NUM_CONSTS];
                memset(seen, 0, sizeof seen);
                while ((q = strstr(q, "c[")) != NULL) {
                    int n = atoi(q + 2);
                    q += 2;
                    if (n >= 0 && n < NV2A_VSH_NUM_CONSTS && !seen[n]) {
                        seen[n] = 1;
                        recomp_log("  c[%3d] = %12.5f %12.5f %12.5f %12.5f\n",
                                n, S.u.c[n][0], S.u.c[n][1],
                                S.u.c[n][2], S.u.c[n][3]);
                    }
                }
            }
            /* A program that indexes the constant file through A0 reads
             * constants no "c[" in its text names: print the user range. */
            if (nv2a_gl_pcache[slot].uses_a0) {
                int n;
                recomp_log("----- c[96..135] (the program indexes through A0) -----\n");
                for (n = 96; n < 136 && n < NV2A_VSH_NUM_CONSTS; n++)
                    recomp_log("  c[%3d] = %12.5f %12.5f %12.5f %12.5f\n",
                            n, S.u.c[n][0], S.u.c[n][1], S.u.c[n][2], S.u.c[n][3]);
            }
            recomp_log("----- vertex 0 as fetched -----\n");
            { uint32_t j;
              for (j = 0; j < NUM_ATTRS; j++)
                  if (nv2a_gl_pcache[slot].inputs & (1u << j))
                      recomp_log("  v%-2u = %10.4f %10.4f %10.4f %10.4f"
                              "   (off=%08X type=%u size=%u stride=%u)\n", j,
                              vbuf[j * 4 + 0], vbuf[j * 4 + 1],
                              vbuf[j * 4 + 2], vbuf[j * 4 + 3],
                              S.attr[j].offset, S.attr[j].type,
                              S.attr[j].size, S.attr[j].stride); }
        }
    }
}

/* What the first draws are actually made of. A batch that produces
 * nothing has usually failed before the shader: no position stream, a
 * stride the title never set, or vertices that transform off the
 * surface -- and the raw numbers separate those three in one line. */
static void probe_first_draws(const float *vbuf, uint32_t out_n, int slot, int inl,
                              uint32_t stride_floats)
{
    {
        static int shown;
        if (nv2a_gl_verbose() && shown < 6) {
            uint32_t j;
            shown++;
            if (g_is_gl) {
                GLint fb = 0, vp4[4] = {0,0,0,0}, cp = 0, va = 0;
                glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fb);
                glGetIntegerv(GL_VIEWPORT, vp4);
                glGetIntegerv(GL_CURRENT_PROGRAM, &cp);
                glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &va);
                recomp_log("  [GL] context: fbo=%d (ours %u) viewport=%d,%d %dx%d "
                        "program=%d vao=%d depth=%d blend=%d cull=%d scissor=%d\n",
                        fb, nv2a_gfx_gl_fbo(nv2a_gl_cur_rt), vp4[0], vp4[1], vp4[2], vp4[3], cp, va,
                        glIsEnabled(GL_DEPTH_TEST), glIsEnabled(GL_BLEND),
                        glIsEnabled(GL_CULL_FACE), glIsEnabled(GL_SCISSOR_TEST));
            }
            recomp_log("  [GL] draw prim=%u verts=%u inputs=%04X inline=%d\n",
                    S.prim, out_n, nv2a_gl_pcache[slot].inputs, inl);
            for (j = 0; j < NUM_ATTRS; j++)
                if (S.attr[j].size)
                    recomp_log("        v%u: off=%08X type=%u size=%u stride=%u\n",
                            j, S.attr[j].offset, S.attr[j].type,
                            S.attr[j].size, S.attr[j].stride);
            for (j = 0; j < 3 && j < out_n; j++)
                recomp_log("        vert%u v0=(%.3f %.3f %.3f %.3f)\n", j,
                        vbuf[j * stride_floats + 0], vbuf[j * stride_floats + 1],
                        vbuf[j * stride_floats + 2], vbuf[j * stride_floats + 3]);
            recomp_log("        c[0]=(%.3f %.3f %.3f %.3f) c[1]=(%.3f %.3f %.3f %.3f)\n",
                    S.u.ff_mat[0][0], S.u.ff_mat[0][1], S.u.ff_mat[0][2], S.u.ff_mat[0][3],
                    S.u.c[1][0], S.u.c[1][1], S.u.c[1][2], S.u.c[1][3]);
            recomp_log("        prog_start=%u\n", S.prog_start);
            recomp_log("        c[96..99] rows: "
                    "(%.3f %.3f %.3f %.3f) (%.3f %.3f %.3f %.3f)\n",
                    S.u.c[96][0], S.u.c[96][1], S.u.c[96][2], S.u.c[96][3],
                    S.u.c[97][0], S.u.c[97][1], S.u.c[97][2], S.u.c[97][3]);
            { int nz = 0, first = -1, k;
              for (k = 0; k < NV2A_VSH_NUM_CONSTS; k++)
                  if (S.u.c[k][0] || S.u.c[k][1] || S.u.c[k][2] || S.u.c[k][3]) {
                      if (first < 0) first = k;
                      nz++;
                  }
              recomp_log("        %d non-zero constants, first at c[%d]; "
                      "const_load now %u, prog_load %u\n",
                      nz, first, S.const_load, S.prog_load); }
        }
    }
}

/*
 * The depth range each batch asks for, once per distinct answer.
 *
 * The bone-lookup theory is measured and dead: 64 bad lookups out of
 * 56185, one in nine hundred, which cannot put most of the moving things
 * in this game in the wrong place. So the objects are probably not in
 * the wrong place at all -- they may be in the right place and simply
 * not being HIDDEN by what is in front of them. A bus on a road behind a
 * tower block, drawn over the tower instead of behind it, reads exactly
 * as a bus floating in the sky, and so does a crowd standing on a plaza
 * that should be out of sight behind a building.
 *
 * That is a depth bug, and depth here is per-batch: the title sets
 * NV097_SET_CLIP_MIN and _MAX before nearly every draw, and the shader
 * epilogue maps oPos.z through whichever of those, or the viewport z, it
 * has. A batch that gets the wrong range lands at the wrong depth while
 * everything around it is correct -- which would show up on small
 * dynamic objects and not on the world, because the world is drawn as
 * few large batches that share one range.
 *
 * Printing every distinct range says immediately whether they are sane
 * and few, or wild and many. It is the same cheap question that found
 * the two viewports.
 */
static void probe_depth_ranges(void)
{
    { static uint32_t seenz[24]; static int nseenz;
      uint32_t kz = nv2a_gl_fnv(&S.u.z_clip[0], sizeof S.u.z_clip)
                  ^ (uint32_t)(S.u.vp_scale[2] * 7.0f)
                  ^ ((uint32_t)(S.u.vp_off[2] * 13.0f) * KNUTH_HASH);
      int iz, freshz = 1;
      for (iz = 0; iz < nseenz; iz++) if (seenz[iz] == kz) { freshz = 0; break; }
      if (freshz && nseenz < 24) {
          seenz[nseenz++] = kz;
          recomp_log("  [DEPTH] #%d: clip %.1f..%.1f, viewport z scale "
                  "%.1f offset %.1f -> %s  (test %d func 0x%X write %d)\n",
                  nseenz, S.u.z_clip[0], S.u.z_clip[1],
                  S.u.vp_scale[2], S.u.vp_off[2],
                  S.u.z_clip[1] > S.u.z_clip[0] ? "uses CLIP_MIN/MAX"
                                                : "falls back to the viewport",
                  S.depth_test, S.depth_func, S.depth_mask);
      } }
}

/*
 * Every distinct viewport this title programs, not just the first one.
 *
 * It used to say the first and stop, which was enough while the only
 * question was whether the registers arrived at all. The question now is
 * an orientation one, and orientation lives entirely in the SIGN of the
 * y scale: the epilogue's mode-0 path recovers clip space by dividing by
 * it, so a negative scale flips the picture and a positive one does not.
 * The console's own SetViewport writes a negative one, because screen y
 * counts down while clip y counts up.
 *
 * The 3D scenes come out the right way up and the title's 2D screens --
 * the SEGA logo, the graffiti notice, NOW LOADING -- come out mirrored,
 * from the same renderer and the same read-back flip. Two orientations
 * out of one pipeline means two different viewports, so printing each
 * one as it first appears says which draws get which, and the sign says
 * immediately whether the flip is being applied twice or not at all.
 */
static void probe_viewports(void)
{
    { static uint32_t seen[16]; static int nseen;
      uint32_t k = nv2a_gl_fnv(&S.u.vp_scale[0], sizeof S.u.vp_scale)
                 ^ (nv2a_gl_fnv(&S.u.vp_off[0], sizeof S.u.vp_off) * FNV32_PRIME)
                 ^ (uint32_t)(S.xf_mode * KNUTH_HASH);
      int i, fresh = 1;
      for (i = 0; i < nseen; i++) if (seen[i] == k) { fresh = 0; break; }
      if (fresh && nseen < 16) {
          seen[nseen++] = k;
          recomp_log(
              "  [GL] viewport #%d: scale (%.1f %.1f %.1f) offset (%.1f %.1f %.1f)"
              "  %s  surface 0x%08X %ux%u  %s\n",
              nseen, S.u.vp_scale[0], S.u.vp_scale[1], S.u.vp_scale[2],
              S.u.vp_off[0], S.u.vp_off[1], S.u.vp_off[2],
              S.xf_mode == NV2A_XF_MODE_FIXED ? "fixed-function" : "program",
              S.color_offset, g_fbo_w, g_fbo_h,
              S.u.vp_scale[1] < 0.0f ? "y flips (normal)"
                                     : "Y DOES NOT FLIP <-- mirrored output");
      } }
}

/*
 * RECOMP_GL_DRAWID: paint each draw with its own index instead of its
 * colour, so the finished frame says which draw owns which pixel.
 *
 * Every other diagnostic here reports on a draw chosen by some property
 * -- its size, its program, its textures -- and then asks whether that is
 * the geometry covering the screen. This asks the question the other way
 * round, which is the way it was always worth asking: point at the part
 * of the picture that is wrong and read off who drew it.
 */
/*
 * RECOMP_GL_TINTCLIP: run the middle vertex through the interpreter, work
 * out whether the epilogue's ndc.z leaves [-1,1] -- i.e. whether GL would
 * clip this draw on the near or far plane -- and paint it.
 *
 * Depth clamp forced on did not bring the far road back, and the title
 * both leaves w-buffering off for the scene and asks to CULL past the far
 * plane, so the "far-plane clipping" story is unproven. This settles it by
 * location, not by argument: red for draws GL would clip on z, green for
 * draws that survive. If the missing road fills red, it is clipped and the
 * fix is in the epilogue's z mapping; if the missing road stays empty
 * while red lands elsewhere, that geometry is simply not submitted and the
 * search moves to the pushbuffer.
 */
static void draw_tint(const float *vbuf, uint32_t out_n, int slot, uint32_t stride_floats,
                      const int *attr_at)
{
    { const int tc = sw_given(SW_RECOMP_GL_TINTCLIP);
      if (tc && nv2a_gl_uses(slot, NV2A_U_DRAWTINT) && out_n >= 3
             && S.xf_mode != NV2A_XF_MODE_FIXED) {
          Nv2aVshProgram vp;
          uint32_t pstart = S.prog_start < NV2A_VSH_MAX_INSNS ? S.prog_start : 0;
          int len = nv2a_vsh_decode(S.prog + pstart * 4,
                                    (int)(NV2A_VSH_MAX_INSNS - pstart), &vp);
          int clipped = 0, ok = 0, k2; uint32_t vi2;
          for (vi2 = 0; vi2 < out_n && vi2 < 24; vi2++) {
              float vin[16][4], op[4];
              memset(vin, 0, sizeof vin);
              for (k2 = 0; k2 < NUM_ATTRS; k2++) {
                  if (attr_at[k2] >= 0)
                      memcpy(vin[k2], &vbuf[(size_t)vi2 * stride_floats
                                            + attr_at[k2]], 16);
                  else memcpy(vin[k2], S.const_attr[k2], 16);
              }
              if (!nv2a_vsh_interp(&vp, vin, S.u.c, op)) continue;
              /* The epilogue's own z mapping, mode 0: ndc.z from the clip
               * range, then compared against the clip volume in [-1,1]. */
              { float z01 = (S.u.z_clip[1] > S.u.z_clip[0])
                          ? (op[2] - S.u.z_clip[0]) / (S.u.z_clip[1] - S.u.z_clip[0])
                          : op[2] / 16777215.0f;
                float ndcz = z01 * 2.0f - 1.0f;   /* GL clip is [-w,w]/[-1,1] */
                if (ndcz < -1.001f || ndcz > 1.001f) clipped++; else ok++; }
          }
          nv2a_gl_uni4f(NV2A_U_DRAWTINT,
                      clipped > ok ? 0.95f : 0.1f,
                      clipped > ok ? 0.1f  : 0.9f, 0.1f, 1.0f);
          return;
      } }
    if (nv2a_gl_uses(slot, NV2A_U_DRAWTINT)) {
        const int drawid = sw_given(SW_RECOMP_GL_DRAWID);
        const char *v = sw_text(SW_RECOMP_GL_TINT_XF);
        int tintxf = v ? atoi(v) : 0;
        const int tintge = sw_given(SW_RECOMP_GL_TINT_GEQUAL);
        if (v && !tintxf) tintxf = 1;
        /* RECOMP_GL_TINT_GEQUAL: paint every draw that asks for the inverted
         * depth comparison red, and leave the rest alone.
         *
         * A sixth of all triangles are drawn with GEQUAL -- "farther wins" --
         * in the same buffer as the LEQUAL ones. On real hardware that is
         * only sane if those draws carry an inverted z, or are meant to fill
         * only where nothing nearer has been drawn (a backdrop). In this
         * renderer, with z not inverted for them, GEQUAL geometry passes the
         * test exactly where it is FARTHER than what is already there --
         * which is a way to get far things painted over near things, and is
         * therefore worth seeing. Red says what they are. */
        if (tintge) {
            /* Flat colours, since the tint replaces the combiner: GEQUAL in
             * red, everything else in a grey that still shows its shape. */
            if (S.depth_func == 0x206)
                nv2a_gl_uni4f(NV2A_U_DRAWTINT, 0.9f, 0.1f, 0.1f, 1.0f);
            else
                nv2a_gl_uni4f(NV2A_U_DRAWTINT, 0.35f, 0.35f, 0.4f, 1.0f);
        } else if (tintxf) {
            /* Which pipeline drew which surface, in one frame.
             *
             * Filtering one pipeline out answers the same question but
             * changes the timing enough to destabilise the run -- three
             * attempts in a row died before the scene appeared. Tinting keeps
             * every draw and every GL call exactly where they were, and the
             * picture still separates the two: the hardware T&L unit's
             * geometry comes out green, the programmable one's red. If the
             * characters are standing on nothing, the space beneath them is
             * empty of green. */
            /* RECOMP_GL_TINT_XF=2 marks only the programmable geometry and
             * leaves the rest of the picture alone, which is what is wanted
             * once the question is "where is that character standing"
             * rather than "which pipeline drew this surface". */
            int fixed = (S.xf_mode == NV2A_XF_MODE_FIXED);
            /* RECOMP_GL_TINT_XF=3: mark the programmable geometry, but leave
             * the full-screen quad that composites the frame alone.
             *
             * Tinting every programmable draw turned the displayed frame
             * uniformly red and said nothing, because the last thing drawn
             * into the display buffer is a four-vertex quad that samples the
             * off-screen surface the scene was built in -- and that quad is
             * programmable too. Excluding the small quads keeps the picture
             * and marks the characters, the traffic and the effects, which is
             * the comparison that was wanted. */
            if (tintxf == 3) {
                if (fixed || out_n <= 6)
                    nv2a_gl_uni4f(NV2A_U_DRAWTINT,
                                1.0f, 1.0f, 1.0f, 1.0f);
                else
                    nv2a_gl_uni4f(NV2A_U_DRAWTINT,
                                3.0f, 0.2f, 0.2f, 1.0f);
            } else if (tintxf == 2) {
                if (fixed) nv2a_gl_uni4f(NV2A_U_DRAWTINT,
                                       1.0f, 1.0f, 1.0f, 1.0f);
                else       nv2a_gl_uni4f(NV2A_U_DRAWTINT,
                                       3.0f, 0.2f, 0.2f, 1.0f);
            } else
            nv2a_gl_uni4f(NV2A_U_DRAWTINT,
                        fixed ? 0.25f : 1.0f, fixed ? 1.0f : 0.25f,
                        0.25f, 1.0f);
        } else if (drawid) {
            uint32_t i = S.since_present;
            nv2a_gl_uni4f(NV2A_U_DRAWTINT,
                        (i & 0xFF) / 255.0f, ((i >> 8) & 0xFF) / 255.0f,
                        0.0f, 1.0f);
        } else {
            nv2a_gl_uni4f(NV2A_U_DRAWTINT, 1.0f, 0.0f, 1.0f, 1.0f);
        }
    }
}

    /* [PASS]: every draw while nv2a_gl_trace_frames() is active, and the
     * first draws that use a BUMPENVMAP stage: what each stage samples,
     * from where, and the bump matrices. */
static void draw_probes_textures(const int srcslot[4])
{
    { static int bump_said;
      int bump = 0, k;
      for (k = 1; k < 4; k++)
          if (S.psh.tex_bound[k] && (S.psh.tex_mode[k] == 6 || S.psh.tex_mode[k] == 7)) bump = 1;
      if ((g_pass_trace_until && S.frames < g_pass_trace_until)
       || (bump && bump_said < 12)) {
          char line[1400]; int len = 0;
          if (bump) bump_said++;
          len += snprintf(line + len, sizeof line - len,
                  "[PASS] f%u d%u surf %08X %ux%u prim %u n %u modes %05X blend %d %X/%X ztest %d cm %08X comb %08X |",
                  S.frames, S.draws, S.color_offset, S.clip_w, S.clip_h, S.prim,
                  S.inline_count ? S.inline_count : S.idx_count,
                  S.shader_stage_prog, S.blend_enable, S.blend_src, S.blend_dst,
                  S.depth_test, S.color_mask, S.psh.control);
          for (k = 0; k < 4; k++) {
              const TexStage *t = &S.tex[k];
              if (!S.psh.tex_bound[k]) continue;
              len += snprintf(line + len, sizeof line - len,
                      " t%d %08X %ux%u c%02X p%u f%08X a%08X %s", k, t->offset,
                      t->width, t->height, t->color, t->pitch, t->filter, t->addr,
                      srcslot[k] >= 0 ? "FBO" : "mem");
              if (S.psh.tex_mode[k] == 6 || S.psh.tex_mode[k] == 7)
                  len += snprintf(line + len, sizeof line - len,
                          " bump<-t%d m(%.4f %.4f %.4f %.4f) s%.3f o%.3f",
                          S.psh.bump_src[k], t->bump_mat[0], t->bump_mat[1],
                          t->bump_mat[2], t->bump_mat[3], t->bump_scale, t->bump_off);
              if (len >= (int)sizeof line - 1) break;
          }
          recomp_log("%s\n", line);
      } }
}

    /*
     * The far crowd is not floating. It is far away, at ground level, and
     * drawn on top of the nearer buildings that should hide it.
     *
     * Cropping one frame into near and far halves made it plain. Near:
     * everything correct. Far: a horizontal line of pedestrians at
     * mid-frame overlapping the building facades, buses in a line above
     * them. For a camera at street level, distant ground projects to the
     * horizon and the horizon is mid-frame -- so a line of people at
     * mid-frame is exactly what a crowd on a distant street looks like.
     * They are placed right. They are simply not being occluded.
     *
     * Buildings occlude each other correctly, which is what hid this all
     * day: I checked that the depth RANGE was uniform and never checked
     * whether the world and the entities are drawn with the same depth
     * STATE. The world drawn without writing depth, or the buffer cleared
     * between the world pass and the entity pass, or the entities drawn
     * with the test off -- any of those gives this picture and leaves
     * building-on-building occlusion intact.
     *
     * Two things here. RECOMP_GL_DEPTHCENSUS counts draws and triangles
     * by the depth state the title actually asked for, split by whether
     * the program indexes the constant palette (entities) or not (mostly
     * world). RECOMP_GL_FORCE_DEPTH ignores the title and turns the test
     * and the write on for every draw: if the far crowd goes behind the
     * buildings, the state is the bug and the census says which draws.
     */
static void draw_depth_views(Nv2aRenderState *rs, int slot, uint32_t out_n)
{
    { const int census = sw_given(SW_RECOMP_GL_DEPTHCENSUS),
                force  = sw_given(SW_RECOMP_GL_FORCE_DEPTH);
      if (census) {
          /* And WHICH SURFACE each class is drawn into.
           *
           * Forcing the depth state on for every draw changed nothing,
           * so the state is not it. But the frame is built off-screen
           * and composited into the display by a full-screen quad -- and
           * a quad copies colour, not depth. If the world goes into one
           * surface and the entities into another, the display's depth
           * buffer never holds the world's depth, the entities are tested
           * against an empty buffer, and nothing ever occludes them. That
           * is this bug exactly, and it survives any depth STATE because
           * the two classes are never in the same buffer to be compared.
           * The surface offset in the key says whether that is what is
           * happening. */
          enum { DC = 32 };
          static struct { int t, f, m, a0, wb; uint32_t surf, cm;
                          uint64_t draws, tris; } dc[DC];
          static int ndc; static uint32_t last;
          int a0 = (slot >= 0 && nv2a_gl_pcache[slot].uses_a0) ? 1 : 0, i;
          for (i = 0; i < ndc; i++)
              if (dc[i].t == S.depth_test && dc[i].f == S.depth_func
               && dc[i].m == S.depth_mask && dc[i].a0 == a0
               && dc[i].surf == S.color_offset
               && dc[i].cm == S.color_mask
               && dc[i].wb == (int)S.psh.w_buffer) break;
          if (i == ndc && ndc < DC) { dc[ndc].t = S.depth_test;
              dc[ndc].f = S.depth_func; dc[ndc].m = S.depth_mask;
              dc[ndc].a0 = a0; dc[ndc].surf = S.color_offset;
              dc[ndc].cm = S.color_mask; dc[ndc].wb = (int)S.psh.w_buffer;
              ndc++; }
          if (i < ndc) { dc[i].draws++; dc[i].tris += out_n / 3; }
          if (S.draws - last >= 150000u) {
              last = S.draws;
              recomp_log("  [DCENSUS] depth state by draw class and "
                      "surface:\n");
              for (i = 0; i < ndc; i++)
                  recomp_log("  [DCENSUS]   surface %08X  %-3s %s test=%d "
                          "func=0x%03X zwrite=%2d colour=%08X   %8llu draws %10llu tris\n",
                          dc[i].surf, dc[i].a0 ? "A0" : "  ",
                          dc[i].wb ? "W-BUF" : "z    ",
                          dc[i].t, dc[i].f, dc[i].m, dc[i].cm,
                          (unsigned long long)dc[i].draws,
                          (unsigned long long)dc[i].tris);
          }
      }
      if (force) { rs->depth_test = 1; rs->depth_write = 1;
                   rs->depth_func = 0x203; /* LEQUAL */ }
      /* RECOMP_GL_GEQUAL_AS_LEQUAL: draw the "farther wins" class as if
       * it were "nearer wins".
       *
       * Tinted red, that class does not appear in a single frame -- and
       * a sixth of the run's triangles do not vanish by accident. With
       * their z not inverted, GEQUAL passes only where the fragment is
       * FARTHER than what the buffer already holds, which against a
       * buffer cleared to far and filled by nearer LEQUAL geometry is
       * almost nowhere. So the whole class is being thrown away. If it
       * is the road decks, this puts them back under the buses. */
      { const int ge2le = sw_given(SW_RECOMP_GL_GEQUAL_AS_LEQUAL);
        if (ge2le && rs->depth_func == 0x206) rs->depth_func = 0x203; }
    }
}

/* The first array batches' extents, and their first attribute, with
 * nv2a_gl_verbose(). */
static void probe_array_batch(const float *vbuf, uint32_t out_n, int inl, uint32_t stride_floats)
{
    {
        static int shown;
        if (nv2a_gl_verbose() && !inl && shown < 8) {
            float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
            uint32_t j; int k;
            shown++;
            for (j = 0; j < out_n; j++)
                for (k = 0; k < 3; k++) {
                    float v = vbuf[j * stride_floats + k];
                    if (v < lo[k]) lo[k] = v;
                    if (v > hi[k]) hi[k] = v;
                }
            recomp_log("  [GL] array batch: %u verts v0 x[%.1f..%.1f] "
                    "y[%.1f..%.1f] z[%.1f..%.1f] attr0(off=%08X type=%u size=%u "
                    "stride=%u) depth=%d func=%04X zclear=%08X\n",
                    out_n, lo[0], hi[0], lo[1], hi[1], lo[2], hi[2],
                    S.attr[0].offset, S.attr[0].type, S.attr[0].size,
                    S.attr[0].stride, S.depth_test, S.depth_func,
                    S.clear_zstencil);
        }
    }
}

/* RECOMP_GL_DUMP_Z=1: what the transform actually produces, in numbers.
 *
 * The depth buffer holds the whole scene inside a millionth of its range,
 * and there are two ways that happens: the composite matrix leaves z in
 * D3D's [0,1] clip range while the epilogue divides it by the viewport's
 * z scale of 16,777,215 as though it were already in screen units, or the
 * matrix really does scale it and something else loses it. Multiplying one
 * real vertex by the matrix on the CPU says which, and costs one line. */
static void probe_dump_z(const float *vbuf, uint32_t out_n, uint32_t stride_floats, const int *attr_at)
{
    { const int dz = sw_given(SW_RECOMP_GL_DUMP_Z); static int shown;
      if (dz && shown < 10 && out_n > 16 && attr_at[0] == 0
          && S.xf_mode == NV2A_XF_MODE_FIXED && S.draws > 20000) {
          const float *v = &vbuf[0];
          float px = v[0]*S.u.ff_mat[0][0] + v[1]*S.u.ff_mat[0][1]
                   + v[2]*S.u.ff_mat[0][2] + v[3]*S.u.ff_mat[0][3];
          float py = v[0]*S.u.ff_mat[1][0] + v[1]*S.u.ff_mat[1][1]
                   + v[2]*S.u.ff_mat[1][2] + v[3]*S.u.ff_mat[1][3];
          float pz = v[0]*S.u.ff_mat[2][0] + v[1]*S.u.ff_mat[2][1]
                   + v[2]*S.u.ff_mat[2][2] + v[3]*S.u.ff_mat[2][3];
          float pw = v[0]*S.u.ff_mat[3][0] + v[1]*S.u.ff_mat[3][1]
                   + v[2]*S.u.ff_mat[3][2] + v[3]*S.u.ff_mat[3][3];
          /* The whole batch, not one vertex, and only the vertices that
           * land on screen: an off-screen vertex sits at whatever the
           * projection does to something behind the camera, and averaging
           * those in says nothing about the depth range the scene occupies. */
          { uint32_t q; float zlo = 1e30f, zhi = -1e30f, wlo = 1e30f, whi = -1e30f; int on = 0;
            for (q = 0; q < out_n; q++) {
                const float *vv = &vbuf[q * stride_floats];
                float ax = vv[0]*S.u.ff_mat[0][0] + vv[1]*S.u.ff_mat[0][1]
                         + vv[2]*S.u.ff_mat[0][2] + vv[3]*S.u.ff_mat[0][3];
                float ay = vv[0]*S.u.ff_mat[1][0] + vv[1]*S.u.ff_mat[1][1]
                         + vv[2]*S.u.ff_mat[1][2] + vv[3]*S.u.ff_mat[1][3];
                float az = vv[0]*S.u.ff_mat[2][0] + vv[1]*S.u.ff_mat[2][1]
                         + vv[2]*S.u.ff_mat[2][2] + vv[3]*S.u.ff_mat[2][3];
                float aw = vv[0]*S.u.ff_mat[3][0] + vv[1]*S.u.ff_mat[3][1]
                         + vv[2]*S.u.ff_mat[3][2] + vv[3]*S.u.ff_mat[3][3];
                float sx, sy, sz;
                if (aw <= 0.0f) continue;
                sx = ax/aw; sy = ay/aw; sz = az/aw;
                if (sx < 0 || sx > 640 || sy < 0 || sy > 480) continue;
                on++;
                if (sz < zlo) zlo = sz;
                if (sz > zhi) zhi = sz;
                if (aw < wlo) wlo = aw;
                if (aw > whi) whi = aw;
            }
            if (on)
                recomp_log("  [Z] batch of %u: %d on screen, "
                        "z/w %.0f..%.0f  -> depth %.6f..%.6f  "
                        "(%.4f%% of the range); w %.3f..%.3f (w-buffer %s)\n",
                        out_n, on, (double)zlo, (double)zhi,
                        (double)(zlo/16777215.0f), (double)(zhi/16777215.0f),
                        (double)(100.0f*(zhi-zlo)/16777215.0f),
                        (double)wlo, (double)whi, S.psh.w_buffer ? "on" : "off");
          }
          if (!shown)
              recomp_log("  [Z] composite matrix rows:\n"
                  "  [Z]   (%.4f %.4f %.4f %.4f)\n"
                  "  [Z]   (%.4f %.4f %.4f %.4f)\n"
                  "  [Z]   (%.4f %.4f %.4f %.4f)\n"
                  "  [Z]   (%.4f %.4f %.4f %.4f)\n",
                  S.u.ff_mat[0][0],S.u.ff_mat[0][1],S.u.ff_mat[0][2],S.u.ff_mat[0][3],
                  S.u.ff_mat[1][0],S.u.ff_mat[1][1],S.u.ff_mat[1][2],S.u.ff_mat[1][3],
                  S.u.ff_mat[2][0],S.u.ff_mat[2][1],S.u.ff_mat[2][2],S.u.ff_mat[2][3],
                  S.u.ff_mat[3][0],S.u.ff_mat[3][1],S.u.ff_mat[3][2],S.u.ff_mat[3][3]);
          shown++;
          recomp_log("  [Z] xf=%u v0=(%.2f %.2f %.2f %.2f) -> "
                  "p=(%.2f %.2f %.4f %.4f)  p/w=(%.1f %.1f %.6f)  "
                  "ndc.z=%.6f\n", S.xf_mode, v[0], v[1], v[2], v[3],
                  px, py, pz, pw,
                  pw != 0 ? px/pw : 0.0f, pw != 0 ? py/pw : 0.0f,
                  pw != 0 ? pz/pw : 0.0f,
                  pw != 0 ? 2.0f * (pz/pw) / 16777215.0f - 1.0f : 0.0f);
      } }
}

/* The full-screen black curtain.
 *
 * One draw is responsible for the black tutorial: four vertices covering
 * exactly the viewport, no texture on any stage, diffuse RGB zero, alpha
 * around 0.93, blended SRC_ALPHA/ONE_MINUS_SRC_ALPHA. It takes the frame
 * from a mean of 80 to a mean of 5, which is black to the eye, and the
 * HUD drawn after it survives -- exactly what the picture shows.
 *
 * What is wanted here is what its alpha does over time: a fade that
 * ramps and stops is a different bug from one that never ramps.
 *
 * RECOMP_GL_CURTAIN=log   report the alpha once a second
 */
static void probe_curtain(const float *vbuf, uint32_t out_n, uint32_t stride_floats, const int *attr_at)
{
    { const int mode_c = sw_given(SW_RECOMP_GL_CURTAIN);
      if (mode_c && out_n == 4 && S.blend_enable
          && !S.tex[0].enabled && !S.tex[1].enabled
          && attr_at[3] >= 0 && attr_at[0] >= 0) {
          const float *c = &vbuf[(size_t)attr_at[3]];
          const float *p0 = &vbuf[(size_t)attr_at[0]];
          const float *p3 = &vbuf[(size_t)3 * stride_floats + (size_t)attr_at[0]];
          if (c[0] == 0.0f && c[1] == 0.0f && c[2] == 0.0f && c[3] > 0.05f
              && p0[0] == 0.0f && p0[1] == 0.0f
              && p3[0] >= 320.0f && p3[1] >= 240.0f) {
              static double last; static unsigned seen;
              static uint32_t cur_frame = 0xFFFFFFFFu, per_frame, worst;
              static float first_alpha;
              double now = prof_now();
              seen++;
              /* How many times PER FRAME, not per second.
               *
               * This is the question that decides what the bug is. One quad
               * at alpha 0.93 dims a frame to 7%, which is dark but not
               * black; the same quad drawn three times leaves 0.03%, which is
               * black. A per-second count cannot tell those apart, and a
               * per-second count is what the first version of this printed.
               * If the answer is one, the alpha itself is wrong; if it is
               * more than one, the title is asking for one curtain and this
               * renderer is drawing several. */
              if (S.frames != cur_frame) {
                  if (per_frame > worst) worst = per_frame;
                  cur_frame = S.frames; per_frame = 0; first_alpha = c[3];
              }
              per_frame++;
              if (now - last > 1.0) {
                  last = now;
                  /* What it was TRYING to sample.
                   *
                   * This quad carries texture coordinates spanning the whole
                   * screen, which a fade to black has no use for. That is the
                   * shape of a composite -- the offscreen surface being drawn
                   * back over the display -- and the character draws all go to
                   * surface 0x00084000 while the display framebuffer is
                   * 0x001B2000. If this quad is the blit that brings that
                   * surface across, then leaving it out would remove the
                   * characters too, and the real bug is that its source is
                   * not being bound. Print every stage's offset even when the
                   * stage reads as disabled, because "disabled" is exactly
                   * what the broken case would look like. */
                  recomp_log("  [CURTAIN] full-screen quad %ux%u: "
                          "alpha %.3f, %u this frame (worst %u), %u total | "
                          "tex0 en=%d off=%08X %ux%u fmt=%08X | tex1 en=%d "
                          "off=%08X | surf=%08X | stencil %u func %X ref %X op %X/%X/%X"
                          " | blend %04X/%04X depth %d/%d func %X z %.1f w %.3f cm %08X\n",
                          (unsigned)p3[0], (unsigned)p3[1], c[3],
                          per_frame, worst, seen,
                          S.tex[0].enabled, S.tex[0].offset,
                          S.tex[0].width, S.tex[0].height, S.tex[0].format,
                          S.tex[1].enabled, S.tex[1].offset, S.color_offset,
                          S.stencil_en, S.stencil_func, S.stencil_ref,
                          S.stencil_op[0], S.stencil_op[1], S.stencil_op[2],
                          S.blend_src, S.blend_dst, S.depth_test, S.depth_mask,
                          (unsigned)S.depth_func, p0[2], p0[3], S.color_mask);
                  (void)first_alpha;
              }
          }
      } }
}

/* Draws per program, for THIS frame.
 *
 * The question that should have been asked first: which programs draw in
 * the attract scene and not in the tutorial? The slots present in one and
 * missing in the other name the missing objects directly. Counting per
 * frame rather than per run is what makes the comparison honest -- runs
 * diverge, so two runs compared by dump number are two different scenes,
 * which is exactly the mistake that cost a day. Written out beside the
 * screenshot, so the census and the picture are the same frame. */
static void probe_slot_census(int slot)
{
    if (slot >= 0 && slot < SLOTCENSUS_MAX) g_slot_draws[slot]++;
}

/* Which surface each CLASS of geometry is drawn into.
 *
 * The characters in the tutorial are submitted, positioned sensibly,
 * correctly transformed, textured and blended -- and invisible. Every one
 * of those checks verifies that a draw is well formed; none of them asks
 * whether it is going to the surface that ends up on screen. Every
 * character draw logged so far says surf=00084000, and the display
 * framebuffer in the same run is 0x001B2000. If the world goes to one and
 * the movers to another, that is the entire bug and nothing else needs
 * explaining.
 *
 * Split by mover vs world, because that is the split that matters, and
 * printed every five seconds so a playthrough produces it without any
 * switches. */
static void probe_surfaces(int slot)
{
    { static struct { uint32_t surf; unsigned long mover, world; } cls[8];
      static int ncls; static double last_cls;
      int mover = (slot >= 0 && nv2a_gl_pcache[slot].uses_a0
                   && S.xf_mode != NV2A_XF_MODE_FIXED);
      int ci;
      double now_cls = g_probe_now;
      for (ci = 0; ci < ncls; ci++) if (cls[ci].surf == S.color_offset) break;
      if (ci == ncls && ncls < 8) { cls[ncls].surf = S.color_offset; ncls++; }
      if (ci < ncls) { if (mover) cls[ci].mover++; else cls[ci].world++; }
      if (now_cls - last_cls > 5.0) {
          last_cls = now_cls;
          for (ci = 0; ci < ncls; ci++)
              recomp_log("  [SURFACE] %08X: %lu mover draws, %lu world "
                      "draws\n", cls[ci].surf, cls[ci].mover, cls[ci].world);
      } }
}

/* Where the movers are being PUT, once every few seconds, always on.
 *
 * The player's reading of the tutorial is that the characters are in the
 * wrong place rather than missing, and that is a different bug from
 * everything tested so far -- every check to date has verified that the
 * machinery is correct, never that the answer it produces is sensible.
 * The object matrix's fourth column is the world position, so printing it
 * for a few movers says immediately whether they are standing next to the
 * camera or a kilometre underground.
 *
 * Always on and rate-limited rather than behind a switch, because the
 * scripted input reaches the tutorial perhaps one run in four while he
 * reaches it every time. Instrumentation he can produce by playing is
 * worth more than instrumentation only I can trigger. */
static void probe_mover_pos(uint32_t out_n, int slot, const VtxLive *live, int nlive,
                            const int *attr_at)
{
    if (slot >= 0 && nv2a_gl_pcache[slot].uses_a0 && out_n >= 3
        && S.xf_mode != NV2A_XF_MODE_FIXED) {
        static double last_pos; static int per_burst;
        double now_pos = g_probe_now;
        if (now_pos - last_pos > 5.0) { last_pos = now_pos; per_burst = 0; }
        if (per_burst < 4 && now_pos - last_pos < 0.25) {
            Nv2aVshProgram vp2;
            uint32_t ps2 = S.prog_start < NV2A_VSH_MAX_INSNS ? S.prog_start : 0;
            int len2 = nv2a_vsh_decode(S.prog + ps2 * 4,
                                       (int)(NV2A_VSH_MAX_INSNS - ps2), &vp2);
            int q3, base3 = -1, a0s3[8], na3, k3;
            float vin3[16][4];
            for (q3 = 0; q3 < len2; q3++)
                if (vp2.insns[q3].rel_addr) { base3 = vp2.insns[q3].const_index; break; }
            if (base3 >= 0) {
                /* The draw's first vertex, converted here: a draw from the
                 * vertex cache has no converted copy in vbuf to read. */
                float v03[NUM_ATTRS * 4];
                vtx_convert(live, nlive, S.idx[0], v03);
                memset(vin3, 0, sizeof vin3);
                for (k3 = 0; k3 < NUM_ATTRS; k3++) {
                    if (attr_at[k3] >= 0)
                        memcpy(vin3[k3], &v03[attr_at[k3]], 16);
                    else memcpy(vin3[k3], S.const_attr[k3], 16);
                }
                na3 = nv2a_vsh_interp_a0(&vp2, vin3, S.u.c, a0s3, 8);
                if (na3 > 0) {
                    int idx3 = base3 + a0s3[0];
                    if (idx3 >= 0 && idx3 + 3 < NV2A_VSH_NUM_CONSTS) {
                        per_burst++;
                        /* Position alone was not enough: the tutorial's
                         * characters turned out to be placed perfectly
                         * sensibly and still not appear. The same programs
                         * (343, 525, 1893) draw VISIBLE characters on the
                         * attract screen, so whatever differs is state, and
                         * the only way to find it is to print the state on
                         * both sides and diff them. Everything that decides
                         * whether a fragment survives goes on the line. */
                        { float dif3[4] = {0,0,0,0};
                          if (attr_at[3] >= 0) memcpy(dif3, &v03[attr_at[3]], 16);
                          else memcpy(dif3, S.const_attr[3], 16);
                        recomp_log("  [MOVERPOS] slot %4d verts %4u A0=%d "
                                "c[%d] -> world (%.1f %.1f %.1f) | diffuse "
                                "(%.2f %.2f %.2f a=%.2f) | blend=%d(%04X/%04X) "
                                "alphatest=%d func=%04X ref=%.2f | depth=%d/%04X "
                                "write=%d | tex0=%d fmt=%08X %ux%u | surf=%08X "
                                "prim=%u cull=%d/%04X\n",
                                slot, out_n, a0s3[0], idx3,
                                S.u.c[idx3][3], S.u.c[idx3+1][3], S.u.c[idx3+2][3],
                                dif3[0], dif3[1], dif3[2], dif3[3],
                                S.blend_enable, S.blend_src, S.blend_dst,
                                S.alpha_test, (unsigned)S.alpha_func, S.alpha_ref,
                                S.depth_test, S.depth_func, S.depth_mask,
                                S.tex[0].enabled, S.tex[0].format,
                                S.tex[0].width, S.tex[0].height,
                                S.color_offset, S.prim,
                                S.cull_enable, S.cull_face); }
                    }
                }
            }
        }
    }
}

/* [SINTAB] -- is the game's sine table still a sine table?
 *
 * Every joint rotation in this title goes through a 4096-entry table of
 * (sin, cos) pairs that sub_0014C910 builds once at start-up, in memory
 * it gets from VirtualAlloc, and whose address it leaves at 0x264BA4.
 * The characters' skeletons come out folded -- a spine bent a hundred
 * and thirteen degrees -- in the tutorial but not on the title screen,
 * and the player sees them twitch. A table that something else later writes
 * over produces exactly that: correct early, garbage afterwards, and a
 * different garbage every frame as the other owner keeps writing.
 *
 * Two checks. Every five seconds, compare all 4096 entries with the true
 * values and say how many are wrong. And the first time the table exists,
 * arm the store watch on it (RECOMP_WATCH_SINTAB=1): the generator has
 * finished by then, so any writer the watch reports is the culprit. */
static void probe_sine_table(void)
{
    { static double last_st; static int armed_st;
      extern uint32_t g_recomp_watch_lo, g_recomp_watch_span;
      uint32_t tab = *(const uint32_t *)nv2a_gl_guest(0x264BA4);
      double now_st = g_probe_now;
      if (tab && !armed_st && sw_given(SW_RECOMP_WATCH_SINTAB)) {
          g_recomp_watch_lo = tab; g_recomp_watch_span = 0x8000;
          armed_st = 1;
          recomp_log("  [SINTAB] table at %08X; store watch armed on it\n", tab);
      }
      if (tab && now_st - last_st > 5.0) {
          const float *t = (const float *)nv2a_gl_guest(tab);
          int bad = 0, first = -1, i;
          last_st = now_st;
          for (i = 0; i < 4096; i++) {
              double a = 2.0 * 3.14159265358979323846 * i / 4096.0;
              if (fabs(t[2*i] - sin(a)) > 0.002 || fabs(t[2*i+1] - cos(a)) > 0.002) {
                  if (first < 0) first = i;
                  bad++;
              }
          }
          recomp_log("  [SINTAB] table at %08X: %d of 4096 entries wrong",
                  tab, bad);
          if (first >= 0)
              recomp_log(" (first at %d: sin %.4f cos %.4f, should be %.4f"
                      " %.4f)", first, t[2*first], t[2*first+1],
                      sin(2.0 * 3.14159265358979323846 * first / 4096.0),
                      cos(2.0 * 3.14159265358979323846 * first / 4096.0));
          recomp_log("\n");
      } }
}

/* Character batches in the frame being built, for a capture that aims
 * itself. Guessing a present number to dump at has now missed twice --
 * 9000 was the title screen, 16000 a loading screen -- and each miss
 * costs a three-minute run. A frame with several big skinned batches in
 * it IS the tutorial, so let the frame say so. */
static void probe_frame_chars(uint32_t n, int slot)
{
    if (slot >= 0 && nv2a_gl_pcache[slot].uses_a0 && n >= 150
        && S.xf_mode != NV2A_XF_MODE_FIXED) g_frame_chars++;
}

/* [PIPE] -- how much geometry each transform path draws, and how big.
 *
 * Every probe in this file skips fixed-function draws, so that half of
 * the renderer has never been measured at all. It also has a known hole:
 * a batch the title asks the hardware to LIGHT gets `oD0 = v3.rgb +
 * litAmbient`, and litAmbient is zero unless someone sets an environment
 * variable -- there is no lighting in the fixed-function path. Anything
 * substantial drawn that way would come out unlit, which for a character
 * means a dark silhouette. Whether that matters depends entirely on
 * whether characters are ever drawn this way, and nothing so far has
 * asked. Count the draws and their sizes on both paths. */
static void probe_pipes(uint32_t n)
{
    { static double last_pipe; static unsigned long fixed_n, prog_n;
      static unsigned long fixed_big, prog_big;
      double now_pipe = g_probe_now;
      if (S.xf_mode == NV2A_XF_MODE_FIXED) {
          fixed_n++; if (n >= 150) fixed_big++;
      } else {
          prog_n++;  if (n >= 150) prog_big++;
      }
      if (now_pipe - last_pipe > 5.0) {
          last_pipe = now_pipe;
          recomp_log("  [PIPE] fixed-function %lu draws (%lu of them 150+"
                  " verts) | programmable %lu draws (%lu of them 150+ verts)\n",
                  fixed_n, fixed_big, prog_n, prog_big);
      } }
}

/* ---- [MOVERBOX] and RECOMP_GL_XRAY ---------------------------------
 *
 * Every theory so far rested on one premise: that programs 343, 525 and
 * 1893 draw VISIBLE characters on the attract screen, so the machinery
 * must work and only the tutorial's state can be wrong. The attract
 * reference run settles that the premise is false. It compiles four
 * programs, not one of which indexes the constant palette, and its
 * surface census counts zero palette-indexed draws in the entire run.
 * Nothing in this port has ever rendered a skinned mesh visibly. The
 * skinning path itself is the suspect; the tutorial is simply the first
 * scene that uses it, which is also why it would fail on every level.
 *
 * Two measurements, in one run, that cannot both come back ambiguous.
 *
 * [MOVERBOX] runs the CPU interpreter over a sample of the draw's REAL
 * vertices rather than vertex zero alone. The generated GLSL is checked
 * against that interpreter instruction by instruction, so it is a
 * faithful stand-in for what the GPU computes. It reports the clip-space
 * box the whole mesh occupies, how many vertices fall behind the eye, how
 * many land on screen, and how many distinct addresses the ARL produces
 * across the sample. Vertex zero cannot distinguish a correctly placed
 * mesh from one whose every other vertex is flung across the map by a bad
 * bone index; the box can. A world draw is measured identically in the
 * same burst, as a control.
 *
 * RECOMP_GL_XRAY (1 by default here) draws every palette-indexed batch
 * with blending off, alpha test off, culling off and the depth comparison
 * always passing -- every way a fragment can be discarded, removed. If
 * the characters appear, the geometry was always right and the loss is in
 * the pixel path. If they still do not, no pixel state was ever the
 * problem. One glance answers it.
 */
/* 1 when the x-ray drew the draw, which is then not drawn again. */
static int probe_movers(const float *vbuf, uint32_t out_n, int mode, int slot,
                        uint32_t stride_floats, const int *attr_at)
{
    { int is_mover = (slot >= 0 && nv2a_gl_pcache[slot].uses_a0
                      && S.xf_mode != NV2A_XF_MODE_FIXED);
      static double last_box; static int box_mover, box_world;
      int probe_this = 0;
      { double now_box = g_probe_now;
        if (now_box - last_box > 5.0) { last_box = now_box;
                                        box_mover = 0; box_world = 0; } }
      /* RECOMP_GL_CHARDIAG=1 turns on everything in this block. It runs a
       * CPU interpreter over sampled vertices, reads back occlusion queries
       * (a GPU stall) and prints a great deal, so it stays off in the build
       * that is actually played. */
      const int chardiag = sw_given(SW_RECOMP_GL_CHARDIAG);
      if (chardiag && out_n >= 3 && slot >= 0 && S.xf_mode != NV2A_XF_MODE_FIXED
          /* Characters, not street furniture. Every burst so far was spent
           * on two-bone lamp posts and bollards, because they are drawn first
           * and the budget ran out before a skater arrived. A character batch
           * is hundreds of vertices; a prop is a few dozen. */
          && (is_mover ? (box_mover < 12 && out_n >= 150) : box_world < 8)) {
          Nv2aVshProgram vpb;
          uint32_t psb = S.prog_start < NV2A_VSH_MAX_INSNS ? S.prog_start : 0;
          int lenb = nv2a_vsh_decode(S.prog + psb * 4,
                                     (int)(NV2A_VSH_MAX_INSNS - psb), &vpb);
          float vinb[16][4], opb[4];
          float lo[3], hi[3], wlo = 1e30f, whi = -1e30f;
          int kb, nb = 0, behind = 0, onscr = 0, a0seen[16], na0 = 0;
          uint32_t qb, step = out_n > 64u ? out_n / 64u : 1u;
          lo[0] = lo[1] = lo[2] =  1e30f;
          hi[0] = hi[1] = hi[2] = -1e30f;
          if (is_mover) box_mover++; else box_world++;
          probe_this = 1;
          for (qb = 0; qb < out_n; qb += step) {
              int a0s[8], nas, j;
              memset(vinb, 0, sizeof vinb);
              for (kb = 0; kb < NUM_ATTRS; kb++) {
                  if (attr_at[kb] >= 0)
                      memcpy(vinb[kb], &vbuf[(size_t)qb * stride_floats
                                             + attr_at[kb]], 16);
                  else memcpy(vinb[kb], S.const_attr[kb], 16);
              }
              nas = nv2a_vsh_interp_a0(&vpb, vinb, S.u.c, a0s, 8);
              for (j = 0; j < nas; j++) {
                  int f, dup = 0;
                  for (f = 0; f < na0; f++)
                      if (a0seen[f] == a0s[j]) { dup = 1; break; }
                  if (!dup && na0 < 16) a0seen[na0++] = a0s[j];
              }
              if (!nv2a_vsh_interp(&vpb, vinb, S.u.c, opb)) continue;
              nb++;
              if (opb[3] < wlo) wlo = opb[3];
              if (opb[3] > whi) whi = opb[3];
              if (opb[3] <= 0.0f) behind++;
              /* The epilogue's arithmetic, not a guess at it.
               *
               * Dividing oPos by w here was wrong and produced depths in the
               * tens of thousands, which reads as "clipped" and is not what
               * the shader does: this title's programs apply the viewport
               * themselves, so oPos.xyz arrives already in screen space and
               * the epilogue only undoes the viewport to get back to NDC.
               * Copying its three lines exactly is the only way the number
               * printed here is the number the GPU used. */
              { float n3[3]; int a;
                n3[0] = (opb[0] - S.u.vp_off[0])
                      / (S.u.vp_scale[0] != 0.0f ? S.u.vp_scale[0] : 1.0f);
                n3[1] = (opb[1] - S.u.vp_off[1])
                      / (S.u.vp_scale[1] != 0.0f ? S.u.vp_scale[1] : 1.0f);
                n3[2] = (S.u.z_clip[1] > S.u.z_clip[0])
                      ? (opb[2] - S.u.z_clip[0])
                        / (S.u.z_clip[1] - S.u.z_clip[0])
                      : opb[2];
                for (a = 0; a < 3; a++) {
                    if (n3[a] < lo[a]) lo[a] = n3[a];
                    if (n3[a] > hi[a]) hi[a] = n3[a];
                }
                if (n3[0] >= -1.0f && n3[0] <= 1.0f
                 && n3[1] >= -1.0f && n3[1] <= 1.0f) onscr++; }
          }
          if (nb > 0) {
              int f;
              /* What the mesh looks like BEFORE any transform, and what the
               * title fed in to build it.
               *
               * The batches that come out right have one bone; the batches
               * that vanish have up to sixteen, and their whole mesh lands
               * inside a handful of pixels -- a 1428-vertex character inside
               * a 6x12 box is not far away, it is collapsed. Either the
               * object-space positions arrive collapsed, which is a vertex
               * decode problem, or they arrive as a character and the blend
               * collapses them, which is the palette. The input attributes
               * and the raw v0 extent separate those two, and nothing
               * printed so far has looked at either. */
              { float p0lo[3], p0hi[3]; int a2; uint32_t q2;
                p0lo[0] = p0lo[1] = p0lo[2] =  1e30f;
                p0hi[0] = p0hi[1] = p0hi[2] = -1e30f;
                for (q2 = 0; q2 < out_n; q2 += step) {
                    const float *pv = attr_at[0] >= 0
                        ? &vbuf[(size_t)q2 * stride_floats + attr_at[0]]
                        : S.const_attr[0];
                    for (a2 = 0; a2 < 3; a2++) {
                        if (pv[a2] < p0lo[a2]) p0lo[a2] = pv[a2];
                        if (pv[a2] > p0hi[a2]) p0hi[a2] = pv[a2];
                    }
                }
                recomp_log("  [VERTIN]  %-5s slot %4d | v0 object space"
                        " x[%.2f %.2f] y[%.2f %.2f] z[%.2f %.2f] | attrs:",
                        is_mover ? "MOVER" : "world", slot,
                        p0lo[0], p0hi[0], p0lo[1], p0hi[1], p0lo[2], p0hi[2]);
                for (a2 = 0; a2 < NUM_ATTRS; a2++) {
                    const Attr *ad = &S.attr[a2];
                    if (attr_at[a2] >= 0)
                        recomp_log(" v%d=type%u/size%u/stride%u",
                                a2, ad->type, ad->size, ad->stride);
                    else if (nv2a_gl_pcache[slot].inputs & (1u << a2))
                        recomp_log(" v%d=const(%.2f %.2f %.2f %.2f)", a2,
                                S.const_attr[a2][0], S.const_attr[a2][1],
                                S.const_attr[a2][2], S.const_attr[a2][3]);
                }
                /* The scale test.
                 *
                 * A perspective camera has one focal length in pixels, and
                 * every object in the frame obeys it: something h units tall
                 * at distance w covers h * f / w pixels. Turned around,
                 * f = pixels * w / units is the SAME number for every draw in
                 * the frame, whatever its distance and whatever its size.
                 * Printing it per draw makes a mis-scaled batch obvious
                 * without needing to know the camera: world geometry agrees
                 * with itself and sets the reference, and anything that
                 * disagrees is being drawn at the wrong size. That matters
                 * here because the player's reading of the x-ray was "far away or
                 * not where expected", and too small is what too far away
                 * looks like.
                 *
                 * (An object matrix carrying its own scale shifts this, so a
                 * few percent means nothing. A factor of two or three does.) */
                { float du = p0hi[1] - p0lo[1];
                  float dn = hi[1] - lo[1];
                  float wm = 0.5f * (wlo + whi);
                  if (du > 0.05f && dn > 0.0f && wm > 0.0f)
                      recomp_log(" | focal %.0f px",
                              dn * 0.5f * (float)g_fbo_h * wm / du);
                }
                recomp_log("\n"); }

              /* [BONES] -- every matrix this batch actually reads.
               *
               * The player's screenshots settle what the numbers could not. The
               * dog renders correctly. A GG renders too -- but perhaps a
               * third of the size it should be, lying flat on the pavement
               * with its limbs splayed. Two speaking characters are absent
               * from their own dialogue shots. That is not a missing draw,
               * a rejected fragment or a misplaced object: that is a
               * skeleton being posed wrongly, and the simple models that
               * survive are the ones with few bones.
               *
               * So print the palette entries themselves, one per distinct
               * address the ARL produced, with the length of each basis
               * vector and the determinant. A rigid bone matrix has three
               * unit-length rows and a determinant of +1. A row that is
               * short flattens whatever it drives; a determinant near zero
               * collapses the limb; a wrong row order lays a character on
               * the floor -- which is the picture. */
              /* [POSE] -- the character's real dimensions, in world space.
               *
               * "Lying down" is a reading of a screenshot; this is the
               * measurement. Skin each sampled vertex on the CPU with the
               * first bone its own program selects, and take the extent of
               * the result. A standing character is about seventeen units
               * tall and two or three deep. One that is seventeen units long
               * along the ground and three tall is face down, and the number
               * says so without anyone having to squint at a frame. */
              if (is_mover && na0 > 0) {
                  int base_p = -1, q5;
                  for (q5 = 0; q5 < lenb; q5++)
                      if (vpb.insns[q5].rel_addr) {
                          base_p = vpb.insns[q5].const_index; break;
                      }
                  if (base_p >= 0) {
                      float wlo2[3], whi2[3]; int any = 0, a5;
                      uint32_t q6;
                      wlo2[0] = wlo2[1] = wlo2[2] =  1e30f;
                      whi2[0] = whi2[1] = whi2[2] = -1e30f;
                      for (q6 = 0; q6 < out_n; q6 += step) {
                          int a0s2[8], nas2, kk, idx2;
                          float vv[16][4], wp[3];
                          memset(vv, 0, sizeof vv);
                          for (kk = 0; kk < NUM_ATTRS; kk++) {
                              if (attr_at[kk] >= 0)
                                  memcpy(vv[kk], &vbuf[(size_t)q6 * stride_floats
                                                       + attr_at[kk]], 16);
                              else memcpy(vv[kk], S.const_attr[kk], 16);
                          }
                          nas2 = nv2a_vsh_interp_a0(&vpb, vv, S.u.c, a0s2, 8);
                          if (nas2 < 1) continue;
                          idx2 = base_p + a0s2[0];
                          if (idx2 < 0 || idx2 + 2 >= NV2A_VSH_NUM_CONSTS) continue;
                          for (a5 = 0; a5 < 3; a5++)
                              wp[a5] = S.u.c[idx2+a5][0] * vv[0][0]
                                     + S.u.c[idx2+a5][1] * vv[0][1]
                                     + S.u.c[idx2+a5][2] * vv[0][2]
                                     + S.u.c[idx2+a5][3];
                          any = 1;
                          for (a5 = 0; a5 < 3; a5++) {
                              if (wp[a5] < wlo2[a5]) wlo2[a5] = wp[a5];
                              if (wp[a5] > whi2[a5]) whi2[a5] = wp[a5];
                          }
                      }
                      if (any)
                          recomp_log("  [POSE]    slot %4d %2d bones:"
                                  " world size %.1f wide x %.1f tall x %.1f"
                                  " deep, centred (%.0f %.0f %.0f)\n",
                                  slot, na0,
                                  whi2[0] - wlo2[0], whi2[1] - wlo2[1],
                                  whi2[2] - wlo2[2],
                                  0.5f * (wlo2[0] + whi2[0]),
                                  0.5f * (wlo2[1] + whi2[1]),
                                  0.5f * (wlo2[2] + whi2[2]));
                  }
              }
              if (is_mover && na0 > 0) {
                  int bi, base_c = -1, q4;
                  for (q4 = 0; q4 < lenb; q4++)
                      if (vpb.insns[q4].rel_addr) {
                          base_c = vpb.insns[q4].const_index; break;
                      }
                  recomp_log("  [BONES]   slot %4d base c[%d], %d bones\n",
                          slot, base_c, na0);
                  for (bi = 0; bi < na0 && bi < 6 && base_c >= 0; bi++) {
                      int idx = base_c + a0seen[bi], r2;
                      float len[3], det;
                      if (idx < 0 || idx + 3 >= NV2A_VSH_NUM_CONSTS) {
                          recomp_log("  [BONES]     A0=%d -> c[%d] OUT OF"
                                  " RANGE\n", a0seen[bi], idx);
                          continue;
                      }
                      for (r2 = 0; r2 < 3; r2++) {
                          const float *rw = S.u.c[idx + r2];
                          len[r2] = sqrtf(rw[0]*rw[0] + rw[1]*rw[1] + rw[2]*rw[2]);
                      }
                      { const float *a = S.u.c[idx], *b2 = S.u.c[idx+1],
                                    *c2 = S.u.c[idx+2];
                        det = a[0]*(b2[1]*c2[2] - b2[2]*c2[1])
                            - a[1]*(b2[0]*c2[2] - b2[2]*c2[0])
                            + a[2]*(b2[0]*c2[1] - b2[1]*c2[0]); }
                      recomp_log("  [BONES]     A0=%3d c[%3d..%3d] row"
                              " lengths %.3f %.3f %.3f det %+.3f | translation"
                              " (%.2f %.2f %.2f) | row3 (%.2f %.2f %.2f %.2f)\n",
                              a0seen[bi], idx, idx + 3,
                              len[0], len[1], len[2], det,
                              S.u.c[idx][3], S.u.c[idx+1][3], S.u.c[idx+2][3],
                              S.u.c[idx+3][0], S.u.c[idx+3][1],
                              S.u.c[idx+3][2], S.u.c[idx+3][3]);
                  }
              }
              /* [VPCHK] -- the viewport the PROGRAM applied versus the one the
               * epilogue removes.
               *
               * In Corn's dialogue shot every character batch lands at the
               * right distance and dead centre horizontally, but with NDC y
               * between -1 and -3.5: below the bottom of the screen. This
               * title's programs apply a viewport themselves, from their own
               * constants, and the epilogue then undoes it using the hardware
               * viewport REGISTERS. Those two only have to disagree once --
               * say for a letterboxed cutscene, whose black bars are exactly
               * what that shot has -- for everything drawn by a program to
               * slide vertically while the fixed-function world, which does
               * its own divide, stays put. Print both, and the raw position
               * of vertex zero, for every probed draw. */
              { float vin0[16][4], op0[4]; int k0;
                memset(vin0, 0, sizeof vin0);
                for (k0 = 0; k0 < NUM_ATTRS; k0++) {
                    if (attr_at[k0] >= 0)
                        memcpy(vin0[k0], &vbuf[(size_t)attr_at[k0]], 16);
                    else memcpy(vin0[k0], S.const_attr[k0], 16);
                }
                if (nv2a_vsh_interp(&vpb, vin0, S.u.c, op0))
                    recomp_log("  [VPCHK] %-5s slot %4d | raw oPos (%.2f %.2f"
                            " %.1f w=%.3f) | c58 (%.2f %.2f %.1f %.2f) c59 (%.2f"
                            " %.2f %.1f %.2f) | regs scale (%.1f %.1f) off (%.1f"
                            " %.1f)\n", is_mover ? "MOVER" : "world", slot,
                            op0[0], op0[1], op0[2], op0[3],
                            S.u.c[58][0], S.u.c[58][1], S.u.c[58][2], S.u.c[58][3],
                            S.u.c[59][0], S.u.c[59][1], S.u.c[59][2], S.u.c[59][3],
                            S.u.vp_scale[0], S.u.vp_scale[1],
                            S.u.vp_off[0], S.u.vp_off[1]); }

              /* [CAMDUMP] -- the program and every constant it reads, once in
               * a dialogue close-up and once on the title screen.
               *
               * The viewport the program applies matches the registers, so
               * the epilogue is innocent: it is the program itself that puts
               * Corn's vertices at screen y 823 and 2468 on a 480-line frame.
               * A program only knows the camera through its constants, so the
               * constants are the question. Same program, same slot, two
               * scenes -- one where the characters land correctly and one
               * where they fall off the bottom -- and a diff of what it read. */
              { static int shown_close, shown_far;
                float wv = 0.0f;
                { float vin1[16][4], op1[4]; int k1;
                  memset(vin1, 0, sizeof vin1);
                  for (k1 = 0; k1 < NUM_ATTRS; k1++) {
                      if (attr_at[k1] >= 0)
                          memcpy(vin1[k1], &vbuf[(size_t)attr_at[k1]], 16);
                      else memcpy(vin1[k1], S.const_attr[k1], 16);
                  }
                  if (nv2a_vsh_interp(&vpb, vin1, S.u.c, op1)) wv = op1[3]; }
                if (is_mover && slot == 343
                    && ((wv > 0.0f && wv < 20.0f && shown_close < 2)
                     || (wv > 100.0f && shown_far < 1))) {
                    if (wv < 20.0f) shown_close++; else shown_far++;
                    recomp_log("===== CAMDUMP slot %d %s (vertex 0 w=%.2f)"
                            " =====\n", slot, wv < 20.0f ? "DIALOGUE" : "TITLE",
                            wv);
                    if (nv2a_gl_pcache[slot].dis) recomp_log("%s", nv2a_gl_pcache[slot].dis);
                    recomp_log("----- non-palette constants it names -----\n");
                    if (nv2a_gl_pcache[slot].dis) {
                        const char *q = nv2a_gl_pcache[slot].dis;
                        int seen2[NV2A_VSH_NUM_CONSTS];
                        memset(seen2, 0, sizeof seen2);
                        while ((q = strstr(q, "c[")) != NULL) {
                            int n2 = atoi(q + 2);
                            q += 2;
                            if (n2 >= 0 && n2 < 107 && !seen2[n2]) {
                                seen2[n2] = 1;
                                recomp_log("  c[%3d] = %12.5f %12.5f %12.5f"
                                        " %12.5f\n", n2, S.u.c[n2][0],
                                        S.u.c[n2][1], S.u.c[n2][2], S.u.c[n2][3]);
                            }
                        }
                    }
                    recomp_log("----- fixed-function composite (the world's"
                            " camera) -----\n");
                    { int r3;
                      for (r3 = 0; r3 < 4; r3++)
                          recomp_log("  ff[%d] = %12.5f %12.5f %12.5f"
                                  " %12.5f\n", r3, S.u.ff_mat[r3][0],
                                  S.u.ff_mat[r3][1], S.u.ff_mat[r3][2],
                                  S.u.ff_mat[r3][3]); }
                    /* Where the model's own up axis points, as the camera
                     * sees it. The palette maps model space straight to view
                     * space (the projection in c[103..106] carries no
                     * rotation), so column 1 of a bone matrix IS the model's
                     * up direction in camera terms. Upright relative to the
                     * camera reads (0, 1, 0); a character lying on the ground
                     * in front of it reads (0, 0, +-1). */
                    { int bi2;
                      for (bi2 = 0; bi2 < na0 && bi2 < 4; bi2++) {
                          int ix = 107 + a0seen[bi2];
                          if (ix < 0 || ix + 2 >= NV2A_VSH_NUM_CONSTS) continue;
                          recomp_log("  bone A0=%2d: model up -> view (%.3f"
                                  " %.3f %.3f)  model fwd -> view (%.3f %.3f"
                                  " %.3f)  at (%.1f %.1f %.1f)\n", a0seen[bi2],
                                  S.u.c[ix][1], S.u.c[ix+1][1], S.u.c[ix+2][1],
                                  S.u.c[ix][2], S.u.c[ix+1][2], S.u.c[ix+2][2],
                                  S.u.c[ix][3], S.u.c[ix+1][3], S.u.c[ix+2][3]);
                      } }
                    /* [FINDMAT] removed: it scanned all of guest RAM and
                     * faulted on the first unmapped page, which crashed the
                     * game at the first dialogue close-up. It found what it
                     * was for -- the constant shadow at 0x19BD98. */
                    recomp_log("===== end CAMDUMP =====\n");
                } }

              /* [DIST] -- how far everything in the frame is from the eye.
               *
               * The characters measure 16 units tall in world space, standing,
               * with clean bones -- so they are modelled and posed correctly
               * and they render about twenty pixels tall only because they sit
               * 150 to 800 units away. Either that is where they belong, or
               * they are being placed far behind where the camera expects
               * them. The world geometry settles it: the pavement directly
               * under the camera in the player's screenshots is a few units away,
               * so if world draws reach small distances and no skinned draw
               * ever does, the characters are in the wrong place. Printed for
               * a wide sample of both, one burst every five seconds. */
              /* Does this program write the fog output at all, and what is
               * the fog state around it? The isolated render -- characters
               * alone on black -- showed vehicles and trees in full colour
               * and every humanoid as a near-black silhouette, which is a
               * colour fault, not a geometry one. The combiner's fog register
               * is the one input that can black out a whole batch, so print
               * who writes it. */
              /* [RIG] -- is each bone driving one part of the body?
               *
               * In a correct rig the vertices that share a bone are a
               * contiguous lump of the model: an upper arm, a shin, the head.
               * If the per-vertex bone index is being decoded wrongly, the
               * vertices on any given bone are scattered over the whole mesh
               * instead, and the character comes out as a splayed tangle with
               * roughly the right overall size -- which is precisely what
               * the player's fourth screenshot shows, and which every measurement
               * of bounding boxes and bone matrices so far would call healthy.
               *
               * So measure it: group the sampled vertices by the address
               * their own program's ARL produces, and print how large a slice
               * of the model each bone covers. A bone whose vertices span the
               * entire model is the bug, stated as a number. */
              if (is_mover && na0 > 3) {
                  float mdl[3], mlo[3], mhi[3]; int b2, a7; uint32_t q9;
                  mlo[0] = mlo[1] = mlo[2] =  1e30f;
                  mhi[0] = mhi[1] = mhi[2] = -1e30f;
                  for (q9 = 0; q9 < out_n; q9 += step) {
                      const float *pv2 = attr_at[0] >= 0
                          ? &vbuf[(size_t)q9 * stride_floats + attr_at[0]]
                          : S.const_attr[0];
                      for (a7 = 0; a7 < 3; a7++) {
                          if (pv2[a7] < mlo[a7]) mlo[a7] = pv2[a7];
                          if (pv2[a7] > mhi[a7]) mhi[a7] = pv2[a7];
                      }
                  }
                  mdl[0] = mhi[0] - mlo[0];
                  mdl[1] = mhi[1] - mlo[1];
                  mdl[2] = mhi[2] - mlo[2];
                  recomp_log("  [RIG]    slot %4d, model %.1f x %.1f x"
                          " %.1f, %d bones:\n", slot, mdl[0], mdl[1], mdl[2],
                          na0);
                  for (b2 = 0; b2 < na0 && b2 < 6; b2++) {
                      float blo[3], bhi[3]; int n2 = 0, a6; uint32_t q8;
                      blo[0] = blo[1] = blo[2] =  1e30f;
                      bhi[0] = bhi[1] = bhi[2] = -1e30f;
                      for (q8 = 0; q8 < out_n; q8 += step) {
                          int a0s3[8], nas3, kk3;
                          float vv3[16][4];
                          memset(vv3, 0, sizeof vv3);
                          for (kk3 = 0; kk3 < NUM_ATTRS; kk3++) {
                              if (attr_at[kk3] >= 0)
                                  memcpy(vv3[kk3], &vbuf[(size_t)q8 * stride_floats
                                                         + attr_at[kk3]], 16);
                              else memcpy(vv3[kk3], S.const_attr[kk3], 16);
                          }
                          nas3 = nv2a_vsh_interp_a0(&vpb, vv3, S.u.c, a0s3, 8);
                          if (nas3 < 1 || a0s3[0] != a0seen[b2]) continue;
                          n2++;
                          for (a6 = 0; a6 < 3; a6++) {
                              if (vv3[0][a6] < blo[a6]) blo[a6] = vv3[0][a6];
                              if (vv3[0][a6] > bhi[a6]) bhi[a6] = vv3[0][a6];
                          }
                      }
                      if (n2 > 0)
                          recomp_log("  [RIG]      bone A0=%3d drives %3d"
                                  " verts spanning %.1f x %.1f x %.1f  (%.0f%%"
                                  " of the model's height)\n",
                                  a0seen[b2], n2, bhi[0]-blo[0], bhi[1]-blo[1],
                                  bhi[2]-blo[2],
                                  mdl[1] > 0.01f
                                      ? 100.0f * (bhi[1]-blo[1]) / mdl[1] : 0.0f);
                  }
              }

              /* [COLOUR] -- what the program hands the combiner.
               *
               * Rendering the skinned draws alone on black showed the answer
               * the statistics never could: vehicles and trees come out in
               * full colour and every humanoid comes out a near-black
               * silhouette. So the fault is the colour, and the colour that
               * matters is the vertex diffuse the program computes. Print it
               * for the same vertex whose position was just interpreted, with
               * specular and fog beside it, for skinned draws and world
               * draws alike so the two can be compared directly. */
              { float d0[4], d1[4], fg[4]; int kc;
                float vinc[16][4], opc[4]; int kk2;
                memset(vinc, 0, sizeof vinc);
                for (kk2 = 0; kk2 < NUM_ATTRS; kk2++) {
                    if (attr_at[kk2] >= 0)
                        memcpy(vinc[kk2], &vbuf[(size_t)attr_at[kk2]], 16);
                    else memcpy(vinc[kk2], S.const_attr[kk2], 16);
                }
                nv2a_vsh_interp(&vpb, vinc, S.u.c, opc);
                for (kc = 0; kc < 4; kc++) {
                    d0[kc] = g_interp_out[NV2A_OREG_DIFFUSE][kc];
                    d1[kc] = g_interp_out[NV2A_OREG_SPECULAR][kc];
                    fg[kc] = g_interp_out[NV2A_OREG_FOG][kc];
                }
                recomp_log("  [COLOUR] %-5s slot %4d: diffuse"
                        " (%.3f %.3f %.3f a=%.3f)%s specular"
                        " (%.3f %.3f %.3f) fog %.3f%s | combiner %05X"
                        " tex0 %d\n",
                        is_mover ? "MOVER" : "world", slot,
                        d0[0], d0[1], d0[2], d0[3],
                        (g_interp_written & (1u << NV2A_OREG_DIFFUSE))
                            ? "" : " [NOT WRITTEN]",
                        d1[0], d1[1], d1[2], fg[0],
                        (g_interp_written & (1u << NV2A_OREG_FOG))
                            ? "" : " [NOT WRITTEN]",
                        S.shader_stage_prog, S.tex[0].enabled); }

              { int writes_fog = 0, q7;
                for (q7 = 0; q7 < lenb; q7++)
                    if ((vpb.insns[q7].mac_mask && vpb.insns[q7].mac_temp == NV2A_OREG_FOG)
                     || (vpb.insns[q7].out_mask && vpb.insns[q7].out_reg == NV2A_OREG_FOG))
                        { writes_fog = 1; break; }
                recomp_log("  [DIST] %-5s slot %4d verts %5u: distance"
                        " %.0f..%.0f | writes fog: %s | fog enable %d colour"
                        " %08X\n", is_mover ? "MOVER" : "world", slot,
                        out_n, wlo, whi, writes_fog ? "yes" : "NO",
                        S.fog_enable, S.fog_color); }
              recomp_log("  [MOVERBOX] %-5s slot %4d verts %5u sampled %3d"
                      " | ndc x[%6.2f %6.2f] y[%6.2f %6.2f] z[%.6f %.6f]"
                      " w[%9.2f %9.2f] | behind %3d onscreen %3d | prog %3d"
                      " | A0 x%d (", is_mover ? "MOVER" : "world", slot,
                      out_n, nb, lo[0], hi[0], lo[1], hi[1], lo[2], hi[2],
                      wlo, whi, behind, onscr, lenb, na0);
              for (f = 0; f < na0 && f < 8; f++)
                  recomp_log("%s%d", f ? "," : "", a0seen[f]);
              recomp_log(") | blend=%d(%04X/%04X) at=%d/%04X ref=%.2f"
                      " depth=%d/%04X w=%d tex0=%d cull=%d/%04X/%04X"
                      " surf=%08X prim=%u\n",
                      S.blend_enable, S.blend_src, S.blend_dst,
                      S.alpha_test, (unsigned)S.alpha_func, S.alpha_ref,
                      S.depth_test, S.depth_func, S.depth_mask,
                      S.tex[0].enabled, S.cull_enable, S.cull_face,
                      S.front_face, S.color_offset, S.prim);
          }
      }

      /* [SAMPLES] -- how many fragments actually survive, counted by the
       * hardware rather than argued about.
       *
       * Everything upstream of the rasteriser now checks out: the bone
       * indices vary per vertex, the mesh lands on screen, the pixel state
       * the title asks for is identical to the state of world geometry that
       * renders. So the question is no longer "is it drawn" but "what
       * happens to its fragments", and an occlusion query answers exactly
       * that: it counts the samples that reach the depth test, after
       * culling, after the fragment shader's alpha-test discard.
       *
       * Twice, for the same batch. Once with the state the title asked for,
       * once with every reject removed. Zero and zero means nothing is being
       * rasterised at all and the loss is earlier than this. Zero and a large
       * number names the per-fragment path and, between the two probes, which
       * switch in it. A large number twice means the characters ARE being
       * painted and are either the wrong colour or painted over afterwards.
       *
       * Both probes write to neither colour nor depth, so the frame they
       * measure is the frame that would have been drawn anyway.
       */
      /* (OpenGL only: an occlusion query is a GL object, and the probe sets
       * GL state behind the device's back and puts it back afterwards.) */
      if (g_is_gl && probe_this && !g_surf_lost && slot >= 0) {
          GLuint qo = 0;
          glGenQueries(1, &qo);
          if (qo) {
              /* The four switches are settled: the alpha test rejects
               * nothing (as-drawn and no-alphatest counts are identical on
               * every batch), depth rejects a little, culling about half, and
               * hundreds to tens of thousands of fragments DO reach the
               * framebuffer. Yet the characters are invisible, and removing
               * blending is what makes them appear. So the fragments are
               * being blended to nothing: SRC_ALPHA/ONE_MINUS_SRC_ALPHA with
               * an alpha just above zero passes an alpha test of "> 0" and
               * still contributes nothing to the picture.
               *
               * The same occlusion query measures that alpha for free. Run
               * the batch with the test set to "greater than t" for a ladder
               * of thresholds and the surviving counts ARE the histogram of
               * the combiner's output alpha -- no readback, no guessing. */
              int af = S.alpha_test ? (S.alpha_func - 0x0200 + 1) : 0;
              /* Alpha turned out to be innocent too: the histogram runs
               * above 0.9 on almost every batch. Depth is the only switch
               * whose removal changes the counts -- but "the depth test
               * rejects it" is not yet a bug, because a character genuinely
               * behind a building SHOULD be rejected.
               *
               * What separates the two is where the character sits relative
               * to what is already in the buffer, and five depth comparisons
               * measure that directly: ALWAYS is the area the mesh covers,
               * and the LESS/GREATER pair says which side of the existing
               * depth it lands on. Nearer than what is there and still
               * rejected is impossible; farther than everything, for a
               * character standing in the foreground, names the culprit as
               * whatever wrote that depth. */
              static const GLenum dfn[5] = { GL_ALWAYS, GL_LEQUAL, GL_LESS,
                                             GL_GEQUAL, GL_GREATER };
              unsigned r[5]; int pass;
              static const char *names[5] = { "covers", "<=(as drawn)",
                                              "nearer", ">=", "farther" };
              glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
              glDepthMask(GL_FALSE);
              for (pass = 0; pass < 5; pass++) {
                  /* One switch at a time, then all of them, so the counts
                   * name the culprit instead of merely proving there is one.
                   * Each pass starts from the state the title asked for. */
                  if (S.depth_test) { glEnable(GL_DEPTH_TEST);
                                      glDepthFunc(depth_dir(gl_depth_func((uint32_t)S.depth_func))); }
                  else glDisable(GL_DEPTH_TEST);
                  if (S.cull_enable) glEnable(GL_CULL_FACE);
                  else glDisable(GL_CULL_FACE);
                  if (nv2a_gl_uses(slot, NV2A_U_ALPHAFUNC))
                      G->uniform_i(NV2A_U_ALPHAFUNC, af);
                  /* Every pass uses "greater than t" so the counts are
                   * directly comparable; culling stays off throughout so a
                   * back face does not masquerade as a transparent one. */
                  glDisable(GL_CULL_FACE);
                  if (nv2a_gl_uses(slot, NV2A_U_ALPHAFUNC))
                      G->uniform_i(NV2A_U_ALPHAFUNC, 0);
                  glEnable(GL_DEPTH_TEST);
                  glDepthFunc(depth_dir(dfn[pass]));

                  r[pass] = 0;
                  glBeginQuery(GL_SAMPLES_PASSED, qo);
                  glDrawArrays(gl_mode_of(mode), 0, (GLsizei)out_n);
                  glEndQuery(GL_SAMPLES_PASSED);
                  glGetQueryObjectuiv(qo, GL_QUERY_RESULT, &r[pass]);
              }
              glDeleteQueries(1, &qo);

              recomp_log("  [SAMPLES] %-5s slot %4d verts %5u |", 
                      is_mover ? "MOVER" : "world", slot, out_n);
              for (pass = 0; pass < 5; pass++)
                  recomp_log(" %s %u |", names[pass], r[pass]);
              recomp_log("\n");

              /* Put back exactly what this draw asked for. The state cache
               * believes it already set all of this, so restoring it here is
               * not optional and cannot be left to the next draw. */
              if (S.depth_test) { glEnable(GL_DEPTH_TEST);
                                  glDepthFunc(depth_dir(gl_depth_func((uint32_t)S.depth_func))); }
              else glDisable(GL_DEPTH_TEST);
              glDepthMask(S.depth_mask ? GL_TRUE : GL_FALSE);
              if (S.blend_enable) { glEnable(GL_BLEND);
                                    glBlendFunc(gl_blend((uint32_t)S.blend_src),
                                                gl_blend((uint32_t)S.blend_dst)); }
              else glDisable(GL_BLEND);
              if (S.cull_enable) glEnable(GL_CULL_FACE);
              else glDisable(GL_CULL_FACE);
              if (nv2a_gl_uses(slot, NV2A_U_ALPHAFUNC)) {
                  G->uniform_i(NV2A_U_ALPHAFUNC, af);
                  nv2a_gl_uni1f(NV2A_U_ALPHAREF, S.alpha_ref);
              }
              glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
              /* And the device's own idea of the state, exactly as given. */
              G->state_invalidate();
              G->state(&g_draw_rs);
          }
      }

      /* The x-ray itself: draw the skinned batches a second time with every
       * per-fragment reject removed, so the picture on screen says the same
       * thing the counter above says. Off by default now that the counter
       * exists; RECOMP_GL_XRAY=1 turns it back on. */
      { const int xray = sw_int(SW_RECOMP_GL_XRAY);
        if (xray && is_mover && !g_surf_lost) {
            Nv2aRenderState xr = g_draw_rs;
            xr.blend_enable = 0;
            xr.cull_enable = 0;
            xr.depth_func = 0x0207;              /* ALWAYS */
            G->state(&xr);
            if (nv2a_gl_uses(slot, NV2A_U_ALPHAFUNC))
                G->uniform_i(NV2A_U_ALPHAFUNC, 0);
            PROF_T0(); G->draw(mode, out_n); PROF_ADD(draw);
            G->state_invalidate();
            nv2a_gl_last.alpha_func   = -1;
            return 1;
        } }
    }
    return 0;
}

/*
 * RECOMP_GL_DARKHUNT=<n>: which draw makes the frame dark.
 *
 * This scene renders about two and a half times darker than the reference
 * footage, and displacing the programmable geometry brightens it -- but
 * the programmable path is a hundred and twelve thousand draws, so that
 * narrows it to half the frame. Reading the picture back after every draw
 * for one frame and reporting where the average falls off a cliff narrows
 * it to one. Ruinously slow, which is why it runs for a single frame.
 */
static void probe_dark_hunt(const float *vbuf, uint32_t out_n, int slot, uint32_t stride_floats,
                            const int *attr_at)
{
    { const char *h = sw_text(SW_RECOMP_GL_DARKHUNT), *ht = sw_text(SW_RECOMP_GL_DARKHUNT_TRIS);
      const int hunt = h ? atoi(h) : -1;
      int hunt_tris = ht ? atoi(ht) : -1;
      static uint32_t hunt_frame; static double prev_mean;
#define hunt_at g_darkhunt_at
      /* RECOMP_GL_DARKHUNT_TRIS=<n>: hunt in the first frame that has a scene
       * in it rather than in a frame number guessed in advance.
       *
       * A frame number is the wrong handle for this. Which frame the level
       * starts on depends on how long the loading took, which depends on the
       * machine and on the run, so a number read off one run points at a
       * loading screen in the next -- and a loading screen has nothing to
       * darken. Triangles per frame separates a logo from a city by three
       * orders of magnitude and does not care how long the disc took. */
      /* RECOMP_GL_DARKHUNT_AFTER=<presents>: don't arm before here.
       *
       * Triangles alone pick the first scene in the run, and the first scene
       * is the title screen -- a whole city, thousands of triangles, and
       * perfectly bright. The frame actually worth hunting is the one AFTER
       * the player has started a level, which no triangle count can
       * distinguish from the menu it came from. A present count can: it is
       * the one number that only ever goes up and that a dump run already
       * reports, so the frame to hunt can be read off a previous run's
       * screenshots rather than guessed. */
      { const int after = sw_int(SW_RECOMP_GL_DARKHUNT_AFTER);
        if (after > 0 && S.flips < (uint32_t)after) hunt_tris = hunt_tris; /* not yet */
        else if (hunt_tris > 0 && hunt_at < 0 && S.frame_tris >= (uint32_t)hunt_tris
                 && (after <= 0 || S.flips >= (uint32_t)after)) {
            hunt_at = (int)S.frames + 1;
            recomp_log("  [DARK] present %u frame %u had %u triangles;"
                            " hunting frame %d\n",
                    S.flips, S.frames, S.frame_tris, hunt_at);
        }
      }
      if (0 && hunt_tris > 0 && hunt_at < 0 && S.frame_tris >= (uint32_t)hunt_tris) {
          hunt_at = (int)S.frames + 1;   /* the next whole frame, from its start */
          recomp_log("  [DARK] frame %u had %u triangles; hunting frame %d\n",
                  S.frames, S.frame_tris, hunt_at);
      }
      if ((hunt >= 0 && (int)S.frames == hunt)
       || (hunt_at >= 0 && (int)S.frames == hunt_at)) {
          static uint8_t small[64 * 48 * 4];
          double m = 0.0; int q;
          /* One row every ph/48, one column every pw/64: a thumbnail without
           * a downscale pass. A readback cannot stride, so read a strip. */
          G->target_read(nv2a_gl_cur_rt, 0, (g_fbo_ph ? g_fbo_ph : g_fbo_h) / 2,
                         64, 48, 0, small);
          for (q = 0; q < 64 * 48; q++)
              m += small[q*4] + small[q*4+1] + small[q*4+2];
          m /= (64.0 * 48.0 * 3.0);
          if (hunt_frame == 0) prev_mean = m;
          hunt_frame++;
          /* Skip the start of the frame: a title paints its background with
           * a full-screen quad, and that legitimately takes the average from
           * the previous frame's picture down to nothing. What is wanted is a
           * draw that darkens a frame already being built. */
          /* The floor used to be 8.0, which hid the end of the story: the
           * frame this was written for falls 80 -> 5.3 on one draw and then
           * 5.3 -> 0 on another, and only the first was ever reported. A
           * picture at 5 is still not black; whatever finishes the job is as
           * interesting as whatever started it. */
          if (hunt_frame > 30 && prev_mean > 0.4 && m < prev_mean * 0.80) {
              recomp_log("  [DARK] draw %u of this frame: mean %.1f -> "
                      "%.1f  xf=%u  verts=%u  blend=%d(%04X/%04X) "
                      "depth=%d/%04X alpha=%d prog=%d\n",
                      hunt_frame, prev_mean, m, S.xf_mode, out_n,
                      S.blend_enable, S.blend_src, S.blend_dst,
                      S.depth_test, S.depth_func, S.alpha_test, slot);
              /* What the culprit is actually made of.
               *
               * Knowing WHICH draw darkens the frame is only half an answer.
               * A full-screen alpha-blended quad that covers the scene is
               * doing its job if its alpha is right and destroying the frame
               * if its alpha is wrong, and the two are indistinguishable from
               * the outside. So print where every attribute of this draw came
               * from -- per-vertex array, or the constant the title left in
               * SET_VERTEX_DATA4F -- and its value. Attribute 3 is diffuse;
               * its w is the alpha the fade is asking for. */
              { int a; uint32_t q;
                for (a = 0; a < NUM_ATTRS; a++) {
                    if (attr_at[a] >= 0) {
                        const float *v0 = &vbuf[(size_t)attr_at[a]];
                        recomp_log("  [DARK]   attr %-2d per-vertex:", a);
                        for (q = 0; q < out_n && q < 4; q++) {
                            const float *vv = &vbuf[(size_t)q * stride_floats
                                                    + (size_t)attr_at[a]];
                            recomp_log(" (%.3f %.3f %.3f %.3f)",
                                    vv[0], vv[1], vv[2], vv[3]);
                        }
                        (void)v0;
                        recomp_log("\n");
                    } else if (S.const_attr[a][0] != 0.0f
                            || S.const_attr[a][1] != 0.0f
                            || S.const_attr[a][2] != 0.0f
                            || S.const_attr[a][3] != 0.0f) {
                        recomp_log("  [DARK]   attr %-2d constant : "
                                "(%.3f %.3f %.3f %.3f)\n", a,
                                S.const_attr[a][0], S.const_attr[a][1],
                                S.const_attr[a][2], S.const_attr[a][3]);
                    }
                }
                /* And what it is sampling. A full-screen quad whose diffuse
                 * is black gets its colour entirely from its texture, so a
                 * texture that resolved to nothing paints the screen black --
                 * which is a completely different bug from an alpha that is
                 * too high, and the two look identical from outside. */
                { int st;
                  for (st = 0; st < NUM_STAGES; st++) {
                      uint32_t surf;
                      if (!S.tex[st].enabled) {
                          recomp_log("  [DARK]   tex %d: disabled\n", st);
                          continue;
                      }
                      surf = surface_texture(S.tex[st].offset, 0, 0);
                      recomp_log("  [DARK]   tex %d: offset 0x%08X %ux%u "
                              "fmt 0x%08X -> %s\n", st,
                              S.tex[st].offset, S.tex[st].width,
                              S.tex[st].height, S.tex[st].format,
                              surf ? "a render-target surface"
                                   : "uploaded from guest memory");
                  } }
                recomp_log("  [DARK]   positions:");
                for (q = 0; q < out_n && q < 4; q++) {
                    const float *vv = &vbuf[(size_t)q * stride_floats];
                    recomp_log(" (%.1f %.1f %.1f %.1f)",
                            vv[0], vv[1], vv[2], vv[3]);
                }
                recomp_log("\n");
              }
          }
          prev_mean = m;
          if (hunt_frame % 50 == 0)
              recomp_log("  [DARK]   after %u draws: mean %.1f\n",
                      hunt_frame, m);
#undef hunt_at
      } }
}

/*
 * RECOMP_GL_OBJMAT=1: the matrix each program actually uses to place its
 * object, printed once per program.
 *
 * The player's description split the bug cleanly in two: buildings and roads
 * are in the right place, and people, buses and everything else are not.
 * Static world geometry carries its position in its vertices; everything
 * that floats is placed by a per-object transform that lives in the
 * constant file and is uploaded before the draw. So the question is not
 * how the vertices are decoded or how the program is translated -- both
 * of those would break the buildings too -- it is whether the matrix the
 * program reads is the matrix the title uploaded, at the index the title
 * uploaded it to.
 *
 * Which constants those are is not a guess: a program builds oPos with
 * four DP4s against four consecutive constants, and the instruction
 * stream says which. The last row of any affine transform is (0,0,0,1)
 * and the translation is the fourth column, so a matrix that is stale,
 * missing, or read one slot off announces itself immediately -- and a
 * translation of exactly zero on something that is visibly not at the
 * world origin is the whole bug in one line.
 */
static void probe_object_matrices(uint32_t out_n, int slot)
{
    { const int on = sw_given(SW_RECOMP_GL_OBJMAT); static uint32_t seen[64]; static int nseen;
      if (on && slot >= 0 && nseen < 64 && out_n >= 3
             && S.xf_mode != NV2A_XF_MODE_FIXED) {
          int i, fresh = 1;
          for (i = 0; i < nseen; i++) if (seen[i] == (uint32_t)slot) { fresh = 0; break; }
          if (fresh) {
              Nv2aVshProgram vp;
              uint32_t pstart = S.prog_start < NV2A_VSH_MAX_INSNS ? S.prog_start : 0;
              int len = nv2a_vsh_decode(S.prog + pstart * 4,
                                        (int)(NV2A_VSH_MAX_INSNS - pstart), &vp);
              int q, pos_c[4], npos = 0, rel = 0;
              for (q = 0; q < len && npos < 4; q++) {
                  const Nv2aVshInsn *in = &vp.insns[q];
                  if (in->mac != NV2A_MAC_DP4) continue;
                  if (!in->out_is_oreg || in->out_reg != NV2A_OREG_POS) continue;
                  if (in->src[0].type != NV2A_PARAM_C
                   && in->src[1].type != NV2A_PARAM_C) continue;
                  pos_c[npos++] = in->const_index;
                  if (in->rel_addr) rel = 1;
              }
              seen[nseen++] = (uint32_t)slot;
              if (npos == 4) {
                  int base = pos_c[0], k, ok = 1;
                  for (k = 1; k < 4; k++) if (pos_c[k] != base + k) ok = 0;
                  recomp_log(
                      "  [OBJMAT] program slot %d writes oPos from c[%d..%d]%s"
                      "%s\n", slot, pos_c[0], pos_c[3],
                      rel ? " (indexed by A0)" : "",
                      ok ? "" : "  <-- not four consecutive constants");
                  if (ok && base >= 0 && base + 3 < NV2A_VSH_NUM_CONSTS) {
                      const float *r3 = S.u.c[base + 3];
                      for (k = 0; k < 4; k++)
                          recomp_log("           c[%3d] = %10.3f %10.3f "
                                  "%10.3f %10.3f\n", base + k,
                                  S.u.c[base + k][0], S.u.c[base + k][1],
                                  S.u.c[base + k][2], S.u.c[base + k][3]);
                      /* The row that gives the game away. Every affine
                       * transform ends (0,0,0,1); a projection does not, and
                       * this title's programs multiply by a combined
                       * world-view-projection, so say what was found rather
                       * than pronouncing it wrong. */
                      recomp_log("           last row %s\n",
                          (fabsf(r3[0]) < 1e-4f && fabsf(r3[1]) < 1e-4f
                           && fabsf(r3[2]) < 1e-4f && fabsf(r3[3] - 1.0f) < 1e-3f)
                              ? "is (0,0,0,1): an affine transform"
                              : "is not (0,0,0,1): a projection, or not a matrix");
                  }
              } else {
                  recomp_log("  [OBJMAT] program slot %d: oPos not built "
                          "from four constant DP4s (%d found)\n", slot, npos);
              }
          }
      } }
}

/* RECOMP_GL_MOVERS=<n>: where the things that move actually end up.
 *
 * Two runs over the same frames settled that everything visible is drawn
 * WITHOUT the constant palette, and everything drawn WITH it -- which is
 * how this title places anything that moves -- renders nothing at all.
 * That is the missing characters. It leaves exactly one fork: either the
 * transform sends them somewhere off screen, or the transform is fine and
 * the pixels are lost afterwards.
 *
 * The CPU interpreter answers it directly. Run the program over real
 * vertices of a real mover draw, divide by w the way the hardware does,
 * and print where it lands next to the state that decides whether a pixel
 * survives. On-screen coordinates with nothing visible means the loss is
 * in the pixel path; coordinates off in the weeds means it is the matrix.
 */
static void probe_movers_placed(const float *vbuf, uint32_t out_n, int slot,
                                uint32_t stride_floats, const int *attr_at)
{
    { const int mv = sw_int(SW_RECOMP_GL_MOVERS); static int shown; static uint32_t last_frame = ~0u;
      if (S.frames != last_frame) { last_frame = S.frames; }
      if (mv > 0 && shown < mv && slot >= 0 && nv2a_gl_pcache[slot].uses_a0
          && out_n >= 3 && S.xf_mode != NV2A_XF_MODE_FIXED) {
          Nv2aVshProgram vp;
          uint32_t pstart = S.prog_start < NV2A_VSH_MAX_INSNS ? S.prog_start : 0;
          int len = nv2a_vsh_decode(S.prog + pstart * 4,
                                    (int)(NV2A_VSH_MAX_INSNS - pstart), &vp);
          float vin[16][4], op[4];
          int k; uint32_t q;
          int on = 0, behind = 0;
          float sx0 = 0, sy0 = 0, sw0 = 0;
          for (q = 0; q < out_n && q < 32; q++) {
              memset(vin, 0, sizeof vin);
              for (k = 0; k < NUM_ATTRS; k++) {
                  if (attr_at[k] >= 0)
                      memcpy(vin[k], &vbuf[(size_t)q * stride_floats + attr_at[k]], 16);
                  else memcpy(vin[k], S.const_attr[k], 16);
              }
              if (!nv2a_vsh_interp(&vp, vin, S.u.c, op)) continue;
              if (op[3] <= 0.0f) { behind++; continue; }
              { float sx = op[0] / op[3], sy = op[1] / op[3];
                if (!q) { sx0 = sx; sy0 = sy; sw0 = op[3]; }
                if (sx >= -1.5f && sx <= 641.5f && sy >= -1.5f && sy <= 481.5f) on++; }
          }
          shown++;
          /* Those coordinates are NORMALISED (x/w), not pixels -- a first
           * reading of them as pixels says every mover collapses onto the top
           * left corner, which is wrong and sends you after the matrix. They
           * sit inside [-1,1], so the transform is fine and the geometry is on
           * screen. What is left is the pixel path, so print the things that
           * decide whether a pixel survives it: the colour the vertices carry
           * (attribute 3 is diffuse; its w is alpha) and the alpha test the
           * title asked for. An alpha of zero under SRC_ALPHA blending is a
           * perfectly drawn, perfectly invisible character. */
          /* And the matrix it is actually reading.
           *
           * Everything measured so far verifies the machinery -- the program
           * translates correctly, A0 is set, the reads are well formed, the
           * vertices land on screen. None of it has compared the CONSTANTS a
           * mover reads in the tutorial against a matrix known to be good.
           * The one dump that showed sane object matrices was taken on the
           * attract screen, where characters do render, so it proves nothing
           * about the scene where they do not. A0, the base it indexes from,
           * and the four rows it lands on are the missing evidence: a row of
           * zeroes, or a last row that is not (0,0,0,1), is the whole bug. */
          { int rel_base = -1, q2, na2, a0s2[8];
            float vin2[16][4];
            for (q2 = 0; q2 < len; q2++)
                if (vp.insns[q2].rel_addr) { rel_base = vp.insns[q2].const_index; break; }
            if (rel_base >= 0) {
                memset(vin2, 0, sizeof vin2);
                for (k = 0; k < NUM_ATTRS; k++) {
                    if (attr_at[k] >= 0)
                        memcpy(vin2[k], &vbuf[(size_t)attr_at[k]], 16);
                    else memcpy(vin2[k], S.const_attr[k], 16);
                }
                na2 = nv2a_vsh_interp_a0(&vp, vin2, S.u.c, a0s2, 8);
                if (na2 > 0) {
                    int idx = rel_base + a0s2[0];
                    recomp_log("  [MOVER]   A0=%d base=%d -> c[%d..%d]\n",
                            a0s2[0], rel_base, idx, idx + 3);
                    if (idx >= 0 && idx + 3 < NV2A_VSH_NUM_CONSTS) {
                        int r;
                        for (r = 0; r < 4; r++)
                            recomp_log("  [MOVER]     c[%3d] = %9.3f %9.3f "
                                    "%9.3f %9.3f\n", idx + r,
                                    S.u.c[idx+r][0], S.u.c[idx+r][1],
                                    S.u.c[idx+r][2], S.u.c[idx+r][3]);
                    } else {
                        recomp_log("  [MOVER]     index out of the "
                                        "constant file\n");
                    }
                } else {
                    recomp_log("  [MOVER]   no ARL executed for this "
                                    "draw (A0 stays 0, base=%d)\n", rel_base);
                }
            } else {
                recomp_log("  [MOVER]   no relative read found\n");
            } }
          { float dif[4] = {0,0,0,0};
            if (attr_at[3] >= 0) memcpy(dif, &vbuf[(size_t)attr_at[3]], 16);
            else memcpy(dif, S.const_attr[3], 16);
            recomp_log("  [MOVER] draw %u slot %d verts %u: v0 ndc "
                  "(%.2f %.2f) w %.1f | diffuse (%.3f %.3f %.3f a=%.3f)%s | "
                  "blend=%d(%04X/%04X) alphatest=%d func=%04X ref=%.3f "
                  "depth=%d/%04X write=%d tex0=%d(fmt 0x%08X)\n",
                  S.draws, slot, out_n, sx0, sy0, sw0,
                  dif[0], dif[1], dif[2], dif[3],
                  attr_at[3] >= 0 ? "" : " [constant]",
                  S.blend_enable, S.blend_src, S.blend_dst,
                  S.alpha_test, (unsigned)S.alpha_func, S.alpha_ref,
                  S.depth_test, S.depth_func, S.depth_mask,
                  S.tex[0].enabled, S.tex[0].format);
            (void)on; (void)behind; }
      } }
}

/*
 * RECOMP_GL_WORLDY: the world height of every dynamic object, from its
 * own transform.
 *
 * The whole GPU raster pipeline is eliminated -- nothing is clipped,
 * culled, depth-tested or w-buffered away -- so a floating vehicle is
 * placed where its transform puts it, and the transform is computed by
 * the recompiled CPU and uploaded as constants. A dynamic object reads a
 * bone/object matrix at c[A0+base]; when that matrix is a genuine affine
 * world transform (last row 0,0,0,1) its fourth column is the object's
 * world position, and column Y is its height. On the ground that is
 * small. If the floaters cluster at a large Y, the CPU is computing their
 * height wrong -- which is the bug, located, on the correct side of the
 * emulator at last.
 *
 * Histogram the height across all such draws, sampled, so the shape of
 * the distribution shows whether objects sit at a sensible spread of
 * ground and rooftop heights or pile up at an impossible one.
 */
static void probe_world_heights(const float *vbuf, uint32_t out_n, int slot,
                                uint32_t stride_floats, const int *attr_at)
{
    { const int wy = sw_given(SW_RECOMP_GL_WORLDY); static uint64_t hist[12]; static uint32_t wlast;
      static const float edges[11] = { -100,-20,-5,0,5,20,50,100,200,500,1000 };
      if (wy && slot >= 0 && nv2a_gl_pcache[slot].uses_a0 && out_n >= 3
             && S.xf_mode != NV2A_XF_MODE_FIXED && (S.draws & 1u) == 0) {
          Nv2aVshProgram vp;
          uint32_t pstart = S.prog_start < NV2A_VSH_MAX_INSNS ? S.prog_start : 0;
          int len = nv2a_vsh_decode(S.prog + pstart * 4,
                                    (int)(NV2A_VSH_MAX_INSNS - pstart), &vp);
          int q, rel_base = -1;
          for (q = 0; q < len; q++)
              if (vp.insns[q].rel_addr) { rel_base = vp.insns[q].const_index; break; }
          if (rel_base >= 0) {
              float vin[16][4]; int a0s[8], na, k;
              memset(vin, 0, sizeof vin);
              for (k = 0; k < NUM_ATTRS; k++) {
                  if (attr_at[k] >= 0)
                      memcpy(vin[k], &vbuf[(size_t)(out_n/2) * stride_floats
                                           + attr_at[k]], 16);
                  else memcpy(vin[k], S.const_attr[k], 16);
              }
              na = nv2a_vsh_interp_a0(&vp, vin, S.u.c, a0s, 8);
              if (na > 0) {
                  int idx = rel_base + a0s[0];
                  if (idx >= 0 && idx + 3 < NV2A_VSH_NUM_CONSTS) {
                      const float *r3 = S.u.c[idx + 3];
                      /* only genuine affine world matrices */
                      if (fabsf(r3[0]) < 1e-4f && fabsf(r3[1]) < 1e-4f
                       && fabsf(r3[2]) < 1e-4f && fabsf(r3[3]-1.0f) < 1e-3f) {
                          float wyv = S.u.c[idx + 1][3];   /* col 3 of row Y */
                          int b; for (b = 0; b < 11 && wyv >= edges[b]; b++) ;
                          hist[b]++;
                      }
                  }
              }
          }
      }
      if (wy && S.draws - wlast >= 200000u) {
          int b; wlast = S.draws;
          recomp_log("  [WORLDY] object world height, all dynamic objects:\n");
          recomp_log("  [WORLDY]   <-100 <-20 <-5 <0 <5 <20 <50 <100 <200 "
                          "<500 <1000 1000+\n  [WORLDY]  ");
          for (b = 0; b < 12; b++) recomp_log(" %8llu",
                                           (unsigned long long)hist[b]);
          recomp_log("\n");
      } }
}

/*
 * RECOMP_GL_DUMP_WORLD=1: the scene in world space, once per frame dump.
 *
 * Every picture so far is the camera's. This is the map. For each draw
 * of the frame after a framebuffer dump, take a sample of its vertices,
 * put each through the object matrix the program would use -- the four
 * rows at c[A0+base] for a palette draw, c[107..110] for a fixed one --
 * and write the world position, alongside the screen position the whole
 * program produces. Plotted from above, the road network is a road
 * network and a bus is a dot that is either on it or not; plotted from
 * the side, a vehicle is either at the height of the road under it or
 * hanging above nothing. No reference needed for that comparison: the
 * road and the bus are in the same file in the same coordinates.
 *
 * The frame's camera goes in too (c[103..106]) so the view can be
 * reconstructed, and each draw carries its slot, texture and matrix
 * kind so the dots can be coloured by what drew them.
 */
static void probe_dump_world(const float *vbuf, uint32_t out_n, int slot,
                             uint32_t stride_floats, const int *attr_at)
{
    { const int wd = sw_given(SW_RECOMP_GL_DUMP_WORLD); static FILE *fp; static uint32_t start_flip; static int shot;
      extern int g_world_dump_pending;
      if (wd && g_world_dump_pending && !fp) {
          char name[256]; const char *pfx = sw_text(SW_RECOMP_GL_DUMP_FB);
          snprintf(name, sizeof name, "%s_world_%03d.txt", pfx ? pfx : "dump", shot++);
          fp = fopen(name, "w"); start_flip = S.flips;
          if (fp) { int r;
              fprintf(fp, "# frame at flip %u draws %u\n", S.flips, S.draws);
              for (r = 103; r <= 106; r++)
                  fprintf(fp, "# c[%d] %.6g %.6g %.6g %.6g\n", r, S.u.c[r][0], S.u.c[r][1], S.u.c[r][2], S.u.c[r][3]);
              fprintf(fp, "# c[58] %.6g %.6g %.6g %.6g\n# c[59] %.6g %.6g %.6g %.6g\n",
                      S.u.c[58][0], S.u.c[58][1], S.u.c[58][2], S.u.c[58][3],
                      S.u.c[59][0], S.u.c[59][1], S.u.c[59][2], S.u.c[59][3]);
              fprintf(fp, "# columns: draw slot a0 matrix_base tex0 prim nverts | wx wy wz | sx sy sz sw | vx vy vz\n");
          }
      }
      if (fp && S.flips - start_flip >= 3) { fclose(fp); fp = NULL; g_world_dump_pending = 0; }
      /* The fixed-function half of the scene: the composite matrix and the
       * homogeneous result for the same vertex sample, so the two pipelines'
       * screen positions can be laid side by side. */
      if (fp && slot >= 0 && out_n >= 3 && S.xf_mode == NV2A_XF_MODE_FIXED) {
          uint32_t step = out_n / 48, vtx; int r; if (!step) step = 1;
          fprintf(fp, "f %u %d %08X %u %u vpoff %.4g %.4g %.4g vpscl %.4g %.4g %.4g\n", S.draws, slot,
                  S.tex[0].offset, S.prim, out_n, S.u.vp_off[0], S.u.vp_off[1], S.u.vp_off[2],
                  S.u.vp_scale[0], S.u.vp_scale[1], S.u.vp_scale[2]);
          for (r = 0; r < 4; r++)
              fprintf(fp, "m %.6g %.6g %.6g %.6g\n", S.u.ff_mat[r][0], S.u.ff_mat[r][1],
                      S.u.ff_mat[r][2], S.u.ff_mat[r][3]);
          for (vtx = 0; vtx < out_n; vtx += step) {
              const float *v = &vbuf[(size_t)vtx * stride_floats + (attr_at[0] >= 0 ? attr_at[0] : 0)];
              float p[4];
              for (r = 0; r < 4; r++)
                  p[r] = v[0]*S.u.ff_mat[r][0] + v[1]*S.u.ff_mat[r][1]
                       + v[2]*S.u.ff_mat[r][2] + v[3]*S.u.ff_mat[r][3];
              fprintf(fp, "w %.5g %.5g %.5g %.5g %.5g %.5g %.5g\n", p[0], p[1], p[2], p[3], v[0], v[1], v[2]);
          }
      }
      if (fp && slot >= 0 && out_n >= 3 && S.xf_mode != NV2A_XF_MODE_FIXED) {
          Nv2aVshProgram vp;
          uint32_t pstart = S.prog_start < NV2A_VSH_MAX_INSNS ? S.prog_start : 0;
          int len = nv2a_vsh_decode(S.prog + pstart * 4,
                                    (int)(NV2A_VSH_MAX_INSNS - pstart), &vp);
          int q, rel_base = -1, fixed_base = -1;
          for (q = 0; q < len; q++)
              if (vp.insns[q].rel_addr) { rel_base = vp.insns[q].const_index; break; }
          if (rel_base < 0 && nv2a_gl_pcache[slot].dis && strstr(nv2a_gl_pcache[slot].dis, "c[107]"))
              fixed_base = 107;
          if (rel_base >= 0 || fixed_base >= 0) {
              uint32_t step = out_n / 48; if (!step) step = 1;
              uint32_t vtx;
              fprintf(fp, "d %u %d %d %d %08X %u %u vpoff %.4g %.4g %.4g c59 %.4g %.4g %.4g c58 %.4g %.4g %.4g\n",
                      S.draws, slot, rel_base >= 0,
                      rel_base >= 0 ? rel_base : fixed_base, S.tex[0].offset, S.prim, out_n,
                      S.u.vp_off[0], S.u.vp_off[1], S.u.vp_off[2],
                      S.u.c[59][0], S.u.c[59][1], S.u.c[59][2],
                      S.u.c[58][0], S.u.c[58][1], S.u.c[58][2]);
              for (vtx = 0; vtx < out_n; vtx += step) {
                  float vin[16][4], op[4]; int k, base = fixed_base;
                  memset(vin, 0, sizeof vin);
                  for (k = 0; k < NUM_ATTRS; k++) {
                      if (attr_at[k] >= 0)
                          memcpy(vin[k], &vbuf[(size_t)vtx * stride_floats + attr_at[k]], 16);
                      else memcpy(vin[k], S.const_attr[k], 16);
                  }
                  if (rel_base >= 0) {
                      int a0s[8], na = nv2a_vsh_interp_a0(&vp, vin, S.u.c, a0s, 8);
                      if (na < 1) continue;
                      base = rel_base + a0s[0];
                  }
                  if (base < 0 || base + 3 >= NV2A_VSH_NUM_CONSTS) continue;
                  if (!nv2a_vsh_interp(&vp, vin, S.u.c, op)) continue;
                  { const float *v = vin[0]; float w[3]; int r;
                    for (r = 0; r < 3; r++)
                        w[r] = S.u.c[base+r][0]*v[0] + S.u.c[base+r][1]*v[1]
                             + S.u.c[base+r][2]*v[2] + S.u.c[base+r][3]*v[3];
                    fprintf(fp, "v %d %.4g %.4g %.4g %.4g %.4g %.4g %.4g %.4g %.4g %.4g\n",
                            base, w[0], w[1], w[2], op[0], op[1], op[2], op[3], v[0], v[1], v[2]);
                  }
              }
          }
      } }
}

/* RECOMP_GL_CHARLOG=<dir>: the characters' draws -- programmable ones
 * that pick their matrices with the address register -- one entry per
 * distinct program, combiner and set of textures (the first 40): every
 * texture stage's words, the combiners, what the program writes for the
 * first three vertices (run on the CPU), the program and the fragment
 * shader once each, and each texture written into the directory as it
 * sits in memory, level 0. Which texture a skin samples, and where, is
 * what this answers. */
static void probe_char_log(const float *vbuf, uint32_t out_n, int slot, uint32_t stride_floats,
                           const int *attr_at, uint32_t vc_vb)
{
    { const char *dir = sw_text(SW_RECOMP_GL_CHARLOG); static uint32_t seen[64]; static int nseen;
      static uint32_t seen_prog[64], seen_psh[64]; static int nprog, npsh;
      if (dir && nseen < 40 && slot >= 0 && S.xf_mode != NV2A_XF_MODE_FIXED
          && nv2a_gl_pcache[slot].uses_a0 && out_n >= 30 && !vc_vb) {
          uint32_t ph = psh_hash(), key, i;
          int q, found = 0, k;
          key = S.prog_start * KNUTH_HASH ^ ph;
          for (i = 0; i < 4; i++) key = key * 31u + (S.psh.tex_bound[i] ? S.tex[i].offset : 0u);
          for (q = 0; q < nseen; q++) if (seen[q] == key) { found = 1; break; }
          if (!found) {
              Nv2aVshProgram vp;
              uint32_t pstart = S.prog_start < NV2A_VSH_MAX_INSNS ? S.prog_start : 0;
              int have_vp = nv2a_vsh_decode(S.prog + pstart * 4, (int)(NV2A_VSH_MAX_INSNS - pstart), &vp) > 0;
              seen[nseen++] = key;
              recomp_log("[CHAR] #%d draw %u flip %u: prog start %u psh %08X n %u prim %u | blend %d %04X/%04X | alpha test %d func %X ref %.3f"
                              " | depth %d func %X mask %d | cull %d face %X | stages 0x%05X\n",
                      nseen - 1, S.draws, S.flips, S.prog_start, ph, out_n, S.prim, S.blend_enable, S.blend_src, S.blend_dst,
                      S.alpha_test, S.alpha_func, S.alpha_ref, S.depth_test, S.depth_func, S.depth_mask,
                      S.cull_enable, S.cull_face, S.shader_stage_prog);
              for (i = 0; i < 4; i++) {
                  recomp_log("[CHAR]   tex%u off %08X fmt %08X (colour %02X) %ux%u levels %u addr %08X ctl0 %08X filt %08X en %d bound %d mode %u\n",
                          i, S.tex[i].offset, S.tex[i].format, S.tex[i].color, S.tex[i].width, S.tex[i].height, S.tex[i].levels,
                          S.tex[i].addr, S.tex[i].control0, S.tex[i].filter, S.tex[i].enabled, S.psh.tex_bound[i],
                          (unsigned)S.psh.tex_mode[i]);
                  /* the texture itself, level 0, as the title stored it */
                  if (S.psh.tex_bound[i] && S.tex[i].width && S.tex[i].height
                      && S.tex[i].width <= 1024 && S.tex[i].height <= 1024) {
                      uint32_t w = S.tex[i].width, h = S.tex[i].height;
                      uint8_t *rgba = (uint8_t *)malloc((size_t)w * h * 4);
                      if (rgba && decode_level(S.tex[i].color, nv2a_gl_guest(nv2a_gl_resolve(S.tex[i].offset)), w, h,
                                               S.tex[i].pitch, rgba)) {
                          char nm[512]; FILE *f;
                          snprintf(nm, sizeof nm, "%s/char%02d_t%u_%08X_f%02X_%ux%u.ppm", dir, nseen - 1, i,
                                   S.tex[i].offset, S.tex[i].color, w, h);
                          f = fopen(nm, "wb");
                          if (f) { uint32_t p; fprintf(f, "P6\n%u %u\n255\n", w, h);
                                   for (p = 0; p < w * h; p++) { fwrite(rgba + p * 4, 1, 3, f); } fclose(f); }
                          snprintf(nm, sizeof nm, "%s/char%02d_t%u_%08X_alpha.pgm", dir, nseen - 1, i, S.tex[i].offset);
                          f = fopen(nm, "wb");
                          if (f) { uint32_t p; fprintf(f, "P5\n%u %u\n255\n", w, h);
                                   for (p = 0; p < w * h; p++) { fputc(rgba[p * 4 + 3], f); } fclose(f); }
                      }
                      free(rgba);
                  }
              }
              recomp_log("[CHAR]   combiners control %08X final %08X %08X c0 %08X c1 %08X\n", S.psh.control,
                      S.psh.final_abcd, S.psh.final_efg, S.psh.final_c0, S.psh.final_c1);
              for (k = 0; k < (int)(S.psh.control & 0xF) && k < NV2A_PSH_STAGES; k++)
                  recomp_log("[CHAR]   stage %d rgb icw %08X ocw %08X | alpha icw %08X ocw %08X | c0 %08X c1 %08X\n",
                          k, S.psh.rgb_icw[k], S.psh.rgb_ocw[k], S.psh.alpha_icw[k], S.psh.alpha_ocw[k], S.psh.c0[k], S.psh.c1[k]);
              if (have_vp) {
                  uint32_t v;
                  for (v = 0; v < out_n && v < 3; v++) {
                      float vin[16][4], op[4]; int a;
                      memset(vin, 0, sizeof vin);
                      for (a = 0; a < NUM_ATTRS; a++) {
                          if (attr_at[a] >= 0) memcpy(vin[a], &vbuf[(size_t)v * stride_floats + attr_at[a]], 16);
                          else memcpy(vin[a], S.const_attr[a], 16);
                      }
                      if (nv2a_vsh_interp(&vp, vin, S.u.c, op))
                          recomp_log("[CHAR]   vertex %u: oD0 %.3f %.3f %.3f %.3f oD1 %.3f %.3f %.3f %.3f | oT0 %.4f %.4f %.4f %.4f"
                                          " | oT1 %.4f %.4f %.4f %.4f | oT2 %.4f %.4f %.4f %.4f | oT3 %.4f %.4f %.4f %.4f\n", v,
                                  g_interp_out[3][0], g_interp_out[3][1], g_interp_out[3][2], g_interp_out[3][3],
                                  g_interp_out[4][0], g_interp_out[4][1], g_interp_out[4][2], g_interp_out[4][3],
                                  g_interp_out[9][0], g_interp_out[9][1], g_interp_out[9][2], g_interp_out[9][3],
                                  g_interp_out[10][0], g_interp_out[10][1], g_interp_out[10][2], g_interp_out[10][3],
                                  g_interp_out[11][0], g_interp_out[11][1], g_interp_out[11][2], g_interp_out[11][3],
                                  g_interp_out[12][0], g_interp_out[12][1], g_interp_out[12][2], g_interp_out[12][3]);
                  }
              }
              for (q = 0; q < nprog; q++) if (seen_prog[q] == S.prog_start) break;
              if (q == nprog && nprog < 64 && have_vp) {
                  static char dis[16384];
                  seen_prog[nprog++] = S.prog_start;
                  if (nv2a_vsh_disasm(&vp, dis, sizeof dis)) recomp_log("[CHAR] ----- program at %u -----\n%s", S.prog_start, dis);
              }
              for (q = 0; q < npsh; q++) if (seen_psh[q] == ph) break;
              if (q == npsh && npsh < 64) {
                  char *fs = (char *)malloc(96 * 1024);
                  seen_psh[npsh++] = ph;
                  if (fs && nv2a_psh_emit_glsl(&S.psh, fs, 96 * 1024))
                      recomp_log("[CHAR] ----- combiners %08X -----\n%s\n", ph, fs);
                  free(fs);
              }
          }
      } }
}

/* RECOMP_GL_SPY_TEX=<hex offset>: everything about the first draws that
 * sample the texture at that address -- combiner words, texture words,
 * blend and test state, the vertex program, and the fragment shader as
 * emitted. For a draw that comes out opaque black where the title meant
 * a soft streak, one of these is where the alpha went. */
static void probe_spy_tex(const float *vbuf, uint32_t out_n, int slot, uint32_t stride_floats,
                          const int *attr_at)
{
    { const char *v = sw_text(SW_RECOMP_GL_SPY_TEX);
      const uint32_t spy = v ? (uint32_t)strtoul(v, 0, 16) : 0; static int shown;
      if (spy && shown < 4 && slot >= 0 && S.tex[0].offset == spy
          && S.xf_mode != NV2A_XF_MODE_FIXED) {
          int i; char *fs;
          /* Only the magnified ones: vertex 0 well outside the screen. */
          { Nv2aVshProgram vq; float vin[16][4], op[4]; int k;
            uint32_t pstart = S.prog_start < NV2A_VSH_MAX_INSNS ? S.prog_start : 0;
            if (nv2a_vsh_decode(S.prog + pstart * 4, (int)(NV2A_VSH_MAX_INSNS - pstart), &vq) <= 0) goto spy_done;
            memset(vin, 0, sizeof vin);
            for (k = 0; k < NUM_ATTRS; k++) {
                if (attr_at[k] >= 0) memcpy(vin[k], &vbuf[attr_at[k]], 16);
                else memcpy(vin[k], S.const_attr[k], 16);
            }
            if (!nv2a_vsh_interp(&vq, vin, S.u.c, op)) goto spy_done;
            if (fabsf(op[0] - 320.0f) < 900.0f && fabsf(op[1] - 240.0f) < 700.0f) goto spy_done; }
          fs = (char *)malloc(96 * 1024);
          shown++;
          recomp_log("  [SPY] draw %u flip %u surf %08X xf %u slot %d prim %u n %u | blend %d %04X/%04X | alpha test %d func %X ref %.3f"
                          " | depth %d func %X mask %d | cull %d face %X | colour mask %08X | stages prog 0x%05X | fog en %u mode %u col %08X\n",
                  S.draws, S.flips, S.color_offset, S.xf_mode, slot, S.prim, out_n, S.blend_enable, S.blend_src, S.blend_dst,
                  S.alpha_test, S.alpha_func, S.alpha_ref, S.depth_test, S.depth_func, S.depth_mask,
                  S.cull_enable, S.cull_face, S.color_mask, S.shader_stage_prog, S.fog_enable, S.fog_mode, S.fog_color);
          for (i = 0; i < 4; i++)
              recomp_log("  [SPY]   tex%d off %08X fmt %08X addr %08X ctl0 %08X ctl1 %08X filt %08X rect %08X en %d %ux%u bound %d\n",
                      i, S.tex[i].offset, S.tex[i].format, S.tex[i].addr, S.tex[i].control0, S.tex[i].control1,
                      S.tex[i].filter, S.tex[i].image_rect, S.tex[i].enabled, S.tex[i].width, S.tex[i].height, S.psh.tex_bound[i]);
          recomp_log("  [SPY]   combiner control %08X final %08X %08X\n", S.psh.control, S.psh.final_abcd, S.psh.final_efg);
          for (i = 0; i < (int)(S.psh.control & 0xF) && i < NV2A_PSH_STAGES; i++)
              recomp_log("  [SPY]   stage %d rgb icw %08X ocw %08X | alpha icw %08X ocw %08X | c0 %08X c1 %08X\n",
                      i, S.psh.rgb_icw[i], S.psh.rgb_ocw[i], S.psh.alpha_icw[i], S.psh.alpha_ocw[i], S.psh.c0[i], S.psh.c1[i]);
          if (S.xf_mode != NV2A_XF_MODE_FIXED) {
              Nv2aVshProgram vp; static char dis[16384];
              uint32_t pstart = S.prog_start < NV2A_VSH_MAX_INSNS ? S.prog_start : 0;
              if (nv2a_vsh_decode(S.prog + pstart * 4, (int)(NV2A_VSH_MAX_INSNS - pstart), &vp) > 0
               && nv2a_vsh_disasm(&vp, dis, sizeof dis))
                  recomp_log("%s", dis);
              recomp_log("  [SPY]   c97 %.3g %.3g %.3g %.3g  c96 %.3g %.3g %.3g %.3g\n",
                      S.u.c[97][0], S.u.c[97][1], S.u.c[97][2], S.u.c[97][3], S.u.c[96][0], S.u.c[96][1], S.u.c[96][2], S.u.c[96][3]);
              { int r; for (r = 103; r <= 110; r++)
                    recomp_log("  [SPY]   c%d %.6g %.6g %.6g %.6g\n", r, S.u.c[r][0], S.u.c[r][1], S.u.c[r][2], S.u.c[r][3]); }
              recomp_log("  [SPY]   zclip %.1f..%.1f  zminmax ctl %08X  vpscale %.1f %.1f %.1f  vpoff %.2f %.2f %.2f\n",
                      S.u.z_clip[0], S.u.z_clip[1], S.zminmax, S.u.vp_scale[0], S.u.vp_scale[1], S.u.vp_scale[2],
                      S.u.vp_off[0], S.u.vp_off[1], S.u.vp_off[2]);
              { uint32_t v; for (v = 0; v < out_n && v < 6; v++) {
                    float vin[16][4], op[4]; int k;
                    memset(vin, 0, sizeof vin);
                    for (k = 0; k < NUM_ATTRS; k++) {
                        if (attr_at[k] >= 0) memcpy(vin[k], &vbuf[(size_t)v * stride_floats + attr_at[k]], 16);
                        else memcpy(vin[k], S.const_attr[k], 16);
                    }
                    if (nv2a_vsh_interp(&vp, vin, S.u.c, op))
                        recomp_log("  [SPY]   oPos[%u] = %.4g %.4g %.6g %.4g  (z/2^24 = %.4g)\n", v, op[0], op[1], op[2], op[3], op[2] / 16777215.0f);
              } }
          }
          if (fs && nv2a_psh_emit_glsl(&S.psh, fs, 96 * 1024)) recomp_log("----- fragment shader -----\n%s\n", fs);
          free(fs);
          { uint32_t v; int k;
            for (v = 0; v < out_n && v < 6; v++) {
                recomp_log("  [SPY]   vertex %u:", v);
                for (k = 0; k < NUM_ATTRS; k++)
                    if (attr_at[k] >= 0) {
                        const float *a = &vbuf[(size_t)v * stride_floats + attr_at[k]];
                        recomp_log("  v%d(%.4g %.4g %.4g %.4g)", k, a[0], a[1], a[2], a[3]);
                    }
                recomp_log("\n");
            } }
          spy_done: ;
      } }
}

/*
 * RECOMP_GL_HUGE=1: small program draws that land far outside the screen.
 *
 * The title screen flashes: whole frames where the 2D elements come out
 * as screen-wide black bars and white slabs -- a logo or a line of text
 * magnified until only its strokes are visible. A draw of a few vertices
 * whose screen box is several times the surface is that draw, so print
 * everything about it: which program, which texture, the viewport it
 * was given, the raw vertex, the w it produced. The first few say
 * whether it is a wrong constant, a wrong viewport, or the title
 * genuinely drawing off-screen and relying on a clip we do not apply.
 */
static void probe_huge(const float *vbuf, uint32_t out_n, int slot, uint32_t stride_floats,
                       const int *attr_at)
{
    { const int hg = sw_given(SW_RECOMP_GL_HUGE); static int shown;
      if (hg && shown < 40 && slot >= 0 && out_n >= 3 && out_n <= 96
             && S.xf_mode != NV2A_XF_MODE_FIXED) {
          Nv2aVshProgram vp;
          uint32_t pstart = S.prog_start < NV2A_VSH_MAX_INSNS ? S.prog_start : 0;
          int len = nv2a_vsh_decode(S.prog + pstart * 4,
                                    (int)(NV2A_VSH_MAX_INSNS - pstart), &vp);
          if (len > 0) {
              float lo[2] = { 1e30f, 1e30f }, hi[2] = { -1e30f, -1e30f }, wlo = 1e30f, whi = -1e30f;
              float v0first[4] = { 0, 0, 0, 0 }; uint32_t vtx; int ok = 0;
              for (vtx = 0; vtx < out_n; vtx++) {
                  float vin[16][4], op[4]; int k;
                  memset(vin, 0, sizeof vin);
                  for (k = 0; k < NUM_ATTRS; k++) {
                      if (attr_at[k] >= 0)
                          memcpy(vin[k], &vbuf[(size_t)vtx * stride_floats + attr_at[k]], 16);
                      else memcpy(vin[k], S.const_attr[k], 16);
                  }
                  if (!vtx) memcpy(v0first, vin[0], 16);
                  if (!nv2a_vsh_interp(&vp, vin, S.u.c, op)) continue;
                  ok++;
                  if (op[0] < lo[0]) { lo[0] = op[0]; } if (op[0] > hi[0]) { hi[0] = op[0]; }
                  if (op[1] < lo[1]) { lo[1] = op[1]; } if (op[1] > hi[1]) { hi[1] = op[1]; }
                  if (op[3] < wlo) { wlo = op[3]; } if (op[3] > whi) { whi = op[3]; }
              }
              if (ok && S.draws > 30000 && (hi[0] - lo[0] > 2700.0f || hi[1] - lo[1] > 2000.0f
                         || lo[0] < -2000.0f || hi[0] > 3000.0f || lo[1] < -2000.0f || hi[1] > 3000.0f)) {
                  shown++;
                  recomp_log("  [HUGE] draw %u flip %u surf %08X slot %d prim %u n %u: x %.0f..%.0f y %.0f..%.0f w %.3g..%.3g"
                                  " | v0 %.4g %.4g %.4g %.4g | tex0 %08X %ux%u en%d | vpoff %.1f %.1f c59 %.1f %.1f c58 %.1f %.1f"
                                  " | blend %d alpha %d ztest %d prog %d insns\n",
                          S.draws, S.flips, S.color_offset, slot, S.prim, out_n, lo[0], hi[0], lo[1], hi[1], wlo, whi,
                          v0first[0], v0first[1], v0first[2], v0first[3],
                          S.tex[0].offset, S.tex[0].width, S.tex[0].height, S.tex[0].enabled,
                          S.u.vp_off[0], S.u.vp_off[1], S.u.c[59][0], S.u.c[59][1], S.u.c[58][0], S.u.c[58][1],
                          S.blend_enable, S.alpha_test, S.depth_test, len);
                  recomp_log("  [HUGE]   c97 %.3g %.3g %.3g %.3g | blend %04X/%04X | alpha func %X ref %.2f | depth func %X mask %d | stages 0x%05X | cull %d | tex0 fmt %02X\n",
                          S.u.c[97][0], S.u.c[97][1], S.u.c[97][2], S.u.c[97][3],
                          S.blend_src, S.blend_dst, S.alpha_func, S.alpha_ref, S.depth_func, S.depth_mask,
                          S.shader_stage_prog, S.cull_enable, S.tex[0].format & 0xFF);
                  if (shown <= 3) { static char dis[16384];
                      if (nv2a_vsh_disasm(&vp, dis, sizeof dis)) recomp_log("%s", dis); }
              }
          }
      } }
}

/*
 * RECOMP_GL_DISTCENSUS=1: triangles by distance from the camera, world
 * against entity.
 *
 * The clearest frame of the day: traffic in a line continuing the
 * highway's curve, at its exact height, receding into the distance --
 * and the deck simply stops while the vehicles carry on along where it
 * should be. Near road is drawn. Far road is not. Entities at every
 * distance are. So the question is no longer where anything is; it is
 * whether the distant world geometry reaches this renderer at all.
 *
 * The interpreter gives each draw's w, which is its distance. Bucket the
 * triangles by it, split by class. If world triangles fall to nothing
 * beyond some distance while entity triangles continue, the far world is
 * never submitted and the cause is upstream -- the game's own visibility
 * logic on the recompiled CPU, or a clip this renderer applies. If world
 * triangles ARE there at far distance, they are submitted and something
 * downstream makes them invisible: fog, a decode that collapses them, a
 * texture. Opposite ends of the port, and the buckets say which.
 *
 * Every fourth draw, vertex zero only: enough to bucket by, cheap enough
 * to leave on for a whole run.
 */
static void probe_distances(const float *vbuf, uint32_t out_n, int slot, uint32_t stride_floats,
                            const int *attr_at)
{
    { const int dcen = sw_given(SW_RECOMP_GL_DISTCENSUS);
      static uint64_t dw[2][8], dn[2][8]; static uint32_t dlast;
      static const float edges[7] = { 50, 100, 200, 400, 800, 1600, 3200 };
      if (dcen && slot >= 0 && out_n >= 3 && (S.draws & 3u) == 0
             && S.xf_mode != NV2A_XF_MODE_FIXED) {
          Nv2aVshProgram vp;
          uint32_t pstart = S.prog_start < NV2A_VSH_MAX_INSNS ? S.prog_start : 0;
          int len = nv2a_vsh_decode(S.prog + pstart * 4,
                                    (int)(NV2A_VSH_MAX_INSNS - pstart), &vp);
          if (len > 0) {
              float vin[16][4], op[4]; int k2, cls, b;
              memset(vin, 0, sizeof vin);
              for (k2 = 0; k2 < NUM_ATTRS; k2++) {
                  if (attr_at[k2] >= 0)
                      memcpy(vin[k2], &vbuf[(size_t)(out_n / 2) * stride_floats
                                            + attr_at[k2]], 16);
                  else
                      memcpy(vin[k2], S.const_attr[k2], 16);
              }
              if (nv2a_vsh_interp(&vp, vin, S.u.c, op)) {
                  float w = op[3] < 0 ? -op[3] : op[3];
                  cls = nv2a_gl_pcache[slot].uses_a0 ? 1 : 0;
                  for (b = 0; b < 7 && w >= edges[b]; b++) ;
                  dw[cls][b] += out_n / 3; dn[cls][b]++;
                  /* And per program. The A0 split turned out not to be
                   * world-against-entity -- nearly all 3D geometry indexes
                   * the palette -- so the class that matters has to be found
                   * by what draws it. A program's triangles by distance, with
                   * its largest single draw, says whether the big chunks that
                   * a road deck is made of exist at distance at all. */
                  { enum { PS = 48 };
                    static struct { int slot; uint64_t tri[8]; uint32_t maxn;
                                    float maxw; uint64_t total; } ps[PS];
                    static int nps; int i;
                    for (i = 0; i < nps; i++) if (ps[i].slot == slot) break;
                    if (i == nps && nps < PS) { ps[nps].slot = slot; nps++; }
                    if (i < nps) {
                        ps[i].tri[b] += out_n / 3; ps[i].total += out_n / 3;
                        if (out_n > ps[i].maxn) ps[i].maxn = out_n;
                        if (w > ps[i].maxw) ps[i].maxw = w;
                    }
                    if (S.draws - dlast >= 200000u - 4u) {
                        int j, shown = 0; char done[PS]; memset(done, 0, PS);
                        recomp_log("  [DIST] by program, biggest first "
                                "(tris <50/<100/<200/<400/<800/<1600/<3200/3200+"
                                " | largest draw | farthest w):\n");
                        for (j = 0; j < nps && shown < 14; j++) {
                            int best = -1;
                            for (i = 0; i < nps; i++)
                                if (!done[i] && (best < 0 || ps[i].total > ps[best].total)) best = i;
                            if (best < 0) break;
                            done[best] = 1; shown++;
                            recomp_log("  [DIST]   slot %4d %s:", ps[best].slot,
                                    nv2a_gl_pcache[ps[best].slot].uses_a0 ? "A0" : "  ");
                            for (i = 0; i < 8; i++)
                                recomp_log(" %7llu", (unsigned long long)ps[best].tri[i]);
                            recomp_log(" | %5u verts | w %.0f\n",
                                    ps[best].maxn, ps[best].maxw);
                        }
                    } }
              }
          }
      }
      if (dcen && S.draws - dlast >= 200000u) {
          int c, b;
          dlast = S.draws;
          recomp_log("  [DIST] triangles by distance (w), sampled 1 in 4:\n");
          recomp_log("  [DIST]   %-7s  <50      <100     <200     <400     "
                          "<800     <1600    <3200    3200+\n", "");
          for (c = 0; c < 2; c++) {
              recomp_log("  [DIST]   %-7s", c ? "entity" : "world");
              for (b = 0; b < 8; b++)
                  recomp_log(" %8llu", (unsigned long long)dw[c][b]);
              recomp_log("   (draws:");
              for (b = 0; b < 8; b++)
                  recomp_log(" %llu", (unsigned long long)dn[c][b]);
              recomp_log(")\n");
          }
      } }
}

/*
 * RECOMP_GL_POSRANGE=1: what space the program actually leaves oPos in.
 *
 * Two attempts at the depth fix have now been guesses about that, and
 * both produced a black screen -- which is the cost of reasoning about
 * a coordinate space from a projection matrix instead of measuring the
 * numbers the program emits. The interpreter that found the bone
 * indices can answer this directly: run the title's own program on a
 * few vertices and print the range of each component of oPos.
 *
 * The four cases are distinguishable at a glance and want different
 * fixes. x and y spanning 0..640 and 0..480 with w near 1 means screen
 * space, and z should span the declared clip range. x and y in -1..1
 * means normalised device coordinates. x and y large with w large means
 * homogeneous clip space, and everything needs dividing by w. And z
 * spanning 0..1 while x and y span the screen means exactly the mismatch
 * this is chasing: a title that applied the viewport to x and y and left
 * z alone.
 */
static void probe_pos_range(const float *vbuf, uint32_t out_n, int slot, uint32_t stride_floats,
                            const int *attr_at)
{
    { const int on = sw_given(SW_RECOMP_GL_POSRANGE); static int shown_pr;
      static uint32_t pr_seen[12]; static int pr_nseen;
      int pr_fresh = 1, pr_i;
      /* One report per PROGRAM, not per draw.
       *
       * The first version took the first six draws that matched and all six
       * turned out to be the same program drawing the same small thing --
       * sixteen vertices whose x never moved off the viewport centre. I read
       * that as the interpreter failing to run, which it may well not have
       * been: z varied across those same vertices, so the machine was
       * running and the inputs were varying, and a program whose x is
       * genuinely constant is just a program drawing something degenerate.
       * Six samples of one program cannot tell those apart. Twelve
       * different programs can. */
      for (pr_i = 0; pr_i < pr_nseen; pr_i++)
          if (pr_seen[pr_i] == (uint32_t)slot) { pr_fresh = 0; break; }
      if (on && pr_fresh && shown_pr < 12 && slot >= 0 && out_n >= 16
             && S.xf_mode != NV2A_XF_MODE_FIXED) {
          if (pr_nseen < 12) pr_seen[pr_nseen++] = (uint32_t)slot;
          Nv2aVshProgram vp;
          uint32_t pstart = S.prog_start < NV2A_VSH_MAX_INSNS ? S.prog_start : 0;
          int len = nv2a_vsh_decode(S.prog + pstart * 4,
                                    (int)(NV2A_VSH_MAX_INSNS - pstart), &vp);
          if (len > 0) {
              float lo[4] = { 1e30f, 1e30f, 1e30f, 1e30f };
              float hi[4] = { -1e30f, -1e30f, -1e30f, -1e30f };
              /* The whole batch, sampled, not its first sixty-four
               * vertices. Sixty-four consecutive vertices of a city mesh are
               * one corner of one building, and a depth span measured across
               * one corner says nothing about the mesh -- which matters here,
               * because the span is the headline number. Every seventh
               * vertex keeps the cost of interpreting a program in software
               * roughly where it was. */
              uint32_t vi2, step = out_n > 448u ? out_n / 64u : 1u;
              int k2, any = 0;
              for (vi2 = 0; vi2 < out_n; vi2 += step) {
                  float vin[16][4], op[4];
                  memset(vin, 0, sizeof vin);
                  for (k2 = 0; k2 < NUM_ATTRS; k2++) {
                      if (attr_at[k2] >= 0)
                          memcpy(vin[k2], &vbuf[(size_t)vi2 * stride_floats
                                                + attr_at[k2]], 4 * sizeof(float));
                      else
                          memcpy(vin[k2], S.const_attr[k2], 4 * sizeof(float));
                  }
                  if (!nv2a_vsh_interp(&vp, vin, S.u.c, op)) continue;
                  any = 1;
                  for (k2 = 0; k2 < 4; k2++) {
                      if (op[k2] < lo[k2]) lo[k2] = op[k2];
                      if (op[k2] > hi[k2]) hi[k2] = op[k2];
                  }
              }
              if (any) {
                  shown_pr++;
                  recomp_log("  [POS] slot %d, %u verts: x %.2f..%.2f  "
                          "y %.2f..%.2f  z %.4f..%.4f  w %.3f..%.3f"
                          "   (z/w %.5f..%.5f)\n", slot, out_n,
                          lo[0], hi[0], lo[1], hi[1], lo[2], hi[2],
                          lo[3], hi[3],
                          hi[3] != 0.0f ? lo[2] / hi[3] : 0.0f,
                          lo[3] != 0.0f ? hi[2] / lo[3] : 0.0f);
              }
          }
      } }
}

/*
 * RECOMP_GL_SKINDBG=1: where a skinned draw's constant reads land.
 *
 * The characters come apart into spikes, and the programs that draw them
 * pick a bone matrix out of the constant file through the address
 * register. Two earlier versions of this check guessed at which vertex
 * attribute held the index and which constant scaled it, and both guessed
 * wrong -- the first read the position as an index, the second used one
 * program's scale for every program's indices. Neither is knowable from
 * the outside: different programs put the index in different registers
 * and scale it by different constants.
 *
 * So run the program. The CPU interpreter already exists for checking the
 * translation against the shader, and it can report every address its ARL
 * instructions set, which is exactly the number in question. A draw is
 * reported only when one of those addresses reaches outside the file, or
 * lands on four constants whose last row is not (0,0,0,1) -- which every
 * affine transform's is.
 */
/* A rate, not four examples.
 *
 * The cap of four was right while the question was "does this ever
 * happen". It is wrong now: with the address resolver fixed, the
 * question is whether it still happens and how often, and four samples
 * taken from the first few seconds cannot answer either. Every draw that
 * uses the address register is counted, and the ones that go wrong are
 * counted separately, so the summary is a proportion. The detail is
 * still capped, because twelve of these is already more than anyone
 * reads. */
static void probe_skin(const float *vbuf, uint32_t out_n, uint32_t fan_expand, int slot,
                       uint32_t stride_floats, const VtxLive *live, int nlive, const int *attr_at)
{
    { const int on = sw_given(SW_RECOMP_GL_SKINDBG); static int shown;
      static uint64_t a0_draws, a0_bad; static uint32_t last_report;
      static uint64_t g_a0_hist[9];
      if (on && slot >= 0 && nv2a_gl_pcache[slot].uses_a0) a0_draws++;
      if (on && S.draws - last_report >= 200000u) {
          int hb;
          last_report = S.draws;
          recomp_log("  [SKIN] of %llu draws that index the constant "
                  "file, %llu picked a matrix that is not one (%.3f%%)\n",
                  (unsigned long long)a0_draws, (unsigned long long)a0_bad,
                  a0_draws ? 100.0 * (double)a0_bad / (double)a0_draws : 0.0);
          /* The gap in the check above, spelled out.
           *
           * "Is it a matrix" is a much weaker question than "is it the RIGHT
           * matrix", and an index that is off by a few lands on a perfectly
           * valid neighbouring matrix and passes silently. An object placed
           * by another object's transform is whole, correctly shaped, and
           * somewhere else entirely -- which is what a bus in mid-air is.
           * So: the distribution. A bone palette based at 107 with four
           * constants each, inside a file of 192, can only reach about
           * twenty entries, so sane indices are small and land on multiples
           * of the matrix stride. A spread across hundreds means the value
           * feeding ARL is being scaled wrongly, and a spread that is dense
           * everywhere means it is not an index at all. */
          recomp_log("  [SKIN] address register values seen, by range:");
          for (hb = 0; hb < 8; hb++)
              if (g_a0_hist[hb])
                  recomp_log("  %d-%d x%llu", hb * 32,
                          hb * 32 + 31, (unsigned long long)g_a0_hist[hb]);
          if (g_a0_hist[8])
              recomp_log("  256+ x%llu", (unsigned long long)g_a0_hist[8]);
          recomp_log("\n");
      }
      if (on && slot >= 0 && nv2a_gl_pcache[slot].uses_a0 && out_n >= 8
             && S.xf_mode != NV2A_XF_MODE_FIXED) {
          Nv2aVshProgram vp;
          uint32_t pstart = S.prog_start < NV2A_VSH_MAX_INSNS ? S.prog_start : 0;
          int len = nv2a_vsh_decode(S.prog + pstart * 4,
                                    (int)(NV2A_VSH_MAX_INSNS - pstart), &vp);
          int rel_base = -1, q;
          for (q = 0; q < len; q++)
              if (vp.insns[q].rel_addr) { rel_base = vp.insns[q].const_index; break; }
          if (len > 0 && rel_base >= 0) {
              uint32_t vi;
              int bad = 0, bad_a0 = 0, bad_at = 0;
              for (vi = 0; vi < out_n && !bad; vi++) {
                  float vin[16][4]; int a0s[8], na, k;
                  memset(vin, 0, sizeof vin);
                  for (k = 0; k < NUM_ATTRS; k++) {
                      if (attr_at[k] >= 0)
                          memcpy(vin[k], &vbuf[(size_t)vi * stride_floats
                                               + attr_at[k]], 4 * sizeof(float));
                      else
                          memcpy(vin[k], S.const_attr[k], 4 * sizeof(float));
                  }
                  na = nv2a_vsh_interp_a0(&vp, vin, S.u.c, a0s, 8);
                  for (k = 0; k < na; k++) {
                      int hh = a0s[k] < 0 ? 0 : (a0s[k] >> 5);
                      g_a0_hist[hh > 8 ? 8 : hh]++;
                  }
                  for (k = 0; k < na; k++) {
                      int idx = rel_base + a0s[k];
                      const float *r;
                      if (idx < 0 || idx + 3 > NV2A_VSH_NUM_CONSTS - 1) {
                          bad = 1; bad_a0 = a0s[k]; bad_at = idx; break;
                      }
                      r = S.u.c[idx + 3];
                      if (fabsf(r[0]) > 1e-4f || fabsf(r[1]) > 1e-4f
                       || fabsf(r[2]) > 1e-4f || fabsf(r[3] - 1.0f) > 1e-3f) {
                          bad = 1; bad_a0 = a0s[k]; bad_at = idx; break;
                      }
                  }
              }
              if (bad) {
                  int c;
                  a0_bad++;
                  /* Every vertex's address, not just the one that failed.
                   *
                   * One anomalous vertex among hundreds of good ones and a
                   * whole batch of bad ones are completely different bugs,
                   * and the report has never been able to tell them apart:
                   * it stops at the first failure and describes that vertex
                   * alone. If vertex 0 picks bone 3, vertex 1 picks 678 and
                   * vertex 2 picks 3 again, the data at one element is
                   * corrupt. If every vertex picks something in the
                   * hundreds, the index is being read or scaled wrongly for
                   * the whole batch and nothing is corrupt at all. The first
                   * wants a memory fix and the second wants a decode fix,
                   * and guessing between them is how this diagnostic has
                   * been wrong three times.
                   *
                   * Cheap because it is only ever reached on a draw that has
                   * already failed. */
                  if (shown < 12) {
                      uint32_t vq; int nin = 0, nout = 0, first_bad = -1;
                      recomp_log("         addresses across the batch:");
                      for (vq = 0; vq < out_n && vq < 24; vq++) {
                          float vin2[16][4]; int a2[8], na2, kq;
                          memset(vin2, 0, sizeof vin2);
                          for (kq = 0; kq < NUM_ATTRS; kq++) {
                              if (attr_at[kq] >= 0)
                                  memcpy(vin2[kq], &vbuf[(size_t)vq * stride_floats
                                                         + attr_at[kq]], 16);
                              else
                                  memcpy(vin2[kq], S.const_attr[kq], 16);
                          }
                          na2 = nv2a_vsh_interp_a0(&vp, vin2, S.u.c, a2, 8);
                          if (na2 > 0) {
                              int ok2 = (rel_base + a2[0] >= 0)
                                     && (rel_base + a2[0] + 3 < NV2A_VSH_NUM_CONSTS);
                              recomp_log(" %d%s", a2[0], ok2 ? "" : "!");
                              if (ok2) nin++; else { nout++;
                                  if (first_bad < 0) first_bad = (int)vq; }
                          }
                      }
                      recomp_log("\n         %d in range, %d out%s\n",
                              nin, nout,
                              nout && nin ? " -- a few bad vertices among good ones,"
                                            " so the DATA is wrong at those elements"
                            : nout ? " -- the whole batch, so the index is being"
                                     " read or scaled wrongly, not corrupted"
                                   : "");
                  }
                  if (shown >= 12) goto skin_done;
                  shown++;
                  recomp_log("  [SKIN] draw %u, %u verts, slot %d, "
                          "program reads c[A0%+d]; vertex %u set A0=%d, which "
                          "is c[%d] -- %s\n", S.draws, out_n, slot, rel_base,
                          vi - 1, bad_a0, bad_at,
                          (bad_at < 0 || bad_at + 3 > NV2A_VSH_NUM_CONSTS - 1)
                              ? "outside the constant file"
                              : "not a matrix");
                  recomp_log("         attributes:");
                  for (c = 0; c < nlive; c++)
                      recomp_log(" v%u=type%u/size%u/stride%u",
                              live[c].idx, live[c].type, live[c].size,
                              live[c].stride);
                  recomp_log("\n");
                  /* The vertex that went wrong and its neighbours, as this
                   * decoder produced them.
                   *
                   * An index of eighty in a four-byte attribute is either a
                   * bone number this title cannot possibly have -- eighty
                   * bones would need four hundred and twenty-seven constants
                   * and there are a hundred and ninety-two -- or it is not an
                   * index at all and these bytes are something else read from
                   * the wrong place. The neighbours separate the two: data
                   * that belongs together looks alike. */
                  { int wi = (int)vi - 1, d;
                    for (d = wi - 2; d <= wi + 2; d++) {
                        int k2;
                        uint32_t si;
                        if (d < 0 || d >= (int)out_n) continue;
                        if (fan_expand == 1) {
                            static const uint32_t qq[6] = { 0, 1, 2, 2, 3, 0 };
                            si = S.idx[(d / 6) * 4 + qq[d % 6]];
                        } else if (fan_expand == 2) {
                            static const uint32_t qq[6] = { 0, 1, 3, 3, 2, 0 };
                            si = S.idx[(d / 6) * 2 + qq[d % 6]];
                        } else {
                            si = S.idx[d];
                        }
                        /* The source index as well as the decoded vertex.
                         *
                         * A vertex that decodes to nothing has two possible
                         * explanations and they are not alike: the array is
                         * empty where it points, or it points at element
                         * zero. If the empty vertices all say zero here, the
                         * index list is what is wrong, not the data. */
                        recomp_log("         vertex %-4d <- src %-5u", d, si);
                        for (k2 = 0; k2 < nlive; k2++) {
                            const float *vv = &vbuf[(size_t)d * stride_floats
                                                    + (size_t)k2 * 4];
                            recomp_log("  v%u(%.4f %.4f %.4f %.4f)",
                                    live[k2].idx, vv[0], vv[1], vv[2], vv[3]);
                        }
                        recomp_log("\n");
                    } }
                  /* Where those bytes came from, and what is at the same
                   * offset read the other way.
                   *
                   * Most of the vertices in these batches decode to zero --
                   * position, index and normal all zero -- which is not data
                   * a title would draw. Either the array is not where this
                   * thinks it is, or it has not been written yet. This
                   * runtime keeps contiguous memory in a window of its own at
                   * 0x80000000 rather than aliasing RAM, and every array
                   * offset below sixty-four megabytes is resolved into that
                   * window; if these buffers are ordinary memory instead, the
                   * bytes read are whatever happens to be in the window, and
                   * zero is exactly what that looks like. Print both. */
                  { int k3;
                    uint32_t bad_si, max_si = 0, q2;
                    /* The address the failing vertex was actually read from.
                     *
                     * This used to offset by the vertex's position in the
                     * OUTPUT, not by its source index, which for an indexed
                     * draw are different numbers -- the failing vertex here
                     * is output 936 and source 920 -- so it has been
                     * printing the bytes of an unrelated vertex and calling
                     * them the evidence. The source index is the one that
                     * multiplies the stride. */
                    { static const uint32_t qq2[6] = { 0, 1, 3, 3, 2, 0 };
                      int dd = (int)vi - 1;
                      uint32_t ii = (S.prim == 8 && S.idx_count >= 2)
                                  ? (uint32_t)((dd / 6) * 2) + qq2[dd % 6]
                                  : (uint32_t)dd;
                      bad_si = (dd >= 0 && ii < S.idx_count) ? S.idx[ii] : 0u; }
                    for (q2 = 0; q2 < S.idx_count; q2++)
                        if (S.idx[q2] > max_si) max_si = S.idx[q2];
                    recomp_log("         batch uses source indices up to "
                            "%u across %u of them; the failing one is %u\n",
                            max_si, S.idx_count, bad_si);
                    /* The same element read at neighbouring strides.
                     *
                     * These failures cluster on vertex ONE of small batches,
                     * never vertex zero -- and vertex zero is at offset zero
                     * whatever the stride is, so it is right by construction
                     * and proves nothing. Vertex one is the first read that
                     * the stride can get wrong. If a neighbouring stride
                     * makes the bone index land back in range while the
                     * declared one does not, the stride is what is wrong,
                     * and that is a completely different bug from an index
                     * running off the end of a buffer -- which is the other
                     * half of these failures.
                     *
                     * Printed for the attribute the program actually indexes
                     * with, decoded the way that attribute's type says, so
                     * the answer is a bone number rather than four bytes to
                     * squint at. */
                    { int k4;
                      for (k4 = 0; k4 < nlive; k4++) {
                          int dstride;
                          if (live[k4].type != 4) continue;   /* ubyte4 index */
                          recomp_log("         v%u (the index) at "
                                  "neighbouring strides:", live[k4].idx);
                          for (dstride = -8; dstride <= 8; dstride += 4) {
                              uint32_t st = (uint32_t)((int)live[k4].stride + dstride);
                              const uint8_t *q;
                              if ((int)live[k4].stride + dstride <= 0) continue;
                              q = nv2a_gl_guest(nv2a_gl_resolve(S.attr[live[k4].idx].offset))
                                + (size_t)bad_si * st;
                              recomp_log("  %u:(%u %u %u %u)%s",
                                      st, q[0], q[1], q[2], q[3],
                                      dstride == 0 ? "<-declared" : "");
                          }
                          recomp_log("\n");
                      } }
                    for (k3 = 0; k3 < nlive; k3++) {
                        uint32_t off = S.attr[live[k3].idx].offset;
                        uint32_t va  = nv2a_gl_resolve(off);
                        size_t   at  = (size_t)bad_si * live[k3].stride;
                        const uint8_t *a1 = nv2a_gl_guest(va)  + at;
                        const uint8_t *a2 = nv2a_gl_guest(off) + at;
                        /* Read the same element both ways. Contiguous memory
                         * lives in a window of its own at 0x80000000 rather
                         * than aliasing RAM, so an array the title filled
                         * through one route and this reads through the other
                         * disagrees -- and zeros are what that looks like.
                         * If the two agree and both are junk, the index is
                         * simply past the end of the data. */
                        recomp_log("         v%u array %08X -> %08X, "
                                "element %u at +%zu;"
                                " window: %02X %02X %02X %02X %02X %02X %02X %02X"
                                " | ram: %02X %02X %02X %02X %02X %02X %02X %02X%s\n",
                                live[k3].idx, off, va, bad_si, at,
                                a1[0],a1[1],a1[2],a1[3],a1[4],a1[5],a1[6],a1[7],
                                a2[0],a2[1],a2[2],a2[3],a2[4],a2[5],a2[6],a2[7],
                                memcmp(a1, a2, 8) ? "   <-- the two routes disagree" : "");
                    } }
                  for (c = rel_base; c < rel_base + 8 && c < 192; c++)
                      if (c >= 0)
                          recomp_log("         c[%d] = (%9.3f %9.3f "
                                  "%9.3f %9.3f)\n", c, S.u.c[c][0],
                                  S.u.c[c][1], S.u.c[c][2], S.u.c[c][3]);
              }
              skin_done: ;
          }
      } }
}

/* RECOMP_GL_STATE_AT=<draw number>: the full per-draw state for a few
 * draws at a chosen point in the run. Early draws answer questions about
 * bring-up; a title that renders its logos and then goes blank needs the
 * state from where it went blank. */
static void probe_state_at(const float *vbuf, uint32_t out_n, int slot)
{
    {
        static long at = -2, at3d = -2, atflip = -2, atverts = -2; static int shown;
        if (at == -2) { const char *v = sw_text(SW_RECOMP_GL_STATE_AT);
                        const char *w = sw_text(SW_RECOMP_GL_STATE_AT3D);
                        const char *f = sw_text(SW_RECOMP_GL_STATE_AT_FLIP);
                        const char *n = sw_text(SW_RECOMP_GL_STATE_AT_VERTS);
                        atverts = n ? atol(n) : -1;
                        at = v ? atol(v) : -1;
                        at3d = w ? atol(w) : -1;
                        atflip = f ? atol(f) : -1; }
        /* RECOMP_GL_STATE_AT_SINCE=<n>: the nth draw of a frame, which is how
         * the draw-identity buffer names the one that owns the screen.
         * RECOMP_GL_STATE_AT3D then acts purely as a gate, so the trigger
         * lands in the phase being looked at rather than the first frame
         * that happens to be long enough. */
        /* RECOMP_GL_STATE_AT_OVERLAY: the draw that covers the screen, named
         * by what it is rather than by where it falls in the frame. Its index
         * moves between frames; its signature does not -- a screen-space
         * viewport, blending on, and far more vertices than the little UI
         * quads that share that viewport. */
        { const char *v = sw_text(SW_RECOMP_GL_STATE_AT_OVERLAY);
          const long atov = v ? atol(v) : -1;
          if (atov >= 0 && shown < 6 && (long)S.flips >= atov
           && S.u.vp_off[0] < 100.0f && out_n >= 40
           && S.blend_enable && S.blend_src == 0x0302
           && S.tex[0].enabled)
              at = (long)S.draws; }
        { const char *s = sw_text(SW_RECOMP_GL_STATE_AT_SINCE);
          const long atsince = s ? atol(s) : -1;
          /* RECOMP_GL_STATE_AT_SEC=<s>: only from s seconds after the
           * renderer started -- a gate by time, for a phase whose draw
           * counts are not known in advance. */
          static double atsec = -2.0, t0;
          if (atsec == -2.0) { const char *v = sw_text(SW_RECOMP_GL_STATE_AT_SEC);
                               atsec = v ? atof(v) : -1.0; t0 = mono_now(); }
          if (atsince >= 0) {
              if ((long)S.since_present == atsince && shown < 6
               && (at3d < 0 || (long)S.draws_3d >= at3d)
               && (atsec < 0 || mono_now() - t0 >= atsec))
                  at = (long)S.draws;
          } else if (at3d >= 0 && (long)S.draws_3d >= at3d && shown < 6) {
              at = (long)S.draws;
          } }
        /* By presented frame, for the parts of a title that are a handful of
         * draws each -- a logo screen never reaches a draw or scene-draw count
         * worth naming, but it always has a frame number. */
        if (atflip >= 0 && (long)S.flips >= atflip && shown < 6) at = (long)S.draws;
        /* By batch size: the geometry that covers the screen is the geometry
         * with the most vertices in it, whatever phase the title is in. */
        if (atverts >= 0 && (long)out_n >= atverts && shown < 6) at = (long)S.draws;
        /* By which inputs the program reads: the family that renders flat is
         * identified by its input mask, and nothing else about the draw
         * distinguishes it from the family beside it that renders correctly. */
        { const char *v = sw_text(SW_RECOMP_GL_STATE_AT_INPUTS);
          const long atin = v ? strtol(v, 0, 16) : -1;
          if (atin >= 0 && (long)nv2a_gl_pcache[slot].inputs == atin && shown < 6)
              at = (long)S.draws; }
        if (at >= 0 && (long)S.draws >= at && shown < 6) {
            shown++;
            recomp_log(
                "  [GL] draw#%u prim=%u verts=%u prog=%d tex(off=%08X %ux%u "
                "fmt=%02X en=%d ctl0=%08X) alpha(t=%d f=%04X ref=%.2f) "
                "blend(%d %04X %04X) depth(t=%d f=%04X m=%d) surf=%08X "
                "clear=%08X z=%08X\n",
                S.draws, S.prim, out_n, slot, S.tex[0].offset, S.tex[0].width,
                S.tex[0].height, S.tex[0].color, S.tex[0].enabled,
                S.tex[0].control0, S.alpha_test, S.alpha_func, S.alpha_ref,
                S.blend_enable, S.blend_src, S.blend_dst, S.depth_test,
                S.depth_func, S.depth_mask, S.color_offset, S.clear_color,
                S.clear_zstencil);
            { uint32_t st;
              for (st = 0; st < 4; st++)
                  if (S.tex[st].enabled || S.tex[st].offset)
                      recomp_log("        tex%u off=%08X %ux%u fmt=%02X "
                              "en=%d pitch=%u ctl0=%08X ctl1=%08X filt=%08X "
                              "src=%s\n",
                              st, S.tex[st].offset, S.tex[st].width,
                              S.tex[st].height, S.tex[st].color,
                              S.tex[st].enabled, S.tex[st].pitch,
                              S.tex[st].control0, S.tex[st].control1,
                              S.tex[st].filter,
                              /* Which of the two ways this stage gets its
                               * pixels. A stage reading a surface the title
                               * rendered into is render-to-texture, and an
                               * empty one there looks exactly like a texture
                               * that decoded to black. */
                              surface_texture(S.tex[st].offset, 0, 0)
                                  ? "surface" : "memory"); }
            /* The combiner wiring for this draw, at the draw rather than at
             * shader-compile time: a program compiles once and is cached, so
             * by the time the phase under investigation arrives there is no
             * compile left to hook. */
            { uint32_t k;
              recomp_log("        combiners: %u stage(s) ctl %08X "
                      "final %08X/%08X\n",
                      (unsigned)(S.psh.control & 0xF), S.psh.control,
                      S.psh.final_abcd, S.psh.final_efg);
              for (k = 0; k < (S.psh.control & 0xF) && k < NV2A_PSH_STAGES; k++)
                  recomp_log("          stage %u: rgb %08X -> %08X | "
                          "a %08X -> %08X | c0 %08X c1 %08X\n",
                          k, S.psh.rgb_icw[k], S.psh.rgb_ocw[k],
                          S.psh.alpha_icw[k], S.psh.alpha_ocw[k],
                          S.psh.c0[k], S.psh.c1[k]); }
            recomp_log("        viewport scale=(%.2f %.2f %.2f %.2f) "
                    "offset=(%.2f %.2f %.2f %.2f)\n",
                    S.u.vp_scale[0], S.u.vp_scale[1], S.u.vp_scale[2], S.u.vp_scale[3],
                    S.u.vp_off[0], S.u.vp_off[1], S.u.vp_off[2], S.u.vp_off[3]);
            {
                uint32_t j;
                recomp_log("        program inputs=%04X, arrays:",
                        nv2a_gl_pcache[slot].inputs);
                for (j = 0; j < NUM_ATTRS; j++)
                    if (S.attr[j].size)
                        recomp_log(" v%u(t%u s%u st%u)", j, S.attr[j].type,
                                S.attr[j].size, S.attr[j].stride);
                recomp_log("\n");
                /* Every attribute the program reads, as the title described
                 * it -- including the ones it described as absent. "Never
                 * mentioned" and "mentioned, size zero" are different bugs. */
                for (j = 0; j < NUM_ATTRS; j++)
                    if (nv2a_gl_pcache[slot].inputs & (1u << j))
                        recomp_log("        v%-2u fmt=%08X %s off=%08X\n",
                                j, S.attr[j].raw,
                                S.attr[j].seen ? "set" : "NEVER SET",
                                S.attr[j].offset);
                /* The vertex buffer as bytes.
                 *
                 * An attribute that reads zero while its neighbour in the
                 * same vertex reads correctly is either absent from memory or
                 * being read from the wrong place, and those need different
                 * fixes. Printing the bytes the title actually put there
                 * settles which, and interpreting them as floats shows
                 * whether the coordinates are present at some other offset. */
                for (j = 0; j < NUM_ATTRS; j++) {
                    if (!(nv2a_gl_pcache[slot].inputs & (1u << j))) continue;
                    if (!S.attr[j].size || !S.attr[j].stride) continue;
                    { const uint8_t *base = nv2a_gl_guest(nv2a_gl_resolve(S.attr[j].offset));
                      uint32_t v, k;
                      if (!base) { recomp_log("        v%-2u -> unmapped\n", j);
                                   continue; }
                      recomp_log("        v%-2u bytes:", j);
                      for (v = 0; v < 2; v++) {
                          const uint8_t *q = base + (size_t)v * S.attr[j].stride;
                          for (k = 0; k < 8 && k < S.attr[j].size * 4u; k++)
                              recomp_log(" %02X", q[k]);
                          recomp_log(" |");
                      }
                      recomp_log("\n"); }
                }
                /* And the whole first vertex, so a coordinate sitting at an
                 * offset we did not expect is visible rather than inferred. */
                if (S.attr[0].stride) {
                    const uint8_t *base = nv2a_gl_guest(nv2a_gl_resolve(S.attr[0].offset));
                    if (base) {
                        uint32_t k;
                        recomp_log("        vertex 0 as floats:");
                        for (k = 0; k + 4 <= S.attr[0].stride && k < 64; k += 4) {
                            float f; memcpy(&f, base + k, 4);
                            recomp_log(" %+.3f", f);
                        }
                        recomp_log("\n");
                    }
                }
                for (j = 0; j < NUM_ATTRS; j++)
                    if ((nv2a_gl_pcache[slot].inputs & (1u << j)) || S.attr[j].size)
                        recomp_log("        v%-2u = (%.3f %.3f %.3f %.3f)\n",
                                j, vbuf[j*4+0], vbuf[j*4+1],
                                vbuf[j*4+2], vbuf[j*4+3]);
            }
        }
    }
}

/* RECOMP_GL_CAPTURE=<prefix>: everything one draw needs, to a file.
 *
 * Written so a draw can be replayed outside the game: the microcode, the
 * whole constant bank, the viewport, and the packed vertices. Each
 * hypothesis about why a frame is wrong otherwise costs a five-minute run
 * of the title to reach the same draw again. */
static void probe_capture(const float *vbuf, uint32_t out_n, int slot, uint32_t stride_floats)
{
    {
        static int caps;
        static const char *cpfx; static int cinit;
        static long cat;
        static long cat3d = -1;
        if (!cinit) { cinit = 1; cpfx = sw_text(SW_RECOMP_GL_CAPTURE);
                      { const char *v = sw_text(SW_RECOMP_GL_STATE_AT);
                        cat = v ? atol(v) : 0; }
                      { const char *v = sw_text(SW_RECOMP_GL_CAPTURE_3D);
                        cat3d = v ? atol(v) : -1; } }
        /* When capturing the scene rather than bring-up, wait for a batch big
         * enough to be scenery: a twelve-vertex sprite replays fine and says
         * nothing about why the streets are dark. */
        if (cpfx && caps < 4
            && (cat3d >= 0 ? ((long)S.draws_3d >= cat3d && out_n >= 300)
                           : (long)S.draws >= cat)) {
            char nm[128];
            FILE *f;
            snprintf(nm, sizeof nm, "%s%d.bin", cpfx, caps++);
            f = fopen(nm, "wb");
            if (f) {
                uint32_t hdr[8];
                hdr[0] = 0x42544143u;          /* "CATB" */
                hdr[1] = out_n;
                hdr[2] = stride_floats;
                hdr[3] = nv2a_gl_pcache[slot].inputs;
                hdr[4] = S.prim;
                hdr[5] = g_fbo_w;
                hdr[6] = g_fbo_h;
                hdr[7] = NV2A_VSH_MAX_INSNS;
                fwrite(hdr, sizeof hdr, 1, f);
                fwrite(S.u.vp_scale, sizeof S.u.vp_scale, 1, f);
                fwrite(S.u.vp_off, sizeof S.u.vp_off, 1, f);
                fwrite(S.prog, sizeof S.prog, 1, f);
                fwrite(S.u.c, sizeof S.u.c, 1, f);
                fwrite(vbuf, sizeof(float) * out_n * stride_floats, 1, f);
                fclose(f);
                recomp_log("  [GL] captured %s (%u verts, prim %u)\n",
                        nm, out_n, S.prim);
            }
        }
    }
}

/* RECOMP_GL_DUMP_DRAW=<prefix>: the surface as it stands after a draw,
 * which is the only way to tell geometry that never rasterised from
 * geometry that was overwritten before the frame ended. */
static void probe_dump_draw(void)
{
    {
        static int shots;
        const char *pfx = sw_text(SW_RECOMP_GL_DUMP_DRAW);
        if (pfx && (S.draws % 4000) == 3999) dump_fbo(nv2a_gl_cur_rt, pfx, &shots, 12);
    }
}

/* RECOMP_GL_DRAW_LOG=<n>: one line per draw for the first frame that
 * contains at least n of them.
 *
 * The identity buffer names the draw that owns the screen by its index
 * within the frame, so the log has to start at that frame's first draw
 * for the indices to line up. Latching on a running total instead --
 * draws so far, frames so far -- needs a number guessed in advance, and
 * the pace of a run here varies threefold with whatever else is using the
 * two cores; most of those guesses missed the phase in one direction or
 * the other. How many draws are in a frame is a property of the phase
 * rather than of how far the run got. */
/* Six frames, not one: the frame after a busy one is often a single
 * full-screen fade, and latching onto exactly the next frame kept
 * catching that instead. Each line carries its frame number so the busy
 * one can be picked out afterwards. */
static void probe_draw_log(const float *vbuf, uint32_t out_n, int slot, uint32_t stride_floats,
                           const int *attr_at)
{
    if (g_draw_log_flip >= 0 && (long)S.flips >= g_draw_log_flip
     && (long)S.flips < g_draw_log_flip + 6) {
        /* The texture coordinate as it comes out of the vertex buffer.
         *
         * Everything measured so far about the flat backdrop was measured
         * downstream of here -- what the shader wrote, what the sampler
         * returned, which pixels ended up which colour -- and each of those
         * has a whole chain behind it. This is the one number with nothing
         * behind it: attribute 9 is TEXCOORD0, fetch() has already run, and
         * if the span is zero then the coordinate never existed in the first
         * place and no amount of shader work will conjure it. If the span is
         * wide, the data is there and the loss is downstream. One line
         * splits the search in half. */
        float t0lo[2] = { 1e30f, 1e30f }, t0hi[2] = { -1e30f, -1e30f };
        /* And the positions as they came in: whether two draws are the
         * same polygons (a second pass, a decal over its wall) or merely
         * close to each other. */
        float plo[3] = { 1e30f, 1e30f, 1e30f }, phi[3] = { -1e30f, -1e30f, -1e30f }, p0[3] = { 0, 0, 0 };
        uint32_t v; int c;
        for (v = 0; v < out_n; v++)
            for (c = 0; c < 2; c++) {
                float t = vbuf[(size_t)v * stride_floats + 9 * 4 + c];
                if (t < t0lo[c]) t0lo[c] = t;
                if (t > t0hi[c]) t0hi[c] = t;
            }
        if (attr_at[0] >= 0 && out_n) {
            for (v = 0; v < out_n; v++)
                for (c = 0; c < 3; c++) {
                    float t = vbuf[(size_t)v * stride_floats + (size_t)attr_at[0] + (size_t)c];
                    if (t < plo[c]) plo[c] = t;
                    if (t > phi[c]) phi[c] = t;
                }
            for (c = 0; c < 3; c++) p0[c] = vbuf[(size_t)attr_at[0] + (size_t)c];
        }
        recomp_log("[DRAW] f%ld %4u verts %5u prim %u prog %2d "
                "vp %s tex0 %08X %ux%u f%02X en%d tex1 en%d "
                "blend %d %04X/%04X depth %d/%d ctl %08X final %08X/%08X "
                "| xf%u a9 off=%08X t%u s%u st%u u[%.3f..%.3f] v[%.3f..%.3f] "
                "in%04X | sten %u f%X r%X m%X w%X op%X/%X/%X dfunc %X cm %08X | cull %d %X %X zc %X"
                " | a0 off=%08X st%u p0 %.3f %.3f %.3f box %.3f..%.3f %.3f..%.3f %.3f..%.3f%s%s%s%s\n",
                (long)S.flips, S.since_present, out_n, S.prim, slot,
                S.u.vp_off[0] > 100.0f ? "3D" : "2D",
                S.tex[0].offset, S.tex[0].width, S.tex[0].height,
                S.tex[0].color, S.tex[0].enabled, S.tex[1].enabled,
                S.blend_enable, S.blend_src, S.blend_dst,
                S.depth_test, S.depth_mask,
                S.psh.control, S.psh.final_abcd, S.psh.final_efg,
                S.xf_mode,
                S.attr[9].offset, S.attr[9].type, S.attr[9].size,
                S.attr[9].stride, t0lo[0], t0hi[0], t0lo[1], t0hi[1],
                nv2a_gl_pcache[slot].inputs,
                S.stencil_en, S.stencil_func, S.stencil_ref, S.stencil_fmask,
                S.stencil_wmask, S.stencil_op[0], S.stencil_op[1], S.stencil_op[2],
                (unsigned)S.depth_func, S.color_mask,
                S.cull_enable, (unsigned)S.cull_face, (unsigned)S.front_face, S.zminmax,
                S.attr[0].offset, S.attr[0].stride, p0[0], p0[1], p0[2],
                plo[0], phi[0], plo[1], phi[1], plo[2], phi[2],
                g_imm_drawing ? " | IMMEDIATE" : "",
                g_wide_squeeze ? " | WIDE-SQUEEZED" : "",
                g_wide_hud < 0 ? " | HUD-LEFT" : g_wide_hud > 0 ? " | HUD-RIGHT" : "",
                g_wide_slab ? " | SLAB-HALVES" : g_wide_lines ? " | LINES" : g_wide_map ? " | MAP"
                : g_hud_side == NV2A_WIDE_HUD_ACROSS ? " | ACROSS"
                : g_hud_side == NV2A_WIDE_HUD_OVER ? " | OVER"
                : g_wide_bar ? " | BAR"
                : g_wide_copy ? " | FILL-COPIES"
                : g_wide_whole ? " | WHOLE" : g_wide_half == NV2A_WIDE_HUD_LEFT_HALF ? " | HALF-LEFT"
                : g_wide_half == NV2A_WIDE_HUD_RIGHT_HALF ? " | HALF-RIGHT" : "");
        if (nv2a_wide_scene() && nv2a_gl_pcache[slot].inputs == NV2A_WIDE_SCREEN_SPACE_INPUTS)
            recomp_log("[DRAW] f%ld %4u   2D ndc x[%.2f..%.2f] y[%.2f..%.2f]%s\n",
                    (long)S.flips, S.since_present, g_wide_ext[0], g_wide_ext[1],
                    g_wide_ext[2], g_wide_ext[3], g_wide_squeeze ? " squeezed" : "");
        /* And, for a fixed-function batch, how it is lit. */
        if (S.xf_mode == NV2A_XF_MODE_FIXED)
            recomp_log("[DRAW] f%ld %4u   lit %d mask %X colmat %02X ctl %X spec %u | sceneAmb %.3f %.3f %.3f matEm %.3f %.3f %.3f"
                    " | l0 amb %.3f %.3f %.3f dif %.3f %.3f %.3f dir %.3f %.3f %.3f | normal %u(t%u) diffuse %u specular %u"
                    " | const normal %.3f %.3f %.3f %.3f | imv %.2f %.2f %.2f / %.2f %.2f %.2f / %.2f %.2f %.2f\n",
                    (long)S.flips, S.since_present, S.ff_lighting, S.light_enable_mask, S.color_material,
                    S.light_control, S.specular_enable,
                    S.scene_ambient[0], S.scene_ambient[1], S.scene_ambient[2],
                    S.material_emission[0], S.material_emission[1], S.material_emission[2],
                    S.light_amb[0][0], S.light_amb[0][1], S.light_amb[0][2],
                    S.light_dif[0][0], S.light_dif[0][1], S.light_dif[0][2],
                    S.light_dir[0][0], S.light_dir[0][1], S.light_dir[0][2],
                    S.attr[2].size, S.attr[2].type, S.attr[3].size, S.attr[4].size,
                    S.const_attr[2][0], S.const_attr[2][1], S.const_attr[2][2], S.const_attr[2][3],
                    S.ff_imv[0][0], S.ff_imv[0][1], S.ff_imv[0][2], S.ff_imv[1][0], S.ff_imv[1][1], S.ff_imv[1][2],
                    S.ff_imv[2][0], S.ff_imv[2][1], S.ff_imv[2][2]);
        /* RECOMP_GL_VOLDUMP=1: a fixed-function shadow volume (stencil
         * incremented or decremented, colour untouched) of the first logged
         * frame, every vertex: as sent, then through the composite matrix
         * (clip x y z w, and z/w). */
        { const int vd = sw_given(SW_RECOMP_GL_VOLDUMP);
          if (vd && (long)S.flips <= g_draw_log_flip + 1 && S.xf_mode == NV2A_XF_MODE_FIXED
              && S.stencil_en && (S.stencil_op[2] == 0x1E02 || S.stencil_op[2] == 0x1E03)
              && attr_at[0] >= 0) {
              const float (*m)[4] = S.u.ff_mat;
              uint32_t q;
              recomp_log("[VOLM] f%ld %u mat %g %g %g %g | %g %g %g %g | %g %g %g %g | %g %g %g %g | vpoff %g %g clip %g %g\n",
                      (long)S.flips, S.since_present,
                      m[0][0], m[0][1], m[0][2], m[0][3], m[1][0], m[1][1], m[1][2], m[1][3],
                      m[2][0], m[2][1], m[2][2], m[2][3], m[3][0], m[3][1], m[3][2], m[3][3],
                      S.vp_off_reg[0], S.vp_off_reg[1], S.u.z_clip[0], S.u.z_clip[1]);
              for (q = 0; q < out_n && q < 1200; q++) {
                  const float *vv = &vbuf[(size_t)q * stride_floats + (size_t)attr_at[0]];
                  float c4[4]; int r;
                  for (r = 0; r < 4; r++)
                      c4[r] = vv[0] * m[r][0] + vv[1] * m[r][1] + vv[2] * m[r][2] + vv[3] * m[r][3];
                  recomp_log("[VOLV] f%ld %u %u %.3f %.3f %.3f %.3f | %.3f %.3f %.1f %.4f | %.2f %.2f %.1f\n",
                          (long)S.flips, S.since_present, q, vv[0], vv[1], vv[2], vv[3],
                          c4[0], c4[1], c4[2], c4[3],
                          c4[3] != 0.0f ? c4[0] / c4[3] : 0.0f, c4[3] != 0.0f ? c4[1] / c4[3] : 0.0f,
                          c4[3] != 0.0f ? c4[2] / c4[3] : 0.0f);
              }
          } }
    }
}

/* Record what this draw was, for the order dump. The extent only while
 * a dump can print it: it was a pass over every vertex of every draw.
 * A draw from the vertex cache has no converted vertices to pass over,
 * and is listed without one. */
static void probe_ring(const float *vbuf, uint32_t out_n, uint32_t stride_floats, uint32_t vc_vb)
{
    {
        uint32_t k = nv2a_gl_ring_n % DRAW_RING, v;
        float mnx = 1e30f, mxx = -1e30f, mny = 1e30f, mxy = -1e30f;
        const int want = sw_given(SW_RECOMP_GL_DUMP_FB);
        if (want && !vc_vb)
        for (v = 0; v < out_n; v++) {
            float x = vbuf[(size_t)v * stride_floats + 0];
            float y = vbuf[(size_t)v * stride_floats + 1];
            if (x < mnx) { mnx = x; } if (x > mxx) { mxx = x; }
            if (y < mny) { mny = y; } if (y > mxy) { mxy = y; }
        }
        nv2a_gl_ring[k].draw = S.draws;   nv2a_gl_ring[k].verts = out_n;
        nv2a_gl_ring[k].prim = S.prim;
        nv2a_gl_ring[k].tex0_off = S.tex[0].offset;
        nv2a_gl_ring[k].tex0_w = S.tex[0].width; nv2a_gl_ring[k].tex0_h = S.tex[0].height;
        nv2a_gl_ring[k].blend = S.blend_enable;  nv2a_gl_ring[k].src = S.blend_src;
        nv2a_gl_ring[k].dst = S.blend_dst;       nv2a_gl_ring[k].depth_test = S.depth_test;
        nv2a_gl_ring[k].depth_mask = S.depth_mask;
        nv2a_gl_ring[k].alpha_test = S.alpha_test;
        nv2a_gl_ring[k].stages = S.psh.control & 0xF;
        nv2a_gl_ring[k].minx = mnx; nv2a_gl_ring[k].maxx = mxx;
        nv2a_gl_ring[k].miny = mny; nv2a_gl_ring[k].maxy = mxy;
        nv2a_gl_ring_n++;
    }
}

/* RECOMP_GL_LITLOG=<s>: from s seconds after the renderer started, the
 * lighting state of each lit fixed-function draw whenever it changes
 * (first 80 changes; directions and matrices are shown, not compared). */
static void probe_lights(uint32_t out_n)
{
    { static int on = -1, n; static float last[64]; static double from, t0;
      if (on < 0) { const char *v = sw_text(SW_RECOMP_GL_LITLOG);
                    on = v ? 1 : 0; from = v ? atof(v) : 0.0; t0 = mono_now(); }
      if (on && n < 80 && S.xf_mode == NV2A_XF_MODE_FIXED && S.ff_lighting
          && mono_now() - t0 >= from) {
          float cur[64]; int k = 0, li;
          memset(cur, 0, sizeof cur);
          cur[k++] = (float)S.light_enable_mask; cur[k++] = (float)S.color_material;
          cur[k++] = (float)S.light_control; cur[k++] = (float)S.specular_enable;
          cur[k++] = (float)S.normalization;
          memcpy(&cur[k], S.scene_ambient, 12); k += 3;
          memcpy(&cur[k], S.material_emission, 12); k += 3;
          cur[k++] = S.material_alpha;
          for (li = 0; li < 2; li++) {
              memcpy(&cur[k], S.light_amb[li], 12); k += 3;
              memcpy(&cur[k], S.light_dif[li], 12); k += 3;
              memcpy(&cur[k], S.light_spc[li], 12); k += 3;
          }
          cur[k++] = (float)out_n; cur[k++] = (float)S.tex[0].enabled;
          cur[k++] = (float)S.attr[2].size; cur[k++] = (float)S.attr[3].size;
          if (memcmp(cur, last, sizeof cur)) {
              memcpy(last, cur, sizeof cur); n++;
              recomp_log("[LIT] draw %u flip %u verts %u: mask %08X colmat %08X ctl %08X spec %u norm %u | "
                      "sceneAmb %.3f %.3f %.3f matEm %.3f %.3f %.3f matA %.3f | normal %s diffuse %s tex0 %d\n",
                      S.draws, S.flips, out_n, S.light_enable_mask, S.color_material, S.light_control,
                      S.specular_enable, S.normalization,
                      S.scene_ambient[0], S.scene_ambient[1], S.scene_ambient[2],
                      S.material_emission[0], S.material_emission[1], S.material_emission[2], S.material_alpha,
                      S.attr[2].size ? "yes" : "no", S.attr[3].size ? "yes" : "no", S.tex[0].enabled);
              for (li = 0; li < 8; li++) {
                  uint32_t mode = (S.light_enable_mask >> (2 * li)) & 3;
                  if (!mode) continue;
                  recomp_log("[LIT]   light%d mode %u amb %.3f %.3f %.3f dif %.3f %.3f %.3f spc %.3f %.3f %.3f"
                          " dir %.3f %.3f %.3f half %.3f %.3f %.3f pos %.1f %.1f %.1f att %.3f %.3f %.3f range %g\n",
                          li, mode, S.light_amb[li][0], S.light_amb[li][1], S.light_amb[li][2],
                          S.light_dif[li][0], S.light_dif[li][1], S.light_dif[li][2],
                          S.light_spc[li][0], S.light_spc[li][1], S.light_spc[li][2],
                          S.light_dir[li][0], S.light_dir[li][1], S.light_dir[li][2],
                          S.light_half[li][0], S.light_half[li][1], S.light_half[li][2],
                          S.light_pos[li][0], S.light_pos[li][1], S.light_pos[li][2],
                          S.light_att[li][0], S.light_att[li][1], S.light_att[li][2], S.light_range[li]);
              }
              recomp_log("[LIT]   mv0 %.3f %.3f %.3f %.3f | imv0 %.3f %.3f %.3f %.3f | specpar %.3f %.3f %.3f %.3f %.3f %.3f\n",
                      S.ff_mv[0][0], S.ff_mv[0][1], S.ff_mv[0][2], S.ff_mv[0][3],
                      S.ff_imv[0][0], S.ff_imv[0][1], S.ff_imv[0][2], S.ff_imv[0][3],
                      S.specular_params[0], S.specular_params[1], S.specular_params[2],
                      S.specular_params[3], S.specular_params[4], S.specular_params[5]);
          }
      } }
}

/* RECOMP_GL_FOGLOG=1: each distinct fog state draws run with, the first
 * time one does (up to 256 of them) -- enable, mode, how the distance is
 * made, colour, the three parameters, the plane, and which pipeline
 * drew. Distinct states rather than changes: this title switches fog on
 * and off between neighbouring batches, and a log of changes was used up
 * on the first level frames. */
static void probe_fog(void)
{
    { static int n; static uint32_t seen[256][12];
      if (sw_given(SW_RECOMP_GL_FOGLOG) && n < 256) {
          uint32_t cur[12]; int k;
          cur[0] = S.fog_enable; cur[1] = S.fog_mode; cur[2] = S.fog_gen_mode; cur[3] = S.fog_color;
          memcpy(&cur[4], S.fog_params, 12); memcpy(&cur[7], S.fog_plane, 16);
          cur[11] = S.xf_mode == NV2A_XF_MODE_FIXED;
          for (k = 0; k < n; k++) if (!memcmp(cur, seen[k], sizeof cur)) break;
          if (k == n) {
              memcpy(seen[n++], cur, sizeof cur);
              recomp_log("[FOG] draw %u flip %u: enable %u mode %04X gen %u colour %08X params %g %g %g"
                      " plane %g %g %g %g | %s\n",
                      S.draws, S.flips, S.fog_enable, S.fog_mode, S.fog_gen_mode, S.fog_color,
                      S.fog_params[0], S.fog_params[1], S.fog_params[2],
                      S.fog_plane[0], S.fog_plane[1], S.fog_plane[2], S.fog_plane[3],
                      S.xf_mode == NV2A_XF_MODE_FIXED ? "fixed-function" : "program");
          }
      } }
}

/*
 * RECOMP_GL_INTERP=1: run the title's own vertex program on the CPU and
 * compare with where the shader put the vertex.
 *
 * Everything cheap has been eliminated. What remains is that either the
 * translation of this program is wrong or the constants it reads are, and
 * those two produce the same picture. This interpreter is written from the
 * decoded instruction stream rather than from the generated shader, so a
 * mistake would have to be made twice, independently; if it agrees with
 * what is on screen, the translation is right and the data is wrong.
 */
static void probe_interp(const float *vbuf, uint32_t out_n, const int *attr_at)
{
    { static int shown;
      if (sw_given(SW_RECOMP_GL_INTERP) && shown < 6 && out_n >= 3 && S.xf_mode != NV2A_XF_MODE_FIXED) {
          Nv2aVshProgram vp;
          uint32_t start = S.prog_start < NV2A_VSH_MAX_INSNS ? S.prog_start : 0;
          int len = nv2a_vsh_decode(S.prog + start * 4,
                                    (int)(NV2A_VSH_MAX_INSNS - start), &vp);
          if (len > 0 && (vp.outputs_written & 1u)) {
              float vin[16][4], pos[4];
              int a, cmp;
              memset(vin, 0, sizeof vin);
              for (a = 0; a < NUM_ATTRS; a++) {
                  if (attr_at[a] >= 0)
                      memcpy(vin[a], &vbuf[attr_at[a]], 4 * sizeof(float));
                  else
                      memcpy(vin[a], S.const_attr[a], 4 * sizeof(float));
              }
              cmp = nv2a_vsh_interp(&vp, vin, S.u.c, pos);
              if (cmp) {
                  float sx = pos[3] != 0.0f ? pos[0] / pos[3] : pos[0];
                  float sy = pos[3] != 0.0f ? pos[1] / pos[3] : pos[1];
                  float sz = pos[3] != 0.0f ? pos[2] / pos[3] : pos[2];
                  shown++;
                  if (shown == 1) {
                      char dis[4096];
                      int nz = 0, q;
                      if (nv2a_vsh_disasm(&vp, dis, sizeof dis))
                          recomp_log("  [INTERP] the program:\n%s", dis);
                      for (q = 0; q < NV2A_VSH_NUM_CONSTS; q++)
                          if (S.u.c[q][0] || S.u.c[q][1]
                           || S.u.c[q][2] || S.u.c[q][3]) nz++;
                      recomp_log("  [INTERP] %d non-zero constants; "
                              "c[0]=(%.3f %.3f %.3f %.3f)\n", nz,
                              S.u.c[0][0], S.u.c[0][1],
                              S.u.c[0][2], S.u.c[0][3]);
                  }
                  recomp_log("  [INTERP] %d-instruction program, "
                          "v0=(%.1f %.1f %.1f %.1f) -> oPos=(%.1f %.1f %.1f "
                          "%.4f)  /w=(%.1f %.1f %.1f)  verts=%u\n",
                          len, vin[0][0], vin[0][1], vin[0][2], vin[0][3],
                          pos[0], pos[1], pos[2], pos[3], sx, sy, sz, out_n);
              }
          }
      } }
}

/* RECOMP_GL_ATTRFMT=1: which vertex formats each pipeline uses.
 *
 * A position decoded in the wrong format is displaced rather than
 * destroyed, which is exactly what the traffic and the characters look
 * like -- and they are the programmable pipeline's geometry. If they are
 * arriving in a format this decoder guesses at, that is the bug; if they
 * are plain floats, it is not. */
static void probe_attr_formats(const VtxLive *live, int nlive)
{
    { const int on = sw_given(SW_RECOMP_GL_ATTRFMT);
      static uint32_t seen[2][8];
      static uint32_t n;
      if (on) {
          int pipe = (S.xf_mode == NV2A_XF_MODE_FIXED) ? 0 : 1, j;
          for (j = 0; j < nlive; j++)
              if (live[j].idx == 0 && live[j].type < 8)
                  seen[pipe][live[j].type]++;
          if (++n % 200000 == 0) {
              static const char *nm[8] = { "D3DCOLOR", "short-normalised",
                  "float", "?3", "ubyte-normalised", "short", "packed-11/11/10",
                  "?7" };
              int k, q;
              for (k = 0; k < 2; k++) {
                  recomp_log("  [ATTR] position format, %s pipeline:",
                          k ? "programmable" : "fixed-function");
                  for (q = 0; q < 8; q++)
                      if (seen[k][q]) recomp_log("  %s x%u", nm[q], seen[k][q]);
                  recomp_log("\n");
              }
          }
      } }
}

/* The probes at each point of the draw, in its order. Once its last
 * vertex's attributes are fetched. */
static void draw_probes_fetched(const Nv2aDraw *d)
{
    probe_sticky_unset(d->n);
}

/* Once the layout of what the program reads is known. */
static void draw_probes_layout(const Nv2aDraw *d)
{
    probe_sticky_inherited(d->n, d->slot, d->const_mask);
    probe_dma_census(d->out_n, d->inl);
}

/* Once the vertices are gathered. */
static void draw_probes_gathered(const Nv2aDraw *d)
{
    probe_program_dump(d->vbuf, d->out_n, d->slot);
    probe_first_draws(d->vbuf, d->out_n, d->slot, d->inl, d->stride_floats);
}

/* Once the viewport is known. */
static void draw_probes_viewport(void)
{
    probe_depth_ranges();
    probe_viewports();
}

/* Just before the draw is drawn. 1 when the x-ray drew it (probe_movers). */
static int draw_probes_before(const Nv2aDraw *d)
{
    probe_array_batch(d->vbuf, d->out_n, d->inl, d->stride_floats);
    probe_dump_z(d->vbuf, d->out_n, d->stride_floats, d->attr_at);
    probe_curtain(d->vbuf, d->out_n, d->stride_floats, d->attr_at);
    probe_slot_census(d->slot);
    probe_surfaces(d->slot);
    probe_mover_pos(d->out_n, d->slot, d->live, d->nlive, d->attr_at);
    probe_sine_table();
    probe_frame_chars(d->n, d->slot);
    probe_pipes(d->n);
    return probe_movers(d->vbuf, d->out_n, d->mode, d->slot, d->stride_floats, d->attr_at);
}

/* Once it is drawn. */
static void draw_probes_drawn(const Nv2aDraw *d)
{
    probe_dark_hunt(d->vbuf, d->out_n, d->slot, d->stride_floats, d->attr_at);
    probe_object_matrices(d->out_n, d->slot);
    probe_movers_placed(d->vbuf, d->out_n, d->slot, d->stride_floats, d->attr_at);
    probe_world_heights(d->vbuf, d->out_n, d->slot, d->stride_floats, d->attr_at);
    probe_dump_world(d->vbuf, d->out_n, d->slot, d->stride_floats, d->attr_at);
    probe_char_log(d->vbuf, d->out_n, d->slot, d->stride_floats, d->attr_at, d->vc_vb);
    probe_spy_tex(d->vbuf, d->out_n, d->slot, d->stride_floats, d->attr_at);
    probe_huge(d->vbuf, d->out_n, d->slot, d->stride_floats, d->attr_at);
    probe_distances(d->vbuf, d->out_n, d->slot, d->stride_floats, d->attr_at);
    probe_pos_range(d->vbuf, d->out_n, d->slot, d->stride_floats, d->attr_at);
    probe_skin(d->vbuf, d->out_n, d->fan_expand, d->slot, d->stride_floats, d->live, d->nlive, d->attr_at);
}

/* Once it is counted in the profile and the frame. */
static void draw_probes_counted(const Nv2aDraw *d)
{
    probe_state_at(d->vbuf, d->out_n, d->slot);
    probe_capture(d->vbuf, d->out_n, d->slot, d->stride_floats);
    probe_dump_draw();
    probe_draw_log(d->vbuf, d->out_n, d->slot, d->stride_floats, d->attr_at);
    probe_ring(d->vbuf, d->out_n, d->stride_floats, d->vc_vb);
}

/* Once it has its number (S.draws). */
static void draw_probes_numbered(const Nv2aDraw *d)
{
    probe_lights(d->out_n);
    probe_fog();
}

/* Once its triangles are counted. */
static void draw_probes_last(const Nv2aDraw *d)
{
    probe_interp(d->vbuf, d->out_n, d->attr_at);
    probe_attr_formats(d->live, d->nlive);
}

/* Indices: an explicit list, a DRAW_ARRAYS range, or the implicit
 * 0..n-1 of an inline batch.
 *
 * 0 when there is nothing to draw. */
static int draw_indices(Nv2aDraw *d)
{
    const int inl = d->inl;
    uint32_t n, i;
    if (inl) {
        uint32_t vsize = 0;
        for (i = 0; i < NUM_ATTRS; i++) {
            const Attr *a = &S.attr[i];
            uint32_t bytes = !a->size ? 0
                           : (a->type == 0) ? 4
                           : (a->type == 2) ? 4 * a->size
                           : (a->type == 1 || a->type == 5) ? 2 * a->size
                           : (a->type == 6) ? 4 : a->size;
            if (!bytes) continue;
            bytes = (bytes + 3) & ~3u;
            S.attr[i].offset = vsize;
            vsize += bytes;
        }
        if (!vsize) return 0;
        for (i = 0; i < NUM_ATTRS; i++)
            if (S.attr[i].size) S.attr[i].stride = vsize;
        n = S.inline_count * 4 / vsize;
        if (n > MAX_INDICES) n = MAX_INDICES;
        for (i = 0; i < n; i++) S.idx[i] = i;
        S.idx_count = n;
    } else {
        /* Both kinds of batch arrive here now: NV097_ARRAY_ELEMENT appends
         * indices, and NV097_DRAW_ARRAYS appends the ranges it names. */
        n = S.idx_count;
    }
    batch_size_note(inl, n);
    d->n = n;
    return n >= 1;
}

/* The attributes this draw fetched from arrays keep its last vertex's
 * values (Sticky vertex attributes, above). Done before anything below
 * can drop the draw, because the hardware would have fetched it
 * regardless; the draw's own constant attributes are the ones with no
 * array, which this leaves alone. */
static void draw_sticky(const Nv2aDraw *d)
{
    const uint32_t n = d->n;
    const int inl = d->inl;
    uint32_t i;
    {
        uint32_t last = S.idx[n - 1];
        for (i = 0; i < NUM_ATTRS; i++) {
            const Attr *a = &S.attr[i];
            if (!a->size || !a->stride || (!inl && !a->offset)) continue;
            /* This reads arrays the draw's program may not read -- the
             * hardware fetches every enabled one -- so an array left enabled
             * with a stale address is read here and nowhere else. Only
             * where guest memory is known to be: RAM, the contiguous
             * window, the tiled alias. */
            if (!inl) {
                uint32_t va = nv2a_gl_resolve(a->offset);
                uint64_t end = (uint64_t)va + (uint64_t)(last + 1) * a->stride;
                if (!((end <= 0x04000000u)
                      || (va >= XBOX_CONTIG_BASE && end <= (uint64_t)XBOX_CONTIG_BASE + XBOX_CONTIG_SIZE)
                      || (va >= 0xF0000000u && end <= 0xF4000000u)))
                    continue;
            }
            fetch(a, last, S.const_attr[i], inl);
        }
    }
}

/* Display > HUD > Disable HUD (nv2a_hud_scale.h), or photo mode's hold:
 * nothing between the marks of a HUD piece the HUD scale sizes is drawn,
 * 2D, 3D and text alike, in any view. After the sticky attributes above,
 * which the hardware fetches whether or not the draw is made. The first
 * draw left out of each piece is logged.
 *
 * 1 when the draw is left out. */
static int draw_hud_hidden(void)
{
    if ((g_hud_flags & NV2A_WIDE_HUD_SIZED) && (g_hud_off || g_hud_held)) {
        static unsigned char told[256];
        if (!told[g_hud_piece & 0xFFu]) {
            told[g_hud_piece & 0xFFu] = 1;
            recomp_log("[HUD] piece %u: not drawn (HUD %s)\n", g_hud_piece,
                    g_hud_off ? "disabled" : "hidden for photo mode");
        }
        return 1;
    }
    return 0;
}

/* Quad expansion: 0,1,2 2,3,0 per quad; a strip pairs successive edges.
 *
 * The vertices drawn for n indices: n, or a quad list's or strip's as
 * triangles. */
static uint32_t draw_out_count(uint32_t n, uint32_t fan_expand)
{
    uint32_t out_n;
    out_n = n;
    if (fan_expand == 1) out_n = (n / 4) * 6;
    if (fan_expand == 2) out_n = (n >= 4) ? ((n - 2) / 2) * 6 : 0;
    return out_n;
}

/*
 * The vertex layout, cut down to what this draw actually needs.
 *
 * Every vertex used to be expanded to all sixteen attributes, four floats
 * each, whether the program read them or not: 256 bytes a vertex and
 * sixteen decode calls a vertex regardless. Measured on an M2 Pro in the
 * title-screen level, that was 39 MB of vertex data and 32 million decode
 * calls a second -- and the profile said 93% of the frame was spent
 * outside the GL calls entirely, which is where those decode calls live.
 *
 * Three things come out of it:
 *
 *   - An attribute the program does not read is not fetched at all.
 *   - An attribute the program reads but the title supplies no array for
 *     is a constant for the whole draw, so it goes in with
 *     glVertexAttrib4f once instead of being written into every vertex.
 *   - The base pointer, stride, type and size are resolved once per draw
 *     rather than recomputed per vertex per attribute. The address
 *     translation alone was running thirty-two million times a second.
 *
 * A JSRF vertex reads four or five attributes, so this is the difference
 * between 256 bytes a vertex and about 80.
 */
static void draw_layout(Nv2aDraw *d)
{
    const int inl = d->inl, slot = d->slot;
    VtxLive *live = d->live;
    int *attr_at = d->attr_at;
    int nlive = 0;
    uint32_t const_mask = 0, stride_floats, i;
    {
        uint32_t inputs = nv2a_gl_pcache[slot].inputs;
        for (i = 0; i < NUM_ATTRS; i++) {
            const Attr *a = &S.attr[i];
            attr_at[i] = -1;
            if (!(inputs & (1u << i))) continue;
            if (!a->size || !a->stride || (!inl && !a->offset)) {
                const_mask |= 1u << i;
                continue;
            }
            live[nlive].base = inl
                ? (const uint8_t *)S.inline_buf + a->offset
                : nv2a_gl_guest(nv2a_gl_resolve(a->offset));
            live[nlive].stride = a->stride;
            live[nlive].type   = (uint8_t)a->type;
            live[nlive].size   = (uint8_t)(a->size > 4 ? 4 : a->size);
            live[nlive].idx    = (uint8_t)i;
            attr_at[i] = nlive * 4;
            nlive++;
        }
        stride_floats = (uint32_t)nlive * 4;
        if (!stride_floats) stride_floats = 4;   /* a stride of zero is not a
                                                  * layout GL will accept */
    }
    d->nlive = nlive;
    d->const_mask = const_mask;
    d->stride_floats = stride_floats;
}

/* The vertices: from the vertex cache's kept buffer, or converted into
 * vbuf. 0 when vbuf can't be had. */
static int draw_gather(Nv2aDraw *d)
{
    static float *vbuf;
    static uint32_t vbuf_cap;
    const uint32_t n = d->n, out_n = d->out_n, fan_expand = d->fan_expand, stride_floats = d->stride_floats;
    const int mode = d->mode, slot = d->slot, inl = d->inl, nlive = d->nlive;
    const VtxLive *live = d->live;
    const int *attr_at = d->attr_at;
    uint32_t vc_vb = 0, k;
    int vc_i32 = 0, vc_seq = 0, wide2d;
    /* The 2D draws the widescreen squeeze measures (below): it reads their
     * converted positions back, so they take the old path. */
    wide2d = nv2a_wide_scene() && draw_screen_space(slot) && attr_at[0] >= 0
          && nv2a_wide_frame_sized(S.clip_w, S.clip_h);

    { double vbo0 = nv2a_prof.vbo;   /* vc_prepare's uploads count as vbo */
      PROF_T0();
    /* The pause map's (NV2A_WIDE_HUD_LINES) too, whose lines' positions are
     * made longer in place (below). */
    /* And the prompts' textures' (prompts_upright_draw), whose button faces it moves. */
    if (!inl && out_n >= VC_MIN_N && !wide2d && g_hud_side != NV2A_WIDE_HUD_LINES && vc_on()
     && !prompts_upright_wanted())
        vc_vb = vc_prepare(live, nlive, stride_floats, n, fan_expand, out_n,
                           &vc_i32, &vc_seq);
    if (!vc_vb) {
        if (nv2a_vc) g_vc_st.old_path++;
        if (vbuf_cap < out_n * stride_floats) {
            vbuf_cap = out_n * stride_floats + 4096;
            free(vbuf);
            vbuf = (float *)malloc(vbuf_cap * sizeof(float));
            if (!vbuf) { vbuf_cap = 0; return 0; }
        }
        for (k = 0; k < out_n; k++) {
            uint32_t src_i;
            if (fan_expand == 1) {
                static const uint32_t q[6] = { 0, 1, 2, 2, 3, 0 };
                src_i = S.idx[(k / 6) * 4 + q[k % 6]];
            } else if (fan_expand == 2) {
                static const uint32_t q[6] = { 0, 1, 3, 3, 2, 0 };
                src_i = S.idx[(k / 6) * 2 + q[k % 6]];
            } else {
                src_i = S.idx[k];
            }
            vtx_convert(live, nlive, src_i, &vbuf[k * stride_floats]);
        }
        /* A pack's button pictures on the menus' turned buttons, upright. */
        prompts_upright_draw(vbuf, out_n, stride_floats, attr_at, mode, slot);
    }
    if (PROF_ON()) nv2a_prof.verts += prof_now() - _t0 - (nv2a_prof.vbo - vbo0); }
    d->vbuf = vbuf;
    d->vc_vb = vc_vb;
    d->vc_i32 = vc_i32;
    d->vc_seq = vc_seq;
    return 1;
}

/* Widescreen's 2D squeeze (nv2a_wide.h): whether this draw's 2D is
 * squeezed into the 4:3 screen, from its extent. */
static void draw_wide_squeeze(const Nv2aDraw *d)
{
    const float *vbuf = d->vbuf;
    const uint32_t out_n = d->out_n, stride_floats = d->stride_floats;
    const int slot = d->slot;
    const int *attr_at = d->attr_at;
    g_wide_squeeze = 0;
    memset(g_wide_ext, 0, sizeof g_wide_ext);
    if (nv2a_wide_scene() && draw_screen_space(slot) && attr_at[0] >= 0
        && nv2a_wide_frame_sized(S.clip_w, S.clip_h)) {
        float lo = 1e30f, hi = -1e30f, ylo = 1e30f, yhi = -1e30f;
        uint32_t k3;
        for (k3 = 0; k3 < out_n; k3++) {
            const float *p3 = &vbuf[(size_t)k3 * stride_floats + (uint32_t)attr_at[0]];
            if (p3[0] < lo) lo = p3[0];
            if (p3[0] > hi) hi = p3[0];
            if (p3[1] < ylo) ylo = p3[1];
            if (p3[1] > yhi) yhi = p3[1];
        }
        /* In NDC, through the viewport the epilogue divides by: D3D's own
         * copy of the scene to the display works in the surface's scaled
         * pixels (0..2560 at 4x), the title's overlays in 640x480 ones. */
        g_wide_ext[0] = lo; g_wide_ext[1] = hi; g_wide_ext[2] = ylo; g_wide_ext[3] = yhi;
        nv2a_wide_extent_ndc(g_wide_ext, S.u.vp_off, S.u.vp_scale);
        /* Spanning (nearly) the whole width or the whole height: a backdrop,
         * a fade, a frame -- left to fill the 16:9 screen. Anything smaller
         * is an overlay and keeps its shape. */
        if (nv2a_wide_overlay(g_wide_ext)) g_wide_squeeze = 1;
        /* On a frame a plain menu draws in (the side fill, nv2a_wide.h), from
         * its mark on, or from the start of the frame after a filled one:
         * its full-screen art, textured and no copy of the frame, is fitted
         * into the 4:3 screen with the rest of the menu, keeping its shape;
         * the fill carries its edges out to the screen's at the flip. */
        if ((g_wide_fill || g_wide_fill_last || g_hud_side == NV2A_WIDE_HUD_BARS)
            && !g_wide_squeeze) {
            int st, textured = 0, copy = 0, tst = -1;
            for (st = 0; st < 4; st++) {
                if (!S.psh.tex_bound[st]) continue;
                textured = 1;
                if (tst < 0) tst = st;
                if (surface_find(S.tex[st].offset, 0, 0, 1) >= 0) copy = 1;
            }
            if (nv2a_wide_fill_fits(g_wide_ext, textured, copy)) g_wide_squeeze = 1;
            /* A part whose bars go across (NV2A_WIDE_HUD_BARS, the title's
             * own draws) is fitted the same way: its full-screen art
             * squeezed, keeping its shape; an untextured layer (a fade, a
             * flash) or a copy of the frame left full width. */
            /* The first few full-screen draws on filled frames, each kind
             * once, with what decided it: what each plain menu's frames
             * hold is known from the game's log, not the code. */
            if (g_wide_fill || g_wide_fill_last) { static unsigned told[8]; static int lines;
              unsigned kind = (unsigned)(g_wide_squeeze ? 1 : 0) | (copy ? 2u : textured ? 4u : 0u);
              if (lines < 12 && !(told[kind] & (1u << (g_wide_fill ? 1 : 0)))) {
                  told[kind] |= 1u << (g_wide_fill ? 1 : 0);
                  lines++;
                  recomp_log("[WIDE] piece %u: full-screen %s (x %.2f..%.2f, y %.2f..%.2f in "
                          "NDC, texture %ux%u, stencil %s) %s, %s\n", g_wide_fill_piece,
                          copy ? "copy of the frame" : textured ? "art" : "layer, untextured",
                          (double)g_wide_ext[0], (double)g_wide_ext[1], (double)g_wide_ext[2],
                          (double)g_wide_ext[3], tst >= 0 ? (unsigned)S.tex[tst].width : 0u,
                          tst >= 0 ? (unsigned)S.tex[tst].height : 0u, S.stencil_en ? "on" : "off",
                          g_wide_squeeze ? "fitted into the 4:3 screen for the side fill"
                                         : "left full width",
                          g_wide_fill ? "after the menu's mark"
                                      : "before the menu's mark, on the frame after a filled one");
              } }
        }
        /* RECOMP_WIDE_NOSQUEEZE=1 (test only): measure, never squeeze. */
        { const int nosq = sw_given(SW_RECOMP_WIDE_NOSQUEEZE);
          if (nosq) g_wide_squeeze = 0; }
    }
    /* A menu part drawn across the width (nv2a_wide.h, NV2A_WIDE_HUD_ACROSS):
     * its 2D is left unsqueezed, which stretches it across with the frame,
     * as its 3D is below. Text that runs the whole width (_WHOLE), a
     * ticker, is squeezed whatever its span: a long line spans more than an
     * overlay does, and would be stretched. */
    if (g_hud_side == NV2A_WIDE_HUD_ACROSS || g_hud_side == NV2A_WIDE_HUD_OVER) g_wide_squeeze = 0;
    if (g_hud_side == NV2A_WIDE_HUD_WHOLE && nv2a_wide_scene() && draw_screen_space(slot)
        && nv2a_wide_frame_sized(S.clip_w, S.clip_h))
        g_wide_squeeze = 1;
}

/*
 * A 3D view inside a 2D frame -- the character select's two windows onto
 * the stage, a split screen. The title points it at a part of the screen
 * with a window clip rectangle (and a viewport to match). Widened, its
 * picture comes out 4:3-shaped once the window stretches it again, as
 * everything 3D does; but its rectangle is where the title put it on a
 * 4:3 screen, while the frame around it is an overlay and was squeezed
 * toward the centre -- so the stretch carried the picture out from under
 * its frame: the character slid out of his window, and the select screen
 * drew a strip of the stage outside the panel altogether. Moved toward
 * the centre by the same 3/4 as the frame, and clipped to the frame's
 * squeezed rectangle, the view lines up and shows what the console's did
 * -- the wider camera fills a narrower window. A view that fills the
 * width is the scene itself and is left alone.
 *
 * It returns the framed rule's move, before any other.
 */
static float draw_wide_framed(int slot)
{
    g_wide_shift = 0.0f;
    if (nv2a_wide_scene() && !g_wide_squeeze && nv2a_wide_frame_sized(S.clip_w, S.clip_h)
        && !draw_screen_space(slot)
        && S.wclip_valid && S.wclip_type == 0) {
        uint32_t x0 =  S.wclip_h[0]        & 0xFFFu;
        uint32_t x1 = (S.wclip_h[0] >> 16) & 0xFFFu;
        uint32_t y0 =  S.wclip_v[0]        & 0xFFFu;
        uint32_t y1 = (S.wclip_v[0] >> 16) & 0xFFFu;
        g_wide_shift = nv2a_wide_shift(x0, x1, y0, y1, g_wide_s);
    }
    float framed = g_wide_shift;   /* the framed rule's move, before any other */
    /*
     * A squeezed overlay in a viewport narrower than the frame -- a split
     * screen's HUD, in its player's viewport -- squeezed about the frame's
     * centre, not its viewport's (nv2a_wide_overlay_shift): its x are the
     * frame's pixels, and its clip, below, is squeezed about the frame's
     * centre. Squeezed about its viewport's, each player's HUD sat 40 title
     * pixels outward of its view at 16:9, and was cut at the view's edge.
     * One player's viewport is the frame, and moves nothing. A HUD piece
     * moved to its edge, below, takes the place of this.
     */
    if (g_wide_squeeze) {
        float centre = S.u.vp_off[0] - NV2A_D3D_NUDGE;
        g_wide_shift = nv2a_wide_overlay_shift(centre, S.u.vp_scale[0], g_wide_s);
        if (g_wide_shift != 0.0f) {
            /* Each viewport's first, up to eight of them. */
            static float told[8];
            static unsigned n_told;
            unsigned k = 0;
            while (k < n_told && told[k] != centre) k++;
            if (k == n_told && n_told < 8) {
                told[n_told++] = centre;
                recomp_log("[WIDE] 2D in a viewport centred at %.1f, %.1f wide: squeezed "
                        "about the frame's centre, moved %.1f title pixels\n",
                        (double)centre, 2.0 * (double)S.u.vp_scale[0], (double)g_wide_shift);
            }
        }
    }
    return framed;
}

/*
 * The HUD at the screen's edges (nv2a_wide.h): between a HUD piece's
 * marks, its draws -- its squeezed 2D and its 3D alike -- move to the
 * edge of its side, by what the squeeze left between the 4:3 edge and
 * the screen's, and their clip moves with them (the window clip, below).
 * Only on the frame of a widened scene, and only where the piece has the
 * whole view: a screen-space draw that isn't squeezed (a backdrop) stays,
 * and so does a split screen's HUD, in its player's narrower viewport
 * (lined up with it, above) or framed view. A piece in a viewport of its
 * own (NV2A_WIDE_HUD_OWN_VIEW, a strip its digits roll through) fills
 * that viewport, so its 2D is squeezed whatever its span, and moves from
 * that viewport's centre: its x is the frame's, but the shader squeezes
 * it about the viewport's. A menu's part on a backdrop drawn in two
 * copies (NV2A_WIDE_HUD_ON_GRID) moves with its side's copy, by whole
 * steps of the grid (nv2a_wide_hud_grid_shift), so it keeps its cell.
 *
 * A menu part drawn across the width (NV2A_WIDE_HUD_ACROSS), a
 * background grid or bar the game laid out for the 4:3 screen, isn't
 * moved but stretched: its 3D, which the widened projection leaves in
 * the middle 4:3 at its shape, is stretched about the screen's centre
 * until that 4:3 fills the screen (nv2a_wide_across_stretch), and its 2D
 * was left unsqueezed (above), which does the same. Neither is clipped
 * to the 4:3 screen. The first draw of each part is logged. Its grid, a
 * 3D mesh of many vertices (nv2a_wide_slab), isn't stretched but drawn
 * as the backdrop's two copies, so its cells keep the backdrop's lines;
 * a plain part (NV2A_WIDE_HUD_PLAIN) has no grid, and all of it is
 * stretched. Text that
 * runs the whole width (NV2A_WIDE_HUD_WHOLE) is squeezed (above) and
 * neither moved nor clipped to the 4:3 screen: the game side spread it
 * out from the centre, so it shows across the whole screen. A copy of a
 * menu's backdrop (NV2A_WIDE_HUD_LEFT_HALF or _RIGHT_HALF), which the
 * game side draws twice, is moved out by whole steps of its grid, the
 * left copy left and the right one right (nv2a_wide_half_shift), and
 * clipped to its half of the screen (the window clip, below), not to
 * the 4:3 screen; a screen-space draw in it that isn't squeezed (a
 * backdrop of its own) is only clipped, as the HUD's stays. A part
 * whose bars go across (NV2A_WIDE_HUD_BARS) is drawn as it is, not
 * clipped to the 4:3 screen, but a bar in its 3D (nv2a_wide_bar, from
 * the positions as they come in) is stretched about the screen's centre
 * as a part drawn across is: one the game parks just past a 4:3 edge is
 * parked past the screen's edge, and sweeps in from there.
 */
static void draw_wide_hud(const Nv2aDraw *d, float framed)
{
    float *vbuf = d->vbuf;
    const uint32_t out_n = d->out_n, stride_floats = d->stride_floats, vc_vb = d->vc_vb;
    const int slot = d->slot;
    const int *attr_at = d->attr_at;
    g_wide_hud = NV2A_WIDE_HUD_NONE;
    g_wide_across = 0.0f;
    g_wide_off = 0.0f;
    g_wide_whole = 0;
    g_wide_half = NV2A_WIDE_HUD_NONE;
    g_wide_bar = 0;
    g_wide_slab = 0;
    g_wide_lines = 0;
    g_wide_map = 0;
    if ((g_hud_side == NV2A_WIDE_HUD_ACROSS || g_hud_side == NV2A_WIDE_HUD_OVER)
        && nv2a_wide_scene() && nv2a_wide_frame_sized(S.clip_w, S.clip_h) && framed == 0.0f) {
        static unsigned char told[256];
        int screen = draw_screen_space(slot);
        int over = g_hud_side == NV2A_WIDE_HUD_OVER;
        if (!screen && !over && !(g_hud_flags & NV2A_WIDE_HUD_PLAIN) && nv2a_wide_slab(out_n, g_wide_s)) {
            /* The part's grid: not stretched, but drawn as a backdrop's two
             * copies are, the left one here and the right one after it
             * (wide_slab_right), each on its half of the screen. */
            static unsigned char slab_told[256];
            g_wide_slab = 1;
            g_wide_half = NV2A_WIDE_HUD_LEFT_HALF;
            g_wide_shift = nv2a_wide_half_shift(NV2A_WIDE_HUD_LEFT_HALF, g_wide_s, 0);
            if (!slab_told[g_hud_piece & 0xFFu]) {
                slab_told[g_hud_piece & 0xFFu] = 1;
                recomp_log("[WIDE] piece %u: its grid (%u vertices) drawn as the backdrop's "
                        "two copies, each moved %.1f title pixels out, not stretched\n",
                        g_hud_piece, out_n, (double)nv2a_wide_half_move(g_wide_s));
            }
        } else if (!screen) g_wide_across = nv2a_wide_across_stretch(g_wide_s) - 1.0f;
        /* A chain of sliding parts over the sides: about its anchor. */
        if (over && !screen) wide_chain_anchor();
        /* Over a filled frame's sides: they're filled draw by draw, under it. */
        if (over && g_wide_fill && !g_wide_moved) g_wide_over = 1;
        if (!g_wide_slab && !told[g_hud_piece & 0xFFu]) {
            told[g_hud_piece & 0xFFu] = 1;
            recomp_log("[WIDE] piece %u: drawn across the width%s, %s, %.3f times as wide\n",
                    g_hud_piece, !over ? "" : g_wide_fill ? ", over the filled sides"
                                                           : ", over the sides (no fill this frame)",
                    screen ? "2D unsqueezed" : "3D stretched",
                    (double)nv2a_wide_across_stretch(g_wide_s));
        }
    } else if (g_hud_side == NV2A_WIDE_HUD_LEFT_HALF || g_hud_side == NV2A_WIDE_HUD_RIGHT_HALF) {
        if (nv2a_wide_scene() && nv2a_wide_frame_sized(S.clip_w, S.clip_h) && framed == 0.0f) {
            static unsigned char told[2][256];
            int screen = draw_screen_space(slot);
            int right = g_hud_side == NV2A_WIDE_HUD_RIGHT_HALF;
            g_wide_half = g_hud_side;
            if (!screen || g_wide_squeeze)
                g_wide_shift = nv2a_wide_half_shift(g_hud_side, g_wide_s, g_wide_squeeze);
            if (!told[right][g_hud_piece & 0xFFu]) {
                told[right][g_hud_piece & 0xFFu] = 1;
                recomp_log("[WIDE] piece %u: a copy moved %.1f title pixels %s, %s, "
                        "shown on the screen's %s half\n", g_hud_piece, (double)fabsf(g_wide_shift),
                        right ? "right" : "left", !screen ? "3D" : g_wide_squeeze
                            ? "2D squeezed" : "2D unsqueezed, not moved", right ? "right" : "left");
            }
        }
    } else if (g_hud_side == NV2A_WIDE_HUD_WHOLE) {
        /* In the whole view, or in a viewport of its own that the game
         * side says is its window across the frame (NV2A_WIDE_HUD_OWN_VIEW,
         * the graffiti editor's ticker): the window stays where it is on
         * the frame, with the bar stretched under it. */
        if (g_wide_squeeze && (nv2a_wide_hud_whole_view(S.u.vp_scale[0])
                               || (g_hud_flags & NV2A_WIDE_HUD_OWN_VIEW))) {
            static unsigned char told[256];
            g_wide_whole = 1;
            if (!told[g_hud_piece & 0xFFu]) {
                told[g_hud_piece & 0xFFu] = 1;
                recomp_log("[WIDE] piece %u: text across the whole width, squeezed, "
                        "not clipped to 4:3\n", g_hud_piece);
            }
        }
    } else if (g_hud_side == NV2A_WIDE_HUD_LINES) {
        /* A menu's 3D map (the pause menus', the race preview's): drawn as
         * it is, widened with the scene, but shown only from the grey bar's
         * top down, in the light grid (the clip, below), and its yellow
         * lines made longer, as thin, to run past the screen's edges. */
        if (nv2a_wide_scene() && nv2a_wide_frame_sized(S.clip_w, S.clip_h) && framed == 0.0f) {
            static unsigned char map_told[256];
            g_wide_map = 1;
            if (!map_told[g_hud_piece & 0xFFu]) {
                map_told[g_hud_piece & 0xFFu] = 1;
                recomp_log("[WIDE] piece %u: a menu's map, shown from row %u down, in the "
                        "light grid\n", g_hud_piece, NV2A_WIDE_LINES_TOP);
            }
        }
        if (g_wide_map && !vc_vb && attr_at[0] >= 0 && out_n) {
            float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f }, span = 0.0f;
            uint32_t k3;
            int c3;
            for (k3 = 0; k3 < out_n; k3++) {
                const float *p3 = &vbuf[(size_t)k3 * stride_floats + (uint32_t)attr_at[0]];
                for (c3 = 0; c3 < 3; c3++) {
                    if (p3[c3] < lo[c3]) lo[c3] = p3[c3];
                    if (p3[c3] > hi[c3]) hi[c3] = p3[c3];
                }
            }
            for (c3 = 0; c3 < 3; c3++) if (hi[c3] - lo[c3] > span) span = hi[c3] - lo[c3];
            if (nv2a_wide_lines(span)) {
                static unsigned lines_told;
                g_wide_lines = 1;
                for (k3 = 0; k3 < out_n; k3++) {
                    float *p3 = &vbuf[(size_t)k3 * stride_floats + (uint32_t)attr_at[0]];
                    for (c3 = 0; c3 < 3; c3++) p3[c3] = nv2a_wide_lines_coord(p3[c3], span);
                }
                if (lines_told < 2) {
                    lines_told++;
                    recomp_log("[WIDE] piece %u: the map's yellow lines (%u vertices, %.1f "
                            "long as they come in): %.0f times as long, shown from row %u down\n",
                            g_hud_piece, out_n, (double)span, (double)NV2A_WIDE_LINES_LONGER,
                            NV2A_WIDE_LINES_TOP);
                }
            }
        }
    } else if (g_hud_side == NV2A_WIDE_HUD_BARS) {
        if (nv2a_wide_scene() && nv2a_wide_frame_sized(S.clip_w, S.clip_h) && framed == 0.0f) {
            static unsigned char told[2][256];
            static unsigned bars_told;
            int screen = draw_screen_space(slot);
            float bw = 0.0f, bh = 0.0f;
            if (!screen && attr_at[0] >= 0 && out_n && out_n <= NV2A_WIDE_BAR_VERTS) {
                float lo = 1e30f, hi = -1e30f, ylo = 1e30f, yhi = -1e30f;
                uint32_t k3;
                for (k3 = 0; k3 < out_n; k3++) {
                    const float *p3 = &vbuf[(size_t)k3 * stride_floats + (uint32_t)attr_at[0]];
                    if (p3[0] < lo) lo = p3[0];
                    if (p3[0] > hi) hi = p3[0];
                    if (p3[1] < ylo) ylo = p3[1];
                    if (p3[1] > yhi) yhi = p3[1];
                }
                bw = hi - lo; bh = yhi - ylo;
                g_wide_bar = nv2a_wide_bar(out_n, bw, bh);
            }
            if (g_wide_bar) {
                g_wide_across = nv2a_wide_across_stretch(g_wide_s) - 1.0f;
                /* The first few bars, with their sizes. */
                if (bars_told < 6) {
                    bars_told++;
                    recomp_log("[WIDE] piece %u: a bar (%u vertices, %.3f wide, %.3f tall as "
                            "they come in), 3D stretched across, %.3f times as wide\n",
                            g_hud_piece, out_n, (double)bw, (double)bh,
                            (double)nv2a_wide_across_stretch(g_wide_s));
                }
            } else if (!told[screen][g_hud_piece & 0xFFu]) {
                told[screen][g_hud_piece & 0xFFu] = 1;
                recomp_log("[WIDE] piece %u: %s, not clipped to the 4:3 screen\n",
                        g_hud_piece, screen ? (g_wide_squeeze ? "2D squeezed" : "2D left full width")
                                            : "3D drawn as it is");
            }
        }
    } else if (g_hud_side != NV2A_WIDE_HUD_NONE && g_hud_side != NV2A_WIDE_HUD_MIDDLE
        && nv2a_wide_scene() && nv2a_wide_frame_sized(S.clip_w, S.clip_h) && framed == 0.0f) {
        int screen = draw_screen_space(slot);
        int own = screen && (g_hud_flags & NV2A_WIDE_HUD_OWN_VIEW)
               && fabsf(S.u.vp_scale[0]) > 1e-6f;
        if (own) g_wide_squeeze = 1;
        if (!screen || (g_wide_squeeze && (own || nv2a_wide_hud_whole_view(S.u.vp_scale[0])))) {
            float centre = own ? S.u.vp_off[0] - NV2A_D3D_NUDGE : 0.5f * (float)NV2A_SCALE_FRAME_W;
            g_wide_hud = g_hud_side;
            g_wide_shift = (g_hud_flags & NV2A_WIDE_HUD_ON_GRID)
                ? nv2a_wide_hud_grid_shift(g_hud_side, g_wide_s, g_wide_squeeze, centre)
                : nv2a_wide_hud_shift(g_hud_side, g_wide_s, g_wide_squeeze, centre);
        }
    }
}

/*
 * Display > HUD > HUD scale (nv2a_hud_scale.h): between the marks of a
 * HUD piece it sizes, in one player's view, each draw -- 2D and 3D
 * alike, after any move to its edge above -- is drawn at its size about
 * the inner corner of the HUD's margin on the piece's side, at the top
 * or the bottom (the screen's centre for a piece in the middle), by the
 * shader's hudSize, and its window clip with it (below). The margin
 * across is the squeeze's share of the title's where the piece was moved
 * to the wide screen's edge. Each piece is logged at each size, with its
 * first screen-space draw's extent, so a log shows each piece's corner.
 */
static void draw_hud_size(const Nv2aDraw *d)
{
    const float *vbuf = d->vbuf;
    const uint32_t out_n = d->out_n, stride_floats = d->stride_floats, vc_vb = d->vc_vb;
    const int slot = d->slot;
    const int *attr_at = d->attr_at;
    g_hud_size[0] = g_hud_size[1] = g_hud_size[2] = 0.0f;
    if ((g_hud_flags & NV2A_WIDE_HUD_SIZED) && g_hud_whole
        && nv2a_wide_frame_sized(S.clip_w, S.clip_h)) {
        int tenths = g_hud_tenths;
        float k = nv2a_hud_size(tenths);
        if (k != 1.0f) {
            static unsigned char told[256];
            int moved = g_wide_hud == NV2A_WIDE_HUD_LEFT || g_wide_hud == NV2A_WIDE_HUD_RIGHT;
            nv2a_hud_anchor(g_hud_side, (g_hud_flags & NV2A_WIDE_HUD_LOW) != 0,
                            moved ? g_wide_s : 1.0f, &g_hud_size[1], &g_hud_size[2]);
            g_hud_size[0] = k - 1.0f;
            if (told[g_hud_piece & 0xFFu] != (unsigned char)tenths
                && (!draw_screen_space(slot) || (!vc_vb && attr_at[0] >= 0))) {
                char ext[96] = ", 3D";
                told[g_hud_piece & 0xFFu] = (unsigned char)tenths;
                if (draw_screen_space(slot)) {
                    float lo = 1e30f, hi = -1e30f, ylo = 1e30f, yhi = -1e30f;
                    uint32_t k4;
                    for (k4 = 0; k4 < out_n; k4++) {
                        const float *p4 = &vbuf[(size_t)k4 * stride_floats + (uint32_t)attr_at[0]];
                        if (p4[0] < lo) lo = p4[0];
                        if (p4[0] > hi) hi = p4[0];
                        if (p4[1] < ylo) ylo = p4[1];
                        if (p4[1] > yhi) yhi = p4[1];
                    }
                    snprintf(ext, sizeof ext, ", its 2D at x %.0f..%.0f, y %.0f..%.0f",
                             (double)lo, (double)hi, (double)ylo, (double)yhi);
                }
                recomp_log("[HUD] piece %u: drawn at %.1fx about (%.3f, %.3f) in NDC%s%s\n",
                        g_hud_piece, (double)k, (double)g_hud_size[1],
                        (double)g_hud_size[2], moved ? ", at the wide screen's edge" : "", ext);
            }
        }
    }
}

/*
 * The side fill drawn draw by draw (nv2a_wide_fill_copy): on a filled
 * frame, from the menu's mark on, each draw on the widened frame that
 * isn't a part with a side of its own is drawn in the middle, between
 * the source columns, and again on each side, magnified about its source
 * (wide_fill_copies), so that a part drawn over the sides (the moving
 * rectangles) is kept there and the sides show what is under it. A copy
 * of the frame (a draw that samples one of the title's surfaces) carries
 * the sides as they are. Until the frame has such a part, the flip still
 * copies the columns over all of it (nv2a_present), as it did before.
 */
static void draw_wide_copy(void)
{
    g_wide_copy = 0;
    if (g_wide_fill && !g_wide_moved && g_hud_side == NV2A_WIDE_HUD_NONE && nv2a_wide_scene()
        && nv2a_wide_frame_sized(S.clip_w, S.clip_h) && g_cur_surf >= 0
        && nv2a_gl_surf[g_cur_surf].shape > NV2A_WIDE_4_3 && g_fbo_pw && g_fbo_ph) {
        int st, copy = 0;
        for (st = 0; st < 4; st++)
            if (S.psh.tex_bound[st] && surface_find(S.tex[st].offset, 0, 0, 1) >= 0) copy = 1;
        g_wide_copy = !copy;
    }
}

/* The vertices, where each attribute sits in them, and the value of
 * each one the program reads that has no array (see the device). */
static void draw_vertices(const Nv2aDraw *d)
{
    const float *vbuf = d->vbuf;
    const uint32_t out_n = d->out_n, stride_floats = d->stride_floats, const_mask = d->const_mask, vc_vb = d->vc_vb;
    const int *attr_at = d->attr_at;
    { PROF_T0();
      if (vc_vb) {
          G->vbuf_bind(vc_vb, stride_floats, attr_at, const_mask,
                       (const float (*)[4])S.const_attr);
      } else {
          G->vertices(vbuf, out_n, stride_floats, attr_at, const_mask,
                      (const float (*)[4])S.const_attr);
          nv2a_prof.vbo_bytes += (unsigned long)out_n * stride_floats * sizeof(float);
      }
      PROF_ADD(vbo); }
}

/* The draw's program, made current. */
static void draw_program(int slot)
{
    if (g_cur_slot != slot) {
        nv2a_prof.n_prog_switch++;
        G->prog_use(nv2a_gl_pcache[slot].prog);
        g_cur_prog = nv2a_gl_pcache[slot].prog;
        g_cur_slot = slot;
        /* Uniforms belong to the program object, so a switch invalidates
         * everything remembered about them. */
        S.consts_dirty = 1;
        nv2a_gl_last.tex_enable = -1;
        nv2a_gl_last.alpha_func = -1;
        nv2a_gl_last.vp_scale[0] = 1e30f;
        nv2a_gl_last.psh_ok = 0;
    }
}

/* The viewport the shader's epilogue divides by. The title programs it
 * into the hardware registers and, separately, into the constants its own
 * program multiplies by (c[58]/c[59] in JSRF's case) -- they come from one
 * SetViewport, so they agree, and the registers are the ones that are
 * meaningful even for a program that skips the transform. Falling back to
 * the surface size keeps a title that never sets them from collapsing
 * every vertex onto the origin. */
static void draw_viewport_default(void)
{
    if (S.u.vp_scale[0] == 0.0f && S.u.vp_scale[1] == 0.0f) {
        S.u.vp_scale[0] = (float)g_fbo_w * 0.5f;
        S.u.vp_scale[1] = (float)g_fbo_h * -0.5f;
        S.u.vp_scale[2] = 1.0f; S.u.vp_scale[3] = 1.0f;
        S.u.vp_off[0] = (float)g_fbo_w * 0.5f;
        S.u.vp_off[1] = (float)g_fbo_h * 0.5f;
        S.u.vp_off[2] = 0.0f; S.u.vp_off[3] = 0.0f;
    }
}

/*
 * Which space the program left its position in.
 *
 * Mode 0 says screen pixels and un-applies the viewport; mode 1 says clip
 * space and passes it through. The fixed-function path is definitely
 * mode 0 -- the composite matrix has the viewport multiplied into it, as
 * one vertex's z of exactly 16,777,215 proved. Whether a title's own
 * vertex program is in the same space depends on whether the driver folded
 * the viewport into that program's constants or left it to the hardware
 * stage after the program, and those two produce identical pictures for
 * anything drawn in screen space to begin with -- which the interface is.
 *
 * The geometry that is neither is exactly the geometry that is in the
 * wrong place: the traffic and the characters. RECOMP_GL_POSMODE=9 asks
 * for one mode per pipeline so the two can be compared in one frame.
 */
static void draw_pos_fog_uniforms(int slot)
{
    if (nv2a_gl_uses(slot, NV2A_U_POSMODE))
        G->uniform_i(NV2A_U_POSMODE, draw_pos_mode());
    /* Whether the fog register carries a real factor or a flat 1.0, and how
     * a fog distance becomes that factor. Uniforms belong to the program
     * object, so these go in per draw like the rest -- the last three only
     * with fog on, since with it off the shader never reads them. */
    if (nv2a_gl_uses(slot, NV2A_U_FOGENABLE))
        G->uniform_i(NV2A_U_FOGENABLE, S.fog_enable ? 1 : 0);
    if (S.fog_enable && nv2a_gl_uses(slot, NV2A_U_FOGMODE)) {
        /* NV097_SET_FOG_MODE, folded for the shader: 0 linear, 1 exp,
         * 2 exp2, plus 4 for the forms that take the absolute value. */
        int m;
        switch (S.fog_mode) {
        case 0x0800: m = 1; break;   /* EXP */
        case 0x0801: m = 2; break;   /* EXP2 */
        case 0x0802: m = 5; break;   /* EXP_ABS */
        case 0x0803: m = 6; break;   /* EXP2_ABS */
        case 0x0804: m = 4; break;   /* LINEAR_ABS */
        default:     m = 0; break;   /* LINEAR (0x2601) */
        }
        G->uniform_i(NV2A_U_FOGMODE, m);
    }
    if (S.fog_enable && nv2a_gl_uses(slot, NV2A_U_FOGPARAM))
        nv2a_gl_uni2f(NV2A_U_FOGPARAM, S.fog_params[0], S.fog_params[1]);
    if (S.fog_enable && nv2a_gl_uses(slot, NV2A_U_FOGPLANE))
        G->uniform_f(NV2A_U_FOGPLANE, S.fog_plane, 1);
}

/* The fixed-function transform, for the shaders that use it. Uploaded
 * whenever it changed or the program did, since uniforms belong to the
 * program object. */
static void draw_ff_uniforms(int slot)
{
    if (nv2a_gl_uses(slot, NV2A_U_ZCLIP))
        nv2a_gl_uni2f(NV2A_U_ZCLIP, S.u.z_clip[0], S.u.z_clip[1]);
    if (nv2a_gl_uses(slot, NV2A_U_LITAMBIENT)) {
        /* RECOMP_GL_FF_LIGHT=<f>: how much light to add to a batch the title
         * asked the hardware to light. 0 keeps today's behaviour exactly. */
        const char *v = sw_text(SW_RECOMP_GL_FF_LIGHT);
        const float amt = v ? (float)atof(v) : 0.0f;
        nv2a_gl_uni1f(NV2A_U_LITAMBIENT, amt);
    }
    /* The fixed-function lighting's state, for a lit batch. Uploaded every
     * draw: the title changes the light's colour between batches (its pause
     * map colours each element that way), and uniforms are per program. */
    /* Model-view 0: the lighting's eye space, and the fog distance's. */
    if (nv2a_gl_uses(slot, NV2A_U_FFMV))
        G->uniform_f(NV2A_U_FFMV, &S.ff_mv[0][0], 4);
    /* Its inverse: the lighting's normals, and the generated texture
     * coordinates' of an unlit batch. */
    if (nv2a_gl_uses(slot, NV2A_U_FFIMV))
        G->uniform_f(NV2A_U_FFIMV, &S.ff_imv[0][0], 4);
    if (nv2a_gl_uses(slot, NV2A_U_LTSCENEAMB)) {
        G->uniform_f(NV2A_U_LTSCENEAMB, S.scene_ambient, 1);
        G->uniform_f(NV2A_U_LTMATEM, S.material_emission, 1);
        nv2a_gl_uni1f(NV2A_U_LTMATALPHA, S.material_alpha);
        G->uniform_f(NV2A_U_LTAMB, &S.light_amb[0][0], 8);
        G->uniform_f(NV2A_U_LTDIF, &S.light_dif[0][0], 8);
        G->uniform_f(NV2A_U_LTSPC, &S.light_spc[0][0], 8);
        G->uniform_f(NV2A_U_LTDIR, &S.light_dir[0][0], 8);
        G->uniform_f(NV2A_U_LTHALF, &S.light_half[0][0], 8);
        G->uniform_f(NV2A_U_LTPOS, &S.light_pos[0][0], 8);
        G->uniform_f(NV2A_U_LTATT, &S.light_att[0][0], 8);
        G->uniform_f(NV2A_U_LTRANGE, S.light_range, 8);
        G->uniform_f(NV2A_U_LTSPOTDIR, &S.light_spot_dir[0][0], 8);
        { float eye[4]; memcpy(eye, S.eye_position, sizeof eye);
          if (eye[3] == 0.0f) eye[3] = 1.0f;
          G->uniform_f(NV2A_U_LTEYE, eye, 1); }
        /* The exponent: the title hands the hardware six coefficients of
         * its own approximation (NV097_SET_SPECULAR_PARAMS), which xemu
         * fits back to an exponent. Not reconstructed here yet -- every lit
         * batch this title draws has a black specular colour. */
        nv2a_gl_uni1f(NV2A_U_LTSPECPOW, 16.0f);
    }
    if (nv2a_gl_uses(slot, NV2A_U_FFMAT)) {
        G->uniform_f(NV2A_U_FFMAT, &S.u.ff_mat[0][0], 4);
        if (nv2a_gl_uses(slot, NV2A_U_FFREVZ)) {
            float rr[4];
            ff_revz_row(rr);
            G->uniform_f(NV2A_U_FFREVZ, rr, 1);
        }
        if (nv2a_gl_uses(slot, NV2A_U_FFVPOFF)) {
            float off[4];
            nv2a_vsh_ff_vpoff(S.vp_off_reg, off);
            G->uniform_f(NV2A_U_FFVPOFF, off, 1);
        }
        if (nv2a_gl_uses(slot, NV2A_U_FFTEXMAT))
            G->uniform_f(NV2A_U_FFTEXMAT, &S.u.ff_texmat[0][0], 16);
    }
}

/* The constant file, to the program: whole when the backend takes it
 * whole, else what changed since the program last had it. */
static void draw_consts(int slot)
{
    if (!G->uniform_f_part) {
        if (S.consts_dirty) {
            PROF_T0();
            G->uniform_f(NV2A_U_C, &S.u.c[0][0], NV2A_VSH_NUM_CONSTS);
            S.consts_dirty = 0;
            PROF_ADD(unif);
            nv2a_prof.n_const_upload++;
            nv2a_prof.unif_vec4 += NV2A_VSH_NUM_CONSTS;
        }
    } else if (nv2a_gl_uses(slot, NV2A_U_C)) {
        /* What changed since this program last had the constants (see
         * g_cstamp), in runs; a gap of a few unchanged ones inside a run is
         * sent along rather than split around. */
        uint32_t from = nv2a_gl_pcache[slot].csync;
        PROF_T0();
        if (from && g_clast >= from) {
            int i = 0, ok = 1;
            while (ok && i < NV2A_VSH_NUM_CONSTS) {
                int j, g;
                if (g_cstamp[i] < from) { i++; continue; }
                j = i + 1;
                for (;;) {
                    while (j < NV2A_VSH_NUM_CONSTS && g_cstamp[j] >= from) j++;
                    for (g = j; g < NV2A_VSH_NUM_CONSTS && g < j + 4 && g_cstamp[g] < from; g++) ;
                    if (g < NV2A_VSH_NUM_CONSTS && g < j + 4) { j = g; continue; }
                    break;
                }
                ok = G->uniform_f_part(NV2A_U_C, i, &S.u.c[i][0], j - i);
                nv2a_prof.n_const_upload++;
                nv2a_prof.unif_vec4 += (unsigned long)(j - i);
                i = j;
            }
            if (!ok) from = 0;
        }
        if (!from) {
            G->uniform_f(NV2A_U_C, &S.u.c[0][0], NV2A_VSH_NUM_CONSTS);
            nv2a_prof.n_const_upload++;
            nv2a_prof.unif_vec4 += NV2A_VSH_NUM_CONSTS;
        }
        /* Up to date now. A change since the clock last ticked moves it on,
         * so that the next change is told apart from what was just sent. */
        if (g_clast == g_cclock) {
            if (++g_cclock == 0xFFFFFFF0u) {
                /* Four billion uploads in: start the clock again, and every
                 * program from nothing. */
                int k;
                memset(g_cstamp, 0, sizeof g_cstamp);
                for (k = 0; k < PROG_CACHE; k++) nv2a_gl_pcache[k].csync = 0;
                g_cclock = 1; g_clast = 0;
            }
        }
        nv2a_gl_pcache[slot].csync = g_cclock;
        S.consts_dirty = 0;
        PROF_ADD(unif);
    }
}

/* The viewport and widescreen's and HUD scale's moves, to the program,
 * when one of them or the surface changed. */
static void draw_viewport_uniforms(void)
{
    /* Widescreen's 2D squeeze (see nv2a_widescreen): ndc.x is
     * (x - vpOff.x) / vpScale.x, so 1/s more scale is s the width (at 16:9,
     * 4/3 more scale and 3/4 the width). */
    float vp_scale_eff[4];
    memcpy(vp_scale_eff, S.u.vp_scale, sizeof vp_scale_eff);
    if (g_wide_squeeze) vp_scale_eff[0] *= 1.0f / g_wide_s;
    if (memcmp(nv2a_gl_last.vp_scale, vp_scale_eff, sizeof vp_scale_eff)
     || memcmp(nv2a_gl_last.vp_off, S.u.vp_off, sizeof S.u.vp_off)
     || nv2a_gl_last.wide_shift != g_wide_shift
     || nv2a_gl_last.wide_across != g_wide_across
     || nv2a_gl_last.wide_off != g_wide_off
     || memcmp(nv2a_gl_last.hud_size, g_hud_size, sizeof g_hud_size)
     || nv2a_gl_last.fbo_w != g_fbo_w || nv2a_gl_last.fbo_h != g_fbo_h) {
        /* The viewport, whenever it or the surface it is on changes: vpSurface
         * and vpRect hold the surface's size, and a title can draw to a
         * surface of another size without writing the viewport again.
         *
         * The depth buffer was measured holding the entire scene inside one
         * millionth of its range, which makes depth testing a coin toss and is
         * exactly what an object hanging in mid-air in front of the building
         * it should be behind looks like. The epilogue turns screen-space z
         * into NDC with these two numbers, so they are the first thing to
         * look at. */
        static int shown;
        if (shown < 6) {
            shown++;
            recomp_log("  [GL] viewport scale (%.1f %.1f %.1f %.1f) "
                    "offset (%.1f %.1f %.1f %.1f)  xf_mode=%u\n",
                    S.u.vp_scale[0], S.u.vp_scale[1], S.u.vp_scale[2], S.u.vp_scale[3],
                    S.u.vp_off[0], S.u.vp_off[1], S.u.vp_off[2], S.u.vp_off[3],
                    S.xf_mode);
        }
        G->uniform_f(NV2A_U_VPSCALE, vp_scale_eff, 1);
        G->uniform_f(NV2A_U_VPOFF, S.u.vp_off, 1);
        nv2a_gl_uni2f(NV2A_U_VPSURFACE, (float)g_fbo_w, (float)g_fbo_h);
        {   /* Where the viewport is on the surface, for a vertex program's
             * screen-space oPos (nv2a_vsh_vprect). Unscaled by the widescreen
             * squeeze, which acts inside the viewport through vpScale. */
            float r[4];
            nv2a_vsh_vprect(S.u.vp_off, S.u.vp_scale,
                            (float)g_fbo_w, (float)g_fbo_h, r);
            G->uniform_f(NV2A_U_VPRECT, r, 1);
        }
        nv2a_gl_uni1f(NV2A_U_WIDESHIFT, g_wide_shift);
        nv2a_gl_uni1f(NV2A_U_WIDEACROSS, g_wide_across);
        nv2a_gl_uni1f(NV2A_U_WIDEOFF, g_wide_off);
        G->uniform_f(NV2A_U_HUDSIZE, g_hud_size, 1);
        memcpy(nv2a_gl_last.vp_scale, vp_scale_eff, sizeof vp_scale_eff);
        memcpy(nv2a_gl_last.vp_off, S.u.vp_off, sizeof S.u.vp_off);
        nv2a_gl_last.wide_shift = g_wide_shift;
        nv2a_gl_last.wide_across = g_wide_across;
        nv2a_gl_last.wide_off = g_wide_off;
        memcpy(nv2a_gl_last.hud_size, g_hud_size, sizeof g_hud_size);
        nv2a_gl_last.fbo_w = g_fbo_w; nv2a_gl_last.fbo_h = g_fbo_h;
    }
}

/* Bind every stage the combiner shader samples.
 *
 * Coordinates are normalised for a swizzled or compressed texture and in
 * texels for a linear one, so the scale that turns them into GL's [0,1]
 * belongs to the texture and not to the draw. Sampling a surface the
 * title rendered into a moment ago is render-to-texture, and the live
 * framebuffer is the answer rather than the bytes at that address. */
static void draw_textures(const Nv2aDraw *d)
{
    const int slot = d->slot, over = d->over;
    {
        int st, srcslot[4] = { -1, -1, -1, -1 };
        for (st = 0; st < 4; st++) {
            uint32_t tex = 0;
            float sx = 1.0f, sy = 1.0f;
            int flip;
            Nv2aSampler bsmp;                   /* how the draw samples a texture */
            const Nv2aSampler *bound = NULL;    /* ... NULL for a surface's own */

            int sslot = -1;

            if (S.psh.tex_bound[st]) {
                tex = surface_texture_for(&S.tex[st], &sx, &sy, &sslot);
                if (tex && sslot >= 0 && up_log() > 0)
                    up_seen(nv2a_gl_surf[sslot].offset, nv2a_gl_surf[sslot].w, nv2a_gl_surf[sslot].h, 1, 0);
                if (!tex) {
                    sx = sy = 1.0f;
                    g_upload_bias_bg = (S.psh.tex_signed[st] & 0x10) != 0;
                    tex = upload_texture(&S.tex[st]);
                    g_upload_bias_bg = 0;
                    if (tex) {
                        up_note(g_tex_slot, draw_screen_space(slot), over,
                                S.psh.tex_mode[st], S.psh.tex_alpha_only[st],
                                (nv2a_gl_pcache[slot].tex_made >> st) & 1);
                        /* A graffiti copy made for this draw (upg_capture). */
                        if (g_tex_slot >= 0 && nv2a_gl_tcache[g_tex_slot].tex)
                            tex = nv2a_gl_tcache[g_tex_slot].tex;
                        /* Sampled as the draw asks, over a copy's levels
                         * where the entry holds one. */
                        bsmp = g_tex_smp;
                        bsmp.above = g_tex_slot >= 0 ? nv2a_gl_tcache[g_tex_slot].above : 0;
                        bound = &bsmp;
                        up_other_way(g_tex_slot);
                        if (g_tex_slot >= 0 && up_log() > 0
                         && (nv2a_gl_tcache[g_tex_slot].w > NV2A_UP_SIDE_MAX
                          || nv2a_gl_tcache[g_tex_slot].h > NV2A_UP_SIDE_MAX))
                            up_seen(nv2a_gl_tcache[g_tex_slot].offset, nv2a_gl_tcache[g_tex_slot].w,
                                    nv2a_gl_tcache[g_tex_slot].h, 0, nv2a_gl_tcache[g_tex_slot].upg);
                    }
                    if (tex && !fmt_is_swz(S.tex[st].color)
                            && !fmt_is_dxt(S.tex[st].color)) {
                        sx = 1.0f / (float)S.tex[st].width;
                        sy = 1.0f / (float)S.tex[st].height;
                    }
                }
            }
            G->texture(st, tex, bound);
            /* A surface sampled as a format with no alpha bits reads alpha 1
             * on the console, as decode_texel gives it from memory. Our
             * targets are RGBA8 and keep the alpha every draw wrote, which
             * the console's R5G6B5 surface has no bits for. The boost dash
             * samples its 512x512 copy as R5G6B5 and lays it over the frame
             * by that alpha, so the stray alpha let the frame under it show
             * through in hard-edged patches. */
            if (sslot >= 0 && tex && G->texture_opaque)
                G->texture_opaque(st, fmt_opaque(S.tex[st].color));
            /* A surface this backend rendered holds its picture the GL way
             * up: the vertex stage sends screen y = 0 to NDC +1, so the top
             * row of the picture is the LAST row of the framebuffer. A
             * texture decoded from guest memory is the other way up (row 0
             * is the top), and the coordinates are the title's, so sampling
             * a surface has to turn t around: t' = 1 - t (see rt_bottom_up).
             *
             * Without it every render-to-texture pass turned the picture
             * over. JSRF's normal frame passes through exactly one (the
             * off-screen frame copied into the display buffer), which the
             * window and the BMP writer had been compensating for by showing
             * framebuffers upside down. The boost dash adds a second pass --
             * the world rendered to a 512x512 and a 128x128 target and
             * copied into the frame -- so during a boost the world was drawn
             * upside down under a HUD that was the right way up. */
            if (nv2a_gl_uses(slot, (NV2A_U_TEX0 + st)))
                G->uniform_i((NV2A_U_TEX0 + st), st);
            flip = (sslot >= 0 && G->rt_bottom_up);
            if (nv2a_gl_uses(slot, (NV2A_U_TEXSCALE0 + st)))
                nv2a_gl_uni2f((NV2A_U_TEXSCALE0 + st), sx, flip ? -sy : sy);
            if (nv2a_gl_uses(slot, (NV2A_U_TEXOFF0 + st)))
                nv2a_gl_uni2f((NV2A_U_TEXOFF0 + st), 0.0f, flip ? 1.0f : 0.0f);
            if (nv2a_gl_uses(slot, (NV2A_U_BUMPMAT0 + st)))
                G->uniform_f((NV2A_U_BUMPMAT0 + st), S.tex[st].bump_mat, 1);
            if (nv2a_gl_uses(slot, (NV2A_U_BUMPSCALE0 + st)))
                nv2a_gl_uni1f((NV2A_U_BUMPSCALE0 + st), S.tex[st].bump_scale);
            if (nv2a_gl_uses(slot, (NV2A_U_BUMPOFF0 + st)))
                nv2a_gl_uni1f((NV2A_U_BUMPOFF0 + st), S.tex[st].bump_off);
            srcslot[st] = sslot;
        }
        nv2a_gl_last.tex0 = 0;    /* unit 0 is no longer what the cache remembers */
        PROF_STEP(STEP_TEX);

        draw_probes_textures(srcslot);
    }
}

/* The fog's colour, the combiner's constants, the W-buffer's polygon
 * offset and the alpha test, to the program. */
static void draw_pixel_uniforms(int slot)
{
    if (nv2a_gl_uses(slot, NV2A_U_FOGCOLOR))
        nv2a_gl_uni4f(NV2A_U_FOGCOLOR,
                    (S.fog_color & 0xFF) / 255.0f,          /* R: low byte */
                    ((S.fog_color >> 8) & 0xFF) / 255.0f,
                    ((S.fog_color >> 16) & 0xFF) / 255.0f,  /* B */
                    ((S.fog_color >> 24) & 0xFF) / 255.0f);
    psh_consts_send(slot);
    /* The W-buffer variant writes its own depth, which GL's polygon offset
     * never reaches, so that shader adds the offset itself (nv2a_psh.c): the
     * bias goes over in depth units, one step of a 24-bit buffer each. */
    if (nv2a_gl_uses(slot, NV2A_U_POLYOFF)) {
        float factor, units;
        poly_offset_gl(&factor, &units);
        nv2a_gl_uni2f(NV2A_U_POLYOFF, factor, units / (float)(1u << DEPTH_BITS));
    }
    {
        /* RECOMP_GL_NOALPHATEST=1 passes every fragment.
         *
         * The props are drawn and the surface they stand on is not, and the
         * surface is static world geometry that the world-only render shows
         * arriving correctly elsewhere. So the deck is probably being
         * submitted and then thrown away per-fragment, and alpha test is the
         * only thing in this pipeline that throws away a fragment of an
         * otherwise perfect triangle. A road texture whose alpha decodes to
         * zero would vanish completely while every bollard and bus standing
         * on it stayed exactly where it is -- which is the picture. */
        const int noalpha = sw_given(SW_RECOMP_GL_NOALPHATEST);
        int af;
        af = (S.alpha_test && !noalpha) ? (S.alpha_func - 0x0200 + 1) : 0;
        if (af != nv2a_gl_last.alpha_func || S.alpha_ref != nv2a_gl_last.alpha_ref) {
            G->uniform_i(NV2A_U_ALPHAFUNC, af);
            nv2a_gl_uni1f(NV2A_U_ALPHAREF, S.alpha_ref);
            nv2a_gl_last.alpha_func = af; nv2a_gl_last.alpha_ref = S.alpha_ref;
        }
    }
}

    /* The window clip. A rectangle that covers the surface is the same as
     * none and costs a state change per draw to say so, which is why the
     * test is here and not in a backend. */
static void draw_clip(Nv2aRenderState *rs)
{
    { /* In the title's pixels, the far edges exclusive. */
      uint32_t cx0 = 0, cy0 = 0, cx1 = g_fbo_w, cy1 = g_fbo_h;
      int clip = 0;
      if (S.wclip_valid && S.wclip_type == 0) {
          uint32_t x0 =  S.wclip_h[0]        & 0xFFFu;
          uint32_t x1 = (S.wclip_h[0] >> 16) & 0xFFFu;
          uint32_t y0 =  S.wclip_v[0]        & 0xFFFu;
          uint32_t y1 = (S.wclip_v[0] >> 16) & 0xFFFu;
          if (x1 > x0 && y1 > y0
           && (x0 > 0 || y0 > 0 || x1 + 1 < g_fbo_w || y1 + 1 < g_fbo_h)) {
              /* Inclusive corners: the far edges one further. */
              cx0 = x0; cy0 = y0; cx1 = x1 + 1; cy1 = y1 + 1;
              clip = 1;
              S.wclip_applied++;
          }
      }
      /* Widescreen: what moved toward the centre takes its rectangle
       * with it, and an overlay stays inside the 4:3 screen it was
       * drawn for -- the title parks some just past its edges, out of
       * sight on the console and in plain view once squeezed. */
      if (g_wide_hud != NV2A_WIDE_HUD_NONE) {
          /* A HUD piece's: squeezed, then moved with it to its edge,
           * where the screen's edge does what the 4:3 edge did. Its
           * first draw is logged, once a piece. */
          static unsigned char told[256];
          uint32_t was0 = cx0, was1 = cx1;
          nv2a_wide_hud_clip_x(g_fbo_w, g_wide_s, g_wide_hud, &cx0, &cx1);
          clip = 1;
          if (!told[g_hud_piece & 0xFFu]) {
              told[g_hud_piece & 0xFFu] = 1;
              recomp_log("[WIDE] HUD piece %u: drawn at the %s edge, %s, moved %.1f "
                      "title pixels; clip x %u..%u -> %u..%u\n", g_hud_piece,
                      g_wide_hud < 0 ? "left" : "right",
                      !g_wide_squeeze ? "3D" : (g_hud_flags & NV2A_WIDE_HUD_OWN_VIEW)
                          ? "2D squeezed in its own viewport" : "2D squeezed",
                      (double)fabsf(g_wide_shift), was0, was1, cx0, cx1);
          }
      } else if ((g_wide_squeeze || g_wide_shift != 0.0f) && !g_wide_whole
                 && g_wide_half == NV2A_WIDE_HUD_NONE) {
          nv2a_wide_clip_x(g_fbo_w, g_wide_s, &cx0, &cx1);
          clip = 1;
      }
      /* A HUD piece at HUD scale's size (do_draw, hudSize): its clip
       * sized with it, about the same point, so a strip that cuts off
       * what moves past its edges still does. */
      if (g_hud_size[0] != 0.0f) {
          nv2a_hud_clip(g_fbo_w, g_fbo_h, 1.0f + g_hud_size[0], g_hud_size[1],
                        g_hud_size[2], &cx0, &cy0, &cx1, &cy1);
          clip = 1;
      }
      /* A menu's 3D map, its yellow lines with it: from the grey bar's
       * top down, in the light grid, not over the dark grid above it. */
      if (g_wide_map) {
          if (cy0 < NV2A_WIDE_LINES_TOP) cy0 = NV2A_WIDE_LINES_TOP;
          if (cy1 < cy0) cy1 = cy0;
          clip = 1;
      }
      /* A copy of a menu's backdrop, moved out: its half of the screen,
       * to the screen's edge. A part's grid is drawn as both copies, the
       * right one after (wide_slab_right), with the right half's clip. */
      if (g_wide_half != NV2A_WIDE_HUD_NONE) {
          if (g_wide_slab) {
              uint32_t rx0 = cx0, rx1 = cx1;
              nv2a_wide_half_clip_x(g_fbo_w, g_wide_s, NV2A_WIDE_HUD_RIGHT_HALF, &rx0, &rx1);
              g_wide_slab_clip[0] = raster_x(rx0); g_wide_slab_clip[1] = raster_y(cy0);
              g_wide_slab_clip[2] = raster_x(rx1); g_wide_slab_clip[3] = raster_y(cy1);
          }
          nv2a_wide_half_clip_x(g_fbo_w, g_wide_s, g_wide_half, &cx0, &cx1);
          clip = 1;
      }
      if (clip) {
          /* The device takes raster pixels. */
          rs->scissor_enable = 1;
          rs->scissor[0] = raster_x(cx0); rs->scissor[1] = raster_y(cy0);
          rs->scissor[2] = raster_x(cx1); rs->scissor[3] = raster_y(cy1);
      }
      /* The side fill drawn draw by draw: the draw itself in the middle,
       * from source column to source column, inside its own clip, which
       * its copies on the sides keep (wide_fill_copies). */
      if (g_wide_copy) {
          uint32_t mx0, mx1, src;
          float k, off;
          if (clip) memcpy(g_wide_copy_clip, rs->scissor, sizeof g_wide_copy_clip);
          else {
              g_wide_copy_clip[0] = 0; g_wide_copy_clip[1] = 0;
              g_wide_copy_clip[2] = g_fbo_pw; g_wide_copy_clip[3] = g_fbo_ph;
          }
          if (nv2a_wide_fill_copy(g_fbo_pw, nv2a_wide_squeeze_of(nv2a_gl_surf[g_cur_surf].shape),
                                  NV2A_WIDE_HUD_NONE, &mx0, &mx1, &src, &k, &off)) {
              if (mx0 < g_wide_copy_clip[0]) mx0 = g_wide_copy_clip[0];
              if (mx1 > g_wide_copy_clip[2]) mx1 = g_wide_copy_clip[2];
              if (mx1 < mx0) mx1 = mx0;
              rs->scissor_enable = 1;
              rs->scissor[0] = mx0; rs->scissor[1] = g_wide_copy_clip[1];
              rs->scissor[2] = mx1; rs->scissor[3] = g_wide_copy_clip[3];
          } else {
              g_wide_copy = 0;
          }
      } }
}

/* Everything about this draw that is neither a shader nor a uniform,
 * handed over in the console's own terms. What OpenGL does with it is in
 * nv2a_gfx_gl.c. */
static void draw_state(const Nv2aDraw *d)
{
    const int slot = d->slot;
    const uint32_t out_n = d->out_n;
    {
        Nv2aRenderState rs;
        memset(&rs, 0, sizeof rs);
        rs.depth_test  = S.depth_test;
        rs.depth_write = S.depth_mask;
        rs.depth_func  = S.depth_func;

        draw_depth_views(&rs, slot, out_n);
        rs.blend_enable = S.blend_enable;
        rs.blend_src    = S.blend_src;
        rs.blend_dst    = S.blend_dst;
        rs.alpha_test   = S.alpha_test;
        rs.cull_enable  = S.cull_enable;
        rs.color_mask   = S.color_mask;
        rs.zclamp       = S.zminmax;
        rs.w_buffer     = S.psh.w_buffer;
        rs.cull_face    = S.cull_face;
        rs.front_face   = S.front_face;
        /* Stencil. */
        rs.stencil_test  = S.stencil_en ? 1 : 0;
        rs.stencil_func  = S.stencil_func;
        rs.stencil_ref   = S.stencil_ref;
        rs.stencil_rmask = S.stencil_fmask;
        rs.stencil_wmask = S.stencil_wmask;
        rs.stencil_op[0] = S.stencil_op[0];
        rs.stencil_op[1] = S.stencil_op[1];
        rs.stencil_op[2] = S.stencil_op[2];
        rs.poly_offset = S.poly_fill_en ? 1 : 0;
        poly_offset_gl(&rs.poly_factor, &rs.poly_units);
        draw_clip(&rs);
        g_draw_rs = rs;
        G->state(&rs);
    }
}

/* The draw counted, by kind, and on its surface. */
static void draw_counts(int inl)
{
    if (inl) S.draws_inline++; else S.draws_array++;
    S.draws_xf[S.xf_mode & 3]++;
    if (S.ff_skin_mode && S.xf_mode == NV2A_XF_MODE_FIXED)
        S.draws_skinned++;
    if (S.depth_test) S.draws_depth_on++;
    if (g_cur_surf >= 0) {
        if (S.depth_test || S.stencil_en) nv2a_gl_surf[g_cur_surf].dtest++;
        else nv2a_gl_surf[g_cur_surf].dother++;
    }
}

/* The draw, drawn: through the see-through fix, and widescreen's copies. */
static void draw_issue(const Nv2aDraw *d)
{
    const uint32_t out_n = d->out_n, vc_vb = d->vc_vb;
    const int mode = d->mode, slot = d->slot, inl = d->inl, vc_i32 = d->vc_i32, vc_seq = d->vc_seq;
    if (!g_surf_lost) {
        /* The see-through fix (nv2a_seethru.h): a see-through draw that
         * writes depth is split by its pixels' alpha (nv2a_psh.h), with the
         * alpha test the title asked for kept: its opaque pixels first, in
         * place, as the title draws them; then its see-through ones, with no
         * depth writes, held back to the end of the pass. A draw after it
         * that writes no depth is held back whole. An outline after split
         * pieces is drawn only where the fix hasn't marked their see-through
         * pixels, and the mark is cleared after it. A skinned mesh no outline
         * follows, over such pieces, is drawn twice: where they aren't marked,
         * as the title draws it; where they are, with no depth writes. The
         * widescreen copies take each half's state from g_draw_rs, and its
         * uniforms as set. */
        Nv2aRenderState keep = g_draw_rs;
        Nv2aSeeDraw see;
        int how, held = 0;
        see.surf = S.color_offset;
        see.frame = S.frames;
        see.draw = S.draws;
        see.pos = inl ? 0 : S.attr[0].offset;
        see.verts = out_n;
        see.slot = slot;
        see.textured = (uint8_t)(S.tex[0].enabled != 0);
        see.skinned = (uint8_t)(slot >= 0 && nv2a_gl_pcache[slot].uses_a0 && S.xf_mode != NV2A_XF_MODE_FIXED);
        see.alpha_uniforms = (uint8_t)nv2a_gl_uses(slot, NV2A_U_ALPHAFUNC);
        how = nv2a_seethru_draw(&g_draw_rs, &see);
        PROF_T0();
        if (how == NV2A_SEE_SPLIT || how == NV2A_SEE_TWICE) S.see_second++;
        if (how == NV2A_SEE_SPLIT) {
            G->uniform_i(NV2A_U_ALPHAFUNC, nv2a_gl_last.alpha_func | NV2A_PSH_ALPHA_OPAQUE);
            if (vc_vb && !vc_seq) G->draw_indexed(mode, out_n, vc_i32);
            else                  G->draw(mode, out_n);
            if (g_wide_copy) wide_fill_copies(mode, out_n, vc_vb && !vc_seq, vc_i32);
            if (g_wide_slab) wide_slab_right(mode, out_n, vc_vb && !vc_seq, vc_i32);
            g_draw_rs.depth_write = 0;
            G->state(&g_draw_rs);
            G->uniform_i(NV2A_U_ALPHAFUNC, nv2a_gl_last.alpha_func | NV2A_PSH_ALPHA_SEE);
        }
        if (how == NV2A_SEE_MASK) {
            nv2a_seethru_mask(&g_draw_rs);
            G->state(&g_draw_rs);
        }
        if (how == NV2A_SEE_TWICE) {
            nv2a_seethru_twice(&g_draw_rs, 0);
            G->state(&g_draw_rs);
            if (vc_vb && !vc_seq) G->draw_indexed(mode, out_n, vc_i32);
            else                  G->draw(mode, out_n);
            if (g_wide_copy) wide_fill_copies(mode, out_n, vc_vb && !vc_seq, vc_i32);
            if (g_wide_slab) wide_slab_right(mode, out_n, vc_vb && !vc_seq, vc_i32);
            g_draw_rs = keep;
            nv2a_seethru_twice(&g_draw_rs, 1);
            G->state(&g_draw_rs);
        }
        if (how == NV2A_SEE_SPLIT || how == NV2A_SEE_HOLD) held = nv2a_seethru_hold_begin();
        if (vc_vb && !vc_seq) G->draw_indexed(mode, out_n, vc_i32);
        else                  G->draw(mode, out_n);
        if (g_wide_copy) wide_fill_copies(mode, out_n, vc_vb && !vc_seq, vc_i32);
        if (g_wide_slab) wide_slab_right(mode, out_n, vc_vb && !vc_seq, vc_i32);
        if (held) nv2a_seethru_hold_end();
        if (how == NV2A_SEE_MASK) nv2a_seethru_mask_end();
        if (how == NV2A_SEE_SPLIT || how == NV2A_SEE_MASK || how == NV2A_SEE_TWICE) {
            if (how == NV2A_SEE_SPLIT) G->uniform_i(NV2A_U_ALPHAFUNC, nv2a_gl_last.alpha_func);
            g_draw_rs = keep;
            G->state(&g_draw_rs);
        }
        PROF_ADD(draw);
    }
}

static void do_draw_body(void)
{
    Nv2aDraw d = { 0 };
    float framed;

    d.inl = (S.inline_count != 0);
    d.stride_floats = NUM_ATTRS * 4;
    if (!nv2a_gl_ready || !S.prim) return;
    surface_sync();

    d.mode = nv2a_prim(S.prim, &d.fan_expand);
    if (d.mode == NV2A_PRIM_POINTS) points_note(d.inl);
    /* Points included: this tested a GLenum against zero, and GL_POINTS is
     * zero, so point lists have never been drawn. Kept that way here so the
     * two backends agree; drawing them is a change to make on purpose. */
    if (!d.mode || d.mode == NV2A_PRIM_POINTS) return;

    if (!draw_indices(&d)) return;
    draw_sticky(&d);
    draw_probes_fetched(&d);
    if (draw_hud_hidden()) return;

    if (!S.attr[0].size) { S.skipped_no_pos++; return; }
    if (draw_left_out(d.n)) return;

    d.slot = program_for_current();
    if (d.slot < 0) return;
    if (draw_left_out_slot(d.slot)) return;

    d.out_n = draw_out_count(d.n, d.fan_expand);
    if (!d.out_n) return;
    draw_layout(&d);
    draw_probes_layout(&d);

    /* An open line of text's letters (g_prompt_line): their depth, for its
     * pictures. Its draws are its pieces' alone, the font's, by a vertex
     * program (the screen-space pass-through: draw_screen_space). */
    if (g_prompt_line.open && d.n && S.xf_mode != NV2A_XF_MODE_FIXED)
        prompts_line_depth(d.live, d.nlive, d.attr_at, d.slot);

    PROF_STEP(STEP_SETUP);
    if (!draw_gather(&d)) return;
    draw_probes_gathered(&d);

    draw_wide_squeeze(&d);
    framed = draw_wide_framed(d.slot);
    draw_wide_hud(&d, framed);
    draw_hud_size(&d);
    draw_wide_copy();

    draw_vertices(&d);
    PROF_STEP(STEP_VERTS);

    draw_program(d.slot);
    draw_viewport_default();
    draw_probes_viewport();
    draw_pos_fog_uniforms(d.slot);
    draw_tint(d.vbuf, d.out_n, d.slot, d.stride_floats, d.attr_at);
    draw_ff_uniforms(d.slot);
    draw_consts(d.slot);
    draw_viewport_uniforms();

    PROF_STEP(STEP_UNIF);
    d.over = up_over_draw();
    draw_textures(&d);
    draw_pixel_uniforms(d.slot);
    draw_state(&d);
    PROF_STEP(STEP_STATE);

    draw_counts(d.inl);
    if (!draw_probes_before(&d)) {
        PROF_STEP(STEP_PROBES);
        draw_issue(&d);
    }
    PROF_STEP(STEP_DRAW);
    draw_probes_drawn(&d);
    nv2a_prof.n_draws++;
    S.since_present++;
    /* The draw's GL errors: once a frame, in nv2a_present (see
     * gl_error_check). */
    if (gl_errors_per_draw()) gl_error_check(1, d.out_n);
    draw_probes_counted(&d);
    S.draws++;
    draw_probes_numbered(&d);
    /* The title alternates viewports within a frame: a half-pixel offset for
     * its screen-space passes, a centred one for the scene. Counting the
     * centred ones is the cheapest "are we in 3D yet" signal there is, and it
     * is what the frame dumper triggers on -- guessing a flip number for a
     * phase that arrives minutes in wastes a whole run per guess. */
    if (S.u.vp_off[0] > 100.0f) S.draws_3d++;
    S.tris += d.out_n / 3;
    draw_probes_last(&d);
    /* Which pipeline is drawing the picture.
     *
     * Displacing the programmable geometry made the city two and a half times
     * brighter, which only makes sense if the programmable path is drawing
     * more of the scene than the traffic and the interface. Counting settles
     * it: "the characters are programmable and the scenery is fixed-function"
     * is an assumption, and this is the first line that checks it. */
    if (S.xf_mode == NV2A_XF_MODE_FIXED) { S.tris_ff += d.out_n / 3;
                                           if (S.ff_lighting) S.tris_ff_lit += d.out_n / 3; }
    else                                 S.tris_pm += d.out_n / 3;
}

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
     * title's own, times the internal resolution (raster_x, raster_y).
     *
     * The rectangle's far corner is INCLUSIVE, as the console has it (xemu
     * clears xmax - xmin + 1 pixels): this title clears 0..639 x 0..479.
     * Taken as exclusive, the last column and the last row were never
     * cleared and kept whatever the target was made with -- the "1-pixel
     * dark line along the right edge" (and the bottom one, less seen). */
    if (S.clear_x1 > S.clear_x0 && S.clear_y1 > S.clear_y0) {
        rect[0] = raster_x(S.clear_x0);     rect[1] = raster_y(S.clear_y0);
        rect[2] = raster_x(S.clear_x1 + 1); rect[3] = raster_y(S.clear_y1 + 1);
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
