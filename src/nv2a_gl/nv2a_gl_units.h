/* What nv2a_gl.c and the units split from it share: the settings file, the
 * window, the presenter, the frame pacing, the surfaces, the programs, the
 * textures' decode and cache, the vertex cache, the profile, the immediate-
 * mode vertices, the widescreen frame, the button prompts' drawing and the
 * diagnostics. Moved as it was. */

#ifndef NV2A_GL_UNITS_H
#define NV2A_GL_UNITS_H

#include "nv2a_gl.h"
#include "platform/switches.h"
#include "nv2a_vsh.h"
#include "nv2a_psh.h"
#include "nv2a_backend.h"
#include "nv2a_shader_cache.h"
#include "nv2a_display_clock.h"
#include "nv2a_scale.h"
#include "nv2a_fit.h"
#include "nv2a_wide.h"
#include "nv2a_hud_scale.h"
#include "nv2a_seethru.h"
#include "nv2a_upscale.h"
#include "nv2a_hash.h"
#include "nv2a_psh_consts.h"
#include "nv2a_latency.h"
#include "nv2a_prompts.h"
#include "platform/host_info.h"

/*
 * Two ways to get a 3.3 core context.
 *
 * EGL with a surfaceless display is what a headless Linux box wants: no
 * window server, no window, just a context to render into an FBO. The
 * renderer's tests use it.
 *
 * SDL2 gives a window and a context, on Linux and on Windows (which has no
 * EGL): it is what the game's builds use.
 */
#define GL_GLEXT_PROTOTYPES 1
#if defined(NV2A_GL_USE_SDL)
#  include <SDL2/SDL.h>
#  include <sys/stat.h>
#  include "input_prompts.h"     /* the button prompts' style and icons, src/input */
#  include "input_remap.h"
#  if defined(XBOXRECOMP_MENU)
#    include "menu_sdl.h"        /* the in-game menu (F1), src/menu */
#    include "menu.h"
#  endif
#  if defined(_WIN32)
     /* opengl32.dll stops at OpenGL 1.1: everything after it is fetched from
      * the driver at run time, which libepoxy does behind the usual names. */
#    include <epoxy/gl.h>
#    include <direct.h>
#  else
#    include <GL/gl.h>
#    include <GL/glext.h>
#  endif
#else
#  include <EGL/egl.h>
#  include <EGL/eglext.h>
#  include <GL/gl.h>
#  include <GL/glext.h>
#endif

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <stddef.h>

#include "d3d8_swizzle.h"          /* swizzle + DXT helpers, header-only */
#include "platform/recomp_log.h"

#if defined(_WIN32)
/* Windows' mkdir takes no mode. */
#  define mkdir(path, mode) _mkdir(path)
#endif

double mono_now(void);

#ifndef XBOX_CONTIG_BASE
#define XBOX_CONTIG_BASE 0x80000000u
#endif

#define XBOX_CONTIG_SIZE 0x04000000u

#define NV2A_XF_MODE_FIXED          0u      /* hardware T&L; 2 = program */

#define M_SET_VERTEX3F              0x1500   /* the first per-vertex method */
#define M_SET_VERTEX_DATA2F_M       0x1880   /* +i*8,  constant attribute */

#define M_SET_VERTEX_ARRAY_OFFSET   0x1720   /* +i*4, 16 attributes */

#define M_SET_TEXTURE_OFFSET        0x1B00   /* +stage*0x40 */

/* A batch's indices, and its inline vertex data in words.
 *
 * Both were 16384, and what came after was dropped without a word: the
 * hardware has no such limit, so a batch of more than 16384 indices -- 5461
 * triangles -- lost its tail, and an inline batch more than 16384 words --
 * 2048 vertices of eight words -- lost the vertices after that. Room for a
 * million of either now; batch_size_note says how often a batch went past
 * the old limits (and, should one ever reach these, that it was cut).
 * A build can set others with -D, as tests/index_runs does to build the
 * renderer at the old limits too; the engine takes these. */
#ifndef MAX_INDICES
#define MAX_INDICES   (1u << 20)
#endif
#ifndef MAX_INLINE
#define MAX_INLINE    (1u << 22)
#endif
#define NUM_ATTRS     16
#define NUM_STAGES    4

typedef struct {
    uint32_t offset, type, size, stride;
    uint32_t raw;       /* the format word exactly as the title wrote it */
    uint8_t  seen;      /* whether it ever wrote one at all */
} Attr;

typedef struct {
    uint32_t offset, format, addr, control0, control1, filter, image_rect;
    uint32_t width, height, pitch, color, levels;
    int      enabled;
    /* NV097_SET_TEXTURE_SET_BUMP_ENV_MAT/_SCALE/_OFFSET, in this stage's own
     * block: the 2x2 matrix a BUMPENVMAP stage applies to the (du, dv) it
     * reads from its source stage, and the luminance scale and offset. */
    float    bump_mat[4], bump_scale, bump_off;
} TexStage;

struct Nv2aRegs {
    /* surface */
    uint32_t clip_x, clip_y, clip_w, clip_h;
    uint32_t surf_pitch, color_offset, zeta_offset, surf_format;
    uint32_t clear_color, clear_zstencil;
    uint32_t clear_x0, clear_x1, clear_y0, clear_y1;

    /* viewport, as the title programmed it */
    float vp_off[4], vp_scale[4];

    /* vertex program */
    uint32_t prog[NV2A_VSH_MAX_INSNS * 4];
    uint32_t prog_load, prog_start, prog_sub;
    uint32_t xf_mode;        /* SET_TRANSFORM_EXECUTION_MODE, low 2 bits */
    uint32_t ff_texmat_enable;   /* bit per stage */
    /* NV097_SET_TEXGEN_S..Q (0x03C0, 0x10 a stage, 4 a component): the
     * OpenGL enum the title wrote, 0 for none; and the planes the two linear
     * modes would dot with (NV097_SET_TEXGEN_PLANE_S..Q, 0x0840, 0x40 a
     * stage, 0x10 a component), kept for the log. */
    uint32_t texgen[4][4];
    float    texgen_plane[16][4];
    /* Points (NV097_SET_POINT_PARAMS_ENABLE, _SMOOTH_ENABLE, _SIZE,
     * _PARAMS), kept for the log: point lists are not drawn. */
    uint32_t point_params_enable, point_smooth_enable, point_size;
    float    point_params[8];
    uint32_t ff_skin_mode;       /* NV097_SET_SKIN_MODE */
    uint32_t draws_skinned;      /* draws made with it non-zero */
    int      ff_lighting;
    int      prog_dirty;
    float    consts[NV2A_VSH_NUM_CONSTS][4];
    uint32_t const_load, const_sub;
    int      consts_dirty;
    int      consts_since_geom;   /* constants written since the last
                                   * vertex went into this batch */
    int      arrays_since_geom;   /* ... and likewise the vertex arrays */
    uint32_t midbatch_splits;
    uint32_t midbatch_array_splits;

    /* geometry */
    Attr     attr[NUM_ATTRS];
    /* The value an attribute takes when the batch supplies no array for it.
     * The NV2A keeps a latched value per attribute and every vertex reads it;
     * a backend that substitutes zero instead turns every untextured surface
     * black, because the diffuse colour a program passes through is exactly
     * the attribute a batch is most likely to omit. */
    float    const_attr[NUM_ATTRS][4];
    /* What the title last set explicitly (SET_VERTEX_DATA*), for
     * RECOMP_GL_STICKYLOG to compare the inherited values against. */
    float    const_set[NUM_ATTRS][4];
    int      const_attr_init;
    uint32_t prim;
    uint32_t idx[MAX_INDICES];
    uint32_t idx_count;
    uint32_t inline_buf[MAX_INLINE];
    uint32_t inline_count;
    uint32_t draw_first, draw_count;

    /* the pixel pipeline, as raw register words */
    Nv2aPshState psh;
    uint32_t fog_color;
    uint32_t fog_mode, fog_gen_mode, fog_enable;
    uint32_t shader_stage_prog, shader_clip_mode, shader_other_input;
    float    fog_params[3];
    float    fog_plane[4];       /* NV097_SET_FOG_PLANE: the fixed-function
                                  * transform's planar fog distance */
    uint32_t control0;           /* NV097_SET_CONTROL0 */
    uint32_t zminmax;            /* NV097_SET_ZMIN_MAX_CONTROL */

    /* textures and fixed state */
    TexStage tex[NUM_STAGES];
    int      depth_test, depth_mask, depth_func;
    uint32_t color_mask;         /* NV097_SET_COLOR_MASK, 0x01010101 = all */
    /* Stencil (0x032C, 0x0360..0x0378). Recorded; see stencil_apply. */
    uint32_t stencil_en, stencil_wmask, stencil_func, stencil_ref,
             stencil_fmask, stencil_op[3];
    /* Polygon offset (M_SET_POLY_OFFSET_FILL_ENABLE and the two after it):
     * the fill enable, and the slope factor and bias as the title wrote them. */
    uint32_t poly_fill_en;
    float    poly_factor, poly_bias;
    int      blend_enable, blend_src, blend_dst;
    int      cull_enable, cull_face, front_face;
    int      alpha_test, alpha_func;
    float    alpha_ref;

    /* stats */
    uint32_t draws, clears, flips, prog_switches, since_present;
    /* The triangles drawn, 64-bit, as are the three by pipeline below: at 32
     * they went back to 0 past 4.29 billion, a long run's day or so (known
     * bug 56), and every rate read from them with it. */
    uint64_t tris;
    /* Frames put in the window (sdl_show), the game's and the start-up
     * shader build's box alike: with flips, what the freeze watch reads
     * (nv2a_gl_progress). */
    uint32_t shows;
    /* Displayed frames, as distinct from finished passes: see M_FLIP_STALL. */
    uint32_t frames;
    /* The see-through fix's second draws: a draw split in two by its pixels'
     * alpha, or drawn twice, adds one (port/draw_distance.c's [DRAW] line). */
    uint64_t see_second;
    uint64_t tris_ff, tris_pm;   /* triangles by transform pipeline */
    uint64_t tris_ff_lit;        /* of the fixed-function ones, drawn with lighting on */
    /* The T&L unit's lighting state, as the title programs it (xemu vsh-ff.c
     * reads the same from its lighting context). Decoded so the fixed-
     * function shader can light the way the hardware does. */
    uint32_t light_enable_mask;      /* NV097_SET_LIGHT_ENABLE_MASK: 2 bits per light, 0 off 1 infinite 2 local 3 spot */
    uint32_t color_material;         /* NV097_SET_COLOR_MATERIAL */
    uint32_t light_control;          /* NV097_SET_LIGHT_CONTROL */
    uint32_t normalization;          /* NV097_SET_NORMALIZATION_ENABLE */
    uint32_t specular_enable;        /* NV097_SET_SPECULAR_ENABLE */
    float    scene_ambient[3];       /* NV097_SET_SCENE_AMBIENT_COLOR */
    float    material_emission[3];   /* NV097_SET_MATERIAL_EMISSION */
    float    material_alpha;         /* NV097_SET_MATERIAL_ALPHA */
    float    light_amb[8][3], light_dif[8][3], light_spc[8][3];
    float    light_range[8], light_half[8][3], light_dir[8][3];
    float    light_spot_falloff[8][3], light_spot_dir[8][4];
    float    light_pos[8][3], light_att[8][3];
    float    eye_position[4];        /* NV097_SET_EYE_POSITION */
    float    specular_params[6];     /* NV097_SET_SPECULAR_PARAMS */
    float    ff_mv[4][4], ff_imv[4][4]; /* model-view matrix 0 and its inverse, as sent */
    int      seen_flip_stall;
    /*
     * The fixed-function matrices, kept apart from the constant file.
     *
     * The hardware mirrors them into the low end of the vertex constant file,
     * and this used to do the same. That is only safe if a title's own vertex
     * programs never read from there -- and this one writes its constants from
     * c[0] upward, so every fixed-function draw was destroying the constants
     * the next programmable draw was about to read. The road's matrix ended up
     * transforming the characters, which is why they and the traffic hung in
     * mid-air while the city itself was correct.
     *
     * Faithful mirroring would need to know which slots the title's programs
     * read, which is not knowable in general. Separate storage is not what the
     * hardware does, but it is what the hardware's *effect* is for any title
     * that respects the D3D8 split -- and it cannot corrupt one that does not.
     */
    /*
     * Everything both shader stages read that is not a texture, kept in the
     * shape the backend interface passes rather than as scattered fields.
     *
     * Maintained as the methods arrive rather than gathered per draw: this
     * title issues eighteen thousand draws a second and the block is three
     * kilobytes, so building it at draw time would be fifty megabytes a second
     * of copying to no purpose.
     */
    Nv2aUniforms u;
    /*
     * NV097_SET_WINDOW_CLIP: up to eight rectangles the raster is confined to.
     *
     * The title sets these thirty-six thousand times a run and this backend
     * ignored them, which means any pass the console clips to a rectangle was
     * being sprayed across the whole frame here. Only the first rectangle is
     * honoured -- that is what a scissor can express -- and only when the
     * title is using the inclusive mode, which is the one that means "draw
     * inside this".
     */
    uint32_t wclip_h[8], wclip_v[8];
    uint32_t wclip_type;
    int      wclip_valid;
    uint32_t wclip_applied;
    int      ff_mats_dirty;
    uint32_t draws_3d;      /* draws made with a centred, full-screen viewport */
    uint32_t frame_tris;    /* triangles in the frame just finished */
    uint32_t skipped_no_prog, skipped_no_pos, shader_fails;
    float    vp_off_reg[4];       /* NV097_SET_VIEWPORT_OFFSET exactly as written:
                                   * the fixed-function shader adds it after its
                                   * divide, the way the hardware does, but less
                                   * the driver's nudge (nv2a_vsh_ff_vpoff) */
    uint32_t draws_inline, draws_array, draws_depth_on, surface_switches;
    uint32_t draws_xf[4];   /* draws by transform execution mode */
    int      surf_dirty;    /* offset or clip changed since the last bind */
};

/* ── where a frame's CPU time goes ────────────────────────────────────────
 *
 * RECOMP_GL_PROFILE=1 prints a breakdown once a second. Every guess about why
 * a backend is slow is worth less than one measurement, and the candidates
 * here -- per-draw constant uploads, per-draw vertex buffer orphaning, the
 * texture cache's content hash, the conversion of vertices from the console's
 * formats -- all look identical from the frame rate alone.
 *
 * CLOCK_MONOTONIC around GL calls measures what the driver does on this
 * thread, which is much of the cost: an OpenGL draw call is a substantial
 * piece of CPU work before it is anything else.
 */
/* Where a draw's time goes, step by step, in the order do_draw_body takes
 * them. Only every DRAW_STEP_EVERY-th draw reads the clock at each step's
 * end, so the others pay nothing for it and the per-draw figures stay
 * comparable with a profile that has no steps. A draw that returns early
 * leaves the rest of its time with the step it was in. */
enum { STEP_SETUP, STEP_VERTS, STEP_UNIF, STEP_TEX, STEP_STATE, STEP_PROBES,
       STEP_DRAW, STEP_AFTER, DRAW_STEPS };
#define DRAW_STEP_EVERY 16
/* The pushbuffer walk outside the draws, by kind of method (pb_kind): one
 * call of each kind in PB_KIND_EVERY timed. */
enum { PBK_INLINE, PBK_ATTR, PBK_INDEX, PBK_CONST, PBK_MATRIX, PBK_ARRAYS,
       PBK_BEGIN, PBK_PROG, PBK_TEX, PBK_SURFACE, PBK_FLIP, PBK_OTHER, PB_KINDS };
#define PB_KIND_EVERY 61

typedef struct {
    double tex, verts, vbo, unif, draw, state;
    double whole_draw;      /* all of do_draw, the above included */
    double step[DRAW_STEPS];            /* the timed draws, by step */
    unsigned n_step;                    /* ... and how many there were */
    double present, pace;   /* at the flip: showing the frame, waiting for its time */
    unsigned n_draws, n_const_upload, n_prog_switch, n_tex_upload, n_tex_lookup;
    unsigned long vbo_bytes, unif_vec4;
    unsigned tex_held;                  /* textures the cache holds, now */
    unsigned long long tex_held_bytes;  /* ... and their size, as handed over */
    unsigned n_tex_rewritten;           /* dropped by tcache_verify: rewritten in place */
    unsigned long long tex_verified;    /* source bytes tcache_verify compared */
    double pbk_t[PB_KINDS];             /* the methods, by kind, net of draws and presents */
    unsigned long pbk_words[PB_KINDS];  /* ... and how many of each */
    double pbk_clock;                   /* the clock reads timing them took */
} GlProfile;
void vc_report(const char *when);

#define PROF_ON() (g_prof_on < 0 \
        ? (g_prof_on = sw_given(SW_RECOMP_GL_PROFILE)) : g_prof_on)
#define PROF_T0() double _t0 = PROF_ON() ? prof_now() : 0.0
#define PROF_ADD(field) do { if (PROF_ON()) nv2a_prof.field += prof_now() - _t0; } while (0)

#define PROF_STEP(s) do { if (g_step_on) { double t_ = prof_now();      \
        nv2a_prof.step[s] += t_ - g_step_t; g_step_t = t_; g_step_cur = (s) + 1; } } while (0)

/* Widescreen, below: the window opens in its shape, and the frame's raster
 * follows it. */
int   nv2a_widescreen(void);
int   nv2a_wide_scene(void);
float nv2a_wide_aspect(void);

#if defined(NV2A_GL_USE_SDL)
int  nv2a_wide_shape(void);
void nv2a_set_wide_display(int w, int h);
#endif

/* One framebuffer per surface the title renders into.
 *
 * A single shared framebuffer is enough right up to the moment a title
 * double-buffers, and then it is silently wrong: the game draws a frame into
 * one surface, switches to the other, clears it, and the shared framebuffer
 * loses the frame that was about to be shown. Everything still runs, the draw
 * counters still climb, and the picture is black. Keying the framebuffer on
 * the surface's address costs a few megabytes and makes the two independent,
 * which is also what render-to-texture will need. */
/*
 * Sixteen, evicted least-recently-used. It was eight, evicting slot 0 --
 * and slot 0 is the first surface a title draws into, which for JSRF is the
 * off-screen frame everything is built in. The boost dash's blur uses three
 * more targets, the eager binding below added four phantom ones, the ninth
 * evicted slot 0 and the next bind of the real frame evicted it straight
 * back: every frame of the effect started from an empty picture.
 */
#define SURF_CACHE 16
struct Nv2aSurf {
    uint32_t offset, w, h;
    uint32_t pw, ph;      /* its raster's size, in the device's pixels */
    float    shape;       /* what it is shown at, width over height: 0 for pw:ph */
    uint32_t rt;          /* the device's render target */
    int      used;
    uint32_t last_use;    /* bind order, for eviction */
    uint32_t last_draw;   /* S.draws when last drawn or cleared into */
    uint32_t fmt;         /* SET_SURFACE_FORMAT when it was last bound */
    uint32_t serial;      /* allocation holding its memory when last bound */
    /* Draws into it since it was made: with the depth or stencil test on,
     * and with neither, for the report. A target that never takes one of
     * the first has no use for depth samples. */
    uint32_t dtest, dother;
};

#define SLOTCENSUS_MAX 4096

/*
 * Room for a level's shaders, and a lookup that does not walk the table.
 *
 * 128 slots was a menu's worth. This title's title-screen level alone uses
 * many hundreds of distinct (vertex program, combiner) pairs, so the table was
 * full within seconds and every miss evicted a slot chosen by hash -- often
 * one needed again a few draws later. The result is a backend that compiles
 * GLSL forever: a sampling profile taken in the level found 962 of 4,478
 * samples inside the driver's shader compiler, in the middle of the frame.
 *
 * With room for the level the compiles happen once. The lookup is open
 * addressing from the hash rather than a scan of every slot, because a scan of
 * 2048 entries per draw would cost more than the thrashing did.
 */
#define PROG_CACHE 2048
struct Nv2aProgSlot {
    uint32_t hash;      /* vertex program and combiner state together */
    int      used;
    uint32_t last_draw; /* for eviction, if a title ever does fill this */
    uint32_t prog;      /* the device's program; it knows where each uniform is */
    uint16_t inputs;
    uint8_t  tex_made;  /* bit n: the draw works oTn out, not the mesh's own (3D upscaling) */
    uint8_t  uses_a0;   /* indexes the constant file through the address register */
    uint8_t  a0_input;  /* the v register the index comes from, 0xFF if unknown */
    uint32_t csync;     /* constants stamped before this it already has; 0 none */
    char    *dis;       /* disassembly, kept only when a dump is armed */
};

/*
 * Hitches.
 *
 * A player who reports "micro-stuttering" is describing frames that took two
 * or three times the period, every now and then -- which the averages in the
 * pacing report (and RECOMP_GL_PROFILE's per-second shares) cannot show. So
 * the renderer notes, per frame, the work that comes in lumps: programs built
 * (a GLSL compile and link is milliseconds each, and a
 * new effect or object brings several at once), and textures decoded and
 * uploaded. A frame half again the period or longer is written to the log
 * with those, and with what is left over -- the game itself, its loading and
 * its sound, which the renderer does not see. The first two hundred are
 * written, then one in fifty.
 */
struct Nv2aHitchFrame {
    unsigned compiles, tex_new, tex_dxt;           /* tex_dxt: DXT as they are */
    double   compile_s, compile_worst, tex_s;
    double   idle_s;                            /* building ahead for the shader cache */
    double   pso_ms0;                           /* the backend's pipeline time at the frame's start */
    uint32_t draws0;
};                                         /* this frame */
struct Nv2aHitchTotals {
    unsigned long long hitches, logged, compiles;
    double   compile_s, compile_worst;
};                                         /* the whole run */
/* Textures made, for the report: the time spent decoding them and the time
 * spent handing them to the device, apart, and the longest any one took. A
 * lookup that finds one is not timed: it hashes 64 bytes, and it is never
 * what a hitch is made of. */
struct Nv2aTexMade { unsigned n; double decode_s, upload_s, worst;
                /* DXT ones: handed over as they are, and decoded (tex_dxt_direct) */
                unsigned dxt, dxt_dec; double dxt_s, dxt_dec_s; };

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

/* Last state actually pushed to GL.
 *
 * A title issues thousands of small batches a frame and changes almost
 * nothing between them, so the honest cost of a draw here is not the
 * triangles, it is the hundred redundant GL calls around them: sixteen
 * attribute pointers, three kilobytes of constants and half a dozen state
 * toggles, per draw, all identical to the last one. Remembering what was set
 * turns that into a handful of calls. */
struct Nv2aLastSet {
    int      prog_slot;
    uint32_t tex0;
    int      tex_enable;
    float    tex_sx, tex_sy;
    int      alpha_func;
    float    alpha_ref;
    float    vp_scale[4], vp_off[4];
    float    wide_shift;
    float    wide_across;
    float    wide_off;
    float    hud_size[3];
    uint32_t fbo_w, fbo_h;      /* the surface size vpSurface and vpRect hold */
    uint32_t psh_c[NV2A_PSH_NCONSTS];   /* the combiner constants, as words */
    int      psh_ok;                    /* ... and whether the program has them */
};

/*
 * Room for a level, not just a menu.
 *
 * A title screen uses a few dozen textures and any size works. A level streams
 * hundreds, and once the table is full every miss evicts by hash -- which can
 * be an entry another stage of the very same draw is still bound to, since the
 * GL object is deleted on the spot. The symptom is a surface going black or
 * picking up someone else's texture, intermittently, in a way that moves as
 * the camera does.
 */
#define TEX_CACHE 4096
/* A texture's first slot: its place, size and format times xxHash32's second
 * prime. The bind loop and prompts_stage both look from there. */
#define TEX_CACHE_HASH 2246822519u
struct Nv2aTexEntry {
    uint32_t offset, format, w, h, pitch, hash;
    uint32_t levels;        /* of the title's mipmap chain uploaded (tex_title_levels) */
    uint32_t content;       /* every byte of it, hashed (see tcache_verify) */
    uint32_t drawn;         /* the flip it was last looked up in (S.flips: a pass) */
    uint32_t last_draw;     /* when this entry was last looked up */
    uint32_t tex;           /* the device's texture */
    uint32_t va, serial;    /* read from: where, and the allocation (contig_serial) */
    uint32_t sampling;      /* how the draw that took it for a row samples it
                             * (sampler_key, up_took): its copies' (copy_sampler) */
    int      bias;          /* uploaded as a bump source (g_upload_bias_bg) */
    int      used;
    size_t   held;          /* bytes handed to the device: RGBA8, or DXT as stored */
    uint8_t  up;            /* 2D upscaling: UP_NONE, ... (up_note, up_take) */
    uint8_t  up3;           /* 3D upscaling: the same (up3_note, world_take) */
    uint8_t  upg;           /* graffiti upscaling: the same (upg_note, world_take) */
    uint8_t  up_said;       /* its census lines written: UP_SAID_... (RECOMP_GL_UPSCALE_LOG) */
    uint32_t born;          /* the frame it was uploaded in (S.frames) */
    uint32_t seen;          /* the frame it was last looked up in (S.frames): the
                             * upscaling copies' recency, where `drawn` counts passes */
    uint32_t asked;         /* the frame a graffiti copy at a draw was last tried
                             * for it, plus one; 0 not yet (upg_capture) */
    uint8_t  above;         /* `tex` a copy: its levels above the game's size (1 at
                             * 2x, 2 at 4x, 3 at 8x), as Nv2aSampler's; 0 the game's */
    uint8_t  prompt;        /* one of the button prompts' textures: its entry in
                             * their table, plus one (nv2a_prompts.h); 0 none */
};
/* A texture's part in 2D, 3D or graffiti upscaling: not taken yet
 * (UP_NONE); taken by the rule and waiting for its copy (UP_WANTED); never
 * to be, the rule having left it for what it is (UP_NEVER); its copy in
 * `tex` (UP_MADE); or the device couldn't make one (UP_FAILED), tried again
 * when the row changes. An entry holds one copy, the 2D rule's, the 3D
 * rule's or the graffiti rule's. */
enum { UP_NONE, UP_WANTED, UP_NEVER, UP_MADE, UP_FAILED };
/* The census lines a texture has had: the 2D verdict's, and that of a draw
 * that is neither kind of 2D but has depth off (nv2a_up_census_wants); the
 * 3D verdict's, and that of a draw with the depth test off
 * (nv2a_up3_census_wants); the graffiti verdict's and its depth-off line
 * (nv2a_upg_census_wants); and its copy drawn another way (up_other_way). */
enum { UP_SAID_VERDICT = 1, UP_SAID_NOT_2D = 2, UP_SAID_3D = 4, UP_SAID_3D_DEPTH = 8,
       UP_SAID_G = 16, UP_SAID_G_DEPTH = 32, UP_SAID_OTHER = 64 };

/*
 * Anisotropic filtering: the most samples a texture with mipmaps is given
 * (tex_aniso), none unless RECOMP_GL_ANISO=n or the window's aniso= setting
 * asks for more; 0 or 1 is none beyond what the title asks for itself. It
 * can change while the game runs: asked for at any time (the in-game menu)
 * and taken at the next flip, where every texture it reaches is made again
 * (aniso_take).
 */
#define ANISO_NONE 1            /* one sample: off */
#define ANISO_DEFAULT ANISO_NONE /* our default since b2.2 (spriteice, 2026-11-23: "Texture
                                 * filter off for engine defaults and performance"); it was
                                 * 8x, and upstream's is 16x */
#define ANISO_BALANCED 8        /* File > Presets > Balanced's */

/* A DMA offset from the title, turned into something addressable.
 *
 * Same rule the software rasteriser uses: an offset inside the contiguous
 * heap this runtime handed out names physical memory, which lives at
 * 0x80000000; anything else is already a guest virtual address. Getting this
 * wrong does not draw badly, it reads the wrong memory entirely. */
/*
 * A GPU address is a physical offset. Which of this runtime's two memories
 * holds that physical page is the whole question.
 *
 * Contiguous memory is not an alias of RAM here -- it is a separate mapping
 * of its own at XBOX_CONTIG_BASE, because the XBE image occupies low RAM and
 * the two would otherwise collide. That is a workable arrangement only for
 * as long as each physical offset is read back through the same one of the
 * two routes the title wrote it through. Read it through the other and the
 * bytes are simply unrelated.
 *
 * The second line below sent EVERY offset under sixty-four megabytes into
 * the contiguous window, which is nearly all of them, and it made the first
 * line -- the one that asks whether the offset is actually inside a
 * contiguous allocation -- dead code. So a vertex buffer the title allocated
 * as ordinary memory and filled in RAM was being read out of the window, and
 * what came back was whatever else had been put there, or nothing.
 *
 * SKINDBG found it by reading one failing vertex both ways: the two routes
 * disagreed in every case it caught, and the bone index that came out of the
 * window was 943 where the ceiling is twenty. A model whose vertices all
 * pick the same wrong bone matrix does not fall apart -- it moves somewhere
 * plausible, a few metres off. Static world geometry, loaded once into
 * contiguous memory, is unaffected, which is exactly the split the
 * player described: the buildings and the roads are right and everything else
 * floats.
 *
 * So the window is used only for offsets the contiguous allocator has
 * actually handed out.
 */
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

#if defined(NV2A_GL_USE_SDL)
void pres_start(void);        /* the presenter, below */

int  sdl_cfg_get(const char *key, int def); /* the settings file, below */
/* Full screen until the player chooses, and fullscreen= keeps their choice. */
#define SDL_CFG_FULLSCREEN_DEFAULT 1
#endif

#if defined(NV2A_GL_USE_SDL)
#if defined(XBOXRECOMP_MENU)
void sdl_menu_display(void);  /* the in-game menu's rows, below */
#endif
#endif

#if defined(NV2A_GL_USE_SDL)
void sdl_show_minimized(void);  /* --minimized's window, below */

void nv2a_set_widescreen(int on);

void nv2a_set_wide_shape(int shape);

/* A number from the same file, for the game's own keys (port/freecam.c):
 * 1 and *v when the key's last line holds one, -1 when it holds something
 * else, 0 when there is no such key -- which sdl_cfg_get's atoi cannot tell
 * apart, nor read 0.05. */
int nv_window_pref_num(const char *key, double *v);

void nv_window_settings_reset(void);

/* And this, for the shape it is on at: aspect='s last line as a wide shape
 * (nv2a_wide_shape_parse). With none, 16:9 when widescreen= is there, so a
 * settings file from before aspect= reads as it did, and Match screen when
 * neither is: so widescreen is on at Match screen until the player chooses.
 * widescreen= stays whether it is on, so a build from before aspect= still
 * finds it. */
#define SDL_CFG_ASPECT "aspect"
#define SDL_CFG_SHAPE_DEFAULT NV2A_WIDE_SHAPE_MATCH
int nv_window_pref_shape(void);

/* The keyboard and the mouse as a gamepad: which keys, by their place
 * (scancodes, so W A S D on QWERTY is Z Q S D on AZERTY), and which mouse
 * buttons are held, a bit each, for the input layer, whose keyboard layout
 * says what each presses (src/input/input_layout.h, nv_window_keys). Set
 * and cleared here, on the window's thread, and read on the game's.
 * F11 or Alt+Return: full screen. F10: 4:3 or Match screen. F9: resolution.
 * F1: the in-game menu. And the keys the game binds for itself
 * (nv_window_hotkey). None of those reaches the game (nv_window_key_reserved). */
#define NV_MOUSE_BUTTONS 5          /* left, middle, right, back, forward (SDL_BUTTON_LEFT to X2) */

#define NV_KEYS          (SDL_NUM_SCANCODES + NV_MOUSE_BUTTONS)
#define NV_KEY_WORDS     ((NV_KEYS + 31) / 32)

/* The mouse moved: counted while the window holds the pointer for it. The
 * menu takes the mouse as it opens, before the pointer is let go after the
 * events, so a move after F1 in the same pump is the menu's. A finger on a
 * touch screen, as the Ally X's, is no mouse: SDL's moves made from it
 * aren't counted. */
int nv_window_menu_open(void);

/* Display > Resolution and F9's box (nv2a_scale.h): the lines the game is
 * drawn at, asked for on this thread and taken at the next flip (res_take),
 * kept as resolution= ("default", "720", ... "match": nv2a_scale_key). */
#define SDL_CFG_RES "resolution"

/* ---- the presenter: frames reach the screen from a thread of their own ---
 *
 * Presenting straight from the GPU thread at the flip cannot wait for the
 * display. That thread also answers the title's vblank interrupt while it
 * paces the frame (frame_pace), and the title holds the guest lock until it
 * does: blocked in a synchronised swap, every guest thread would wait with
 * it. So the swap was never synchronised (interval 0) and a frame reached the
 * screen whenever it was finished. On Windows, where the compositor shows the
 * newest frame at each refresh, the game's own 60 Hz clock and the display's
 * drift against each other, and every so often a frame is shown twice and the
 * next not at all -- a stutter; in full screen, tearing as well.
 *
 * Now it goes as the Mac's Metal renderer did. The flip only hands
 * the frame over: a copy on the GPU into one of three textures, and a fence.
 * A presenter thread, with a context of its own that shares those textures,
 * puts the newest one on screen with the swap synchronised to the display,
 * for as long as that takes; nothing else waits on it. It also measures the
 * display's refresh, and frame_pace then paces the game at that rate (or at a
 * whole fraction of it, when that is within 3% of 60 Hz) and lands each frame
 * half a refresh before the next one, so that each is shown exactly once.
 *
 * On by default on Windows. RECOMP_GL_PRESENTER=1 turns it on elsewhere
 * (Linux, with GLX), 0 off -- the swap at the flip, as before.
 */
#define NV2A_SDL_PRESENTER 1

/* How it went: frames shown, frames replaced before they could be, and how
 * long each stayed on screen, in refreshes (1, 2, 3, 4 or more; or, with no
 * refresh to count in, under 14 ms / about 1/60 s / up to 30 ms / up to
 * 45 ms / longer). */
struct Nv2aPresented { uint64_t shown, dropped, on[5]; double last; };
#endif

#define SC_LAYOUT 2

uint64_t vc_hash(const void *data, size_t n, uint64_t seed);   /* the vertex cache's, below */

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

/* A line of the game's text with pictures in it, while it's open (the game
 * side's line marks, nv2a_prompts.h, NV2A_PROMPT_LINE_TAG; shut again at
 * each frame's end), and the depth of its letters, GL's NDC z, once one of
 * its draws has given it (prompts_line_depth): its pictures, which come
 * after its last piece, are drawn there. */
struct Nv2aPromptLine { int open, have; float z; };

/* One attribute array a draw reads, resolved once per draw: see do_draw. */
typedef struct {
    const uint8_t *base;
    uint32_t stride;
    uint8_t  type, size, idx;
} VtxLive;

#define VC_MIN_N   32          /* fewer vertices drawn: not worth a lookup */

typedef struct {
    uint64_t key, content;
    uint32_t vb, bytes, last_frame;
    int32_t  next;             /* in its bucket */
    int32_t  newer, older;     /* in drawing order */
    uint8_t  used;
    uint8_t *shadow;           /* RECOMP_GL_VCACHE_VERIFY: what it holds */
} VcEntry;

struct Nv2aVcStats {
    unsigned long hit, changed, kept, stream, old_path, evicted;
    unsigned long long hashed, converted, uploaded;
};

void nv2a_present(int is_frame);
/* RECOMP_GL_FLIPLOG=<n>: what each present is actually for.
 *
 * nv2a_present() runs at the end of a render pass, not at the end of a
 * displayed frame -- a title that builds shadows, reflections and a UI layer
 * into separate targets ends several passes per frame, and each one looked
 * like a flip. That is why capping the frame rate stretched this title's
 * boot by six times: the cap was counting passes. This says which is which. */
void nv2a_pace_fliplog(const char *why);

/*
 * Frame pacing.
 *
 * The console's frame loop is bounded by the display: a title swaps and
 * waits. Nothing here made it wait, so the guest was presenting sixteen
 * hundred times a second -- twenty-seven times faster than it was written
 * to run. Everything paced by real time loses that race: streaming, the
 * loader, the music, and any thread that sleeps for a fixed number of
 * milliseconds expecting the world to have moved on. Some runs sat on the
 * loading screen forever with seven shaders compiled while the frame loop
 * spun; the loader was not stuck, it was outnumbered.
 *
 * RECOMP_FPS sets the rate; 0 removes the limit, which is what the
 * diagnostic runs want when they are trying to reach a late phase of a
 * title quickly.
 */
/* How the pacing went, for the report: frames that reached the flip after
 * their moment, and the time from one released frame to the next. */
struct Nv2aPaceStats {
    uint64_t frames, late, restarts, iv[5], overslept, widened;
    double   late_max, last, overslept_max, ran_over_max, margin_max;
};

#if defined(__linux__)
#define PACE_ABSOLUTE 1
#endif

void do_draw(void);

/* Shared between the units since the split. */
extern int xbox_guest_lock_drop(void) __attribute__((weak));
extern unsigned long g_vblank_count __attribute__((weak));
extern void xbox_guest_lock_retake(int) __attribute__((weak));
extern ptrdiff_t xbox_GetMemoryOffset(void);
extern uint32_t xbox_ContiguousAllocatedBytes(void);
extern uint32_t xbox_ContiguousBlockSerial(uint32_t va);
extern struct Nv2aRegs S;
extern int g_imm_drawing;
extern GlProfile nv2a_prof;
extern int g_prof_on;
double prof_now(void);
extern int g_step_on;
extern int g_step_cur;
extern double g_step_t;
extern double g_probe_now;
void nv2a_prof_report(void);
extern int nv2a_gl_ready;
extern const Nv2aGfx *G;
extern int g_is_gl;
extern int nv2a_gl_revz;
unsigned nv2a_gfx_gl_fbo(uint32_t rt);
#if defined(NV2A_GL_USE_SDL)
extern SDL_Window *nv2a_gl_window;
extern SDL_GLContext g_sdl_ctx;
extern Nv2aLat nv2a_gl_lat;
uint32_t xbox_Nv2aDmaPut(void);
#endif
extern struct Nv2aSurf nv2a_gl_surf[SURF_CACHE];
extern int g_dump_burst_left;
extern int g_dump_burst_every;
extern int g_present_slot;
extern int g_cur_surf;
extern uint32_t g_pass_trace_until;
extern uint32_t nv2a_gl_cur_rt;
extern int g_surf_lost;
extern uint32_t g_fbo_w;
extern uint32_t g_fbo_h;
extern uint32_t g_slot_draws[SLOTCENSUS_MAX];
extern int g_darkhunt_at;
extern uint32_t g_fbo_pw;
extern uint32_t g_fbo_ph;
extern uint8_t *nv2a_gl_readback;
int dump_slot(void);
long dump_big(void);
extern struct Nv2aProgSlot nv2a_gl_pcache[PROG_CACHE];
extern struct Nv2aHitchFrame nv2a_gl_hf;
extern struct Nv2aHitchTotals nv2a_gl_ht;
extern struct Nv2aTexMade nv2a_gl_tmake;
extern volatile int g_res_want;
uint32_t gl_lines(void);
extern volatile int g_smaa_want;
extern int g_smaa_now;
extern volatile int g_msaa_want;
extern int g_msaa_max;
void smaa_take(void);
void msaa_take(void);
extern uint32_t g_vsh_gen;
int nv2a_gl_uses(int slot, int id);
void nv2a_gl_uni1f(int id, float a);
int pcache_find(uint32_t hash);
int pcache_alloc(uint32_t hash);
extern struct Nv2aLastSet nv2a_gl_last;
extern uint32_t g_frame_chars;
extern struct Nv2aTexEntry nv2a_gl_tcache[TEX_CACHE];
extern volatile int g_aniso_want;
extern int g_aniso_now;
extern volatile int g_up_want;
extern int g_up_now;
extern int g_up_above;
extern volatile int g_up3_want;
extern int g_up3_now;
extern volatile int g_upg_want;
extern int g_upg_now;
extern volatile int g_upb_want;
extern volatile int g_up_sharp_want;
extern int g_up_sharp_now;
float up_weight(void);
extern volatile int g_up_edge_want;
extern int g_up_edge_now;
float up_edge(void);
extern volatile unsigned g_up_clean_want;
extern unsigned g_up_clean_now;
const Nv2aUpClean *up_clean(uint32_t k, Nv2aUpClean *c);
extern volatile int g_hud_tenths;
extern volatile int g_hud_off;
extern volatile int g_hud_held;
int nv2a_gl_verbose(void);
extern int g_world_dump_pending;
uint32_t nv2a_gl_resolve(uint32_t off);
const uint8_t *nv2a_gl_guest(uint32_t va);
uint32_t nv2a_gl_fnv(const void *p, size_t n);
#if defined(NV2A_GL_USE_SDL)
void sdl_cfg_path(char *buf, size_t n);
void sdl_cfg_put(const char *key, const char *val);
void sdl_cfg_set(const char *key, int val);
int nv_window_pref_widescreen(void);
extern volatile double g_sdl_pump_at;
extern volatile double g_sdl_pump_before;
void sdl_key(SDL_Scancode sc, int down);
void sdl_mouse_button(Uint8 button, int down);
int sdl_hotkey(SDL_Scancode k);
void sdl_mouse_moved(const SDL_MouseMotionEvent *m);
void sdl_mouse_hold(void);
void sdl_choose_fullscreen(void);
void sdl_wide_display(void);
extern void recomp_restart_self(void) __attribute__((weak));
void sdl_restart(int fs);
void sdl_keys_release(void);
int sdl_res_pref(const char **from);
#endif
#if defined(NV2A_GL_USE_SDL)
#if defined(XBOXRECOMP_MENU)
int sdl_is_fullscreen(void);
void sdl_res_box(void);
void sdl_toggle_widescreen(void);
void sdl_menu_msaa(void);
void sdl_menu_smaa(void);
void sdl_menu_aniso(void);
void sdl_menu_seethru(void);
void sdl_menu_up(void);
void sdl_menu_upb(void);
void sdl_menu_up3(void);
void sdl_menu_upg(void);
void sdl_menu_up_sharp(void);
void sdl_menu_up_edge(void);
void sdl_menu_up_clean(void);
#endif
#endif
#if defined(NV2A_GL_USE_SDL)
void sdl_fit(int sw, int sh, float shape, int ww, int wh, int *dw, int *dh);
int sdl_present(GLuint src_fbo, int sw, int sh, float shape);
extern volatile int nv2a_presenter;
extern struct Nv2aPresented nv2a_present_ps;
void ps_line(const char *what, const uint64_t *on, uint64_t shown, uint64_t dropped);
double pres_lock(double base, double *ref, double *refresh);
void sdl_show(GLuint fbo, int w, int h, float shape);
#endif
uint32_t contig_serial(uint32_t va);
void surface_bind(uint32_t offset, uint32_t w, uint32_t h);
int surface_find(uint32_t offset, uint32_t w, uint32_t h, int allow_cur);
uint32_t surface_texture(uint32_t offset, uint32_t w, uint32_t h);
int gl_z01(void);
extern uint32_t g_tex_dead[4][3];
uint32_t psh_hash(void);
void psh_consts_send(int slot);
int sc_state_emit(uint32_t kind, const unsigned char *st, uint32_t len, char *v, char *f);
int program_for_current(void);
int fmt_is_dxt(uint32_t f);
int fmt_is_swz(uint32_t f);
uint32_t linear_bpp(uint32_t f);
uint32_t swz_to_linear(uint32_t f);
int fmt_opaque(uint32_t f);
void tex_alpha_census(const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t fmt, int is_dxt);
extern int g_upload_bias_bg;
int decode_level(uint32_t color, const uint8_t *src, uint32_t w, uint32_t h, uint32_t pitch, uint8_t *rgba);
uint32_t tex_title_levels(const TexStage *t, uint32_t w, uint32_t h);
uint32_t surface_texture_for(const TexStage *t, float *sx, float *sy, int *slot_out);
extern int g_tex_slot;
extern Nv2aSampler g_tex_smp;
uint32_t upload_texture(const TexStage *t);
int up_res_above(void);
void up_over_clear(int colour, int depth);
int up_over_draw(void);
int up_log(void);
void up_note(int k, int screen, int over, int mode, int alpha_only, int made);
void up_other_way(int k);
void tcache_drop(uint32_t k);
void tcache_sweep(void);
void tcache_verify(void);
void aniso_take(void);
#if defined(NV2A_GL_USE_SDL)
extern SDL_mutex *g_prompt_copies_mu;
extern int g_prompt_copies_f;
extern float g_prompt_copies_w;
extern float g_prompt_copies_e;
#endif
void prompts_shows(Nv2aPromptShows *s);
void prompts_take(void);
void prompts_copy(uint32_t k, int f);
void up_seen(uint32_t what, uint32_t w, uint32_t h, int surface, int state);
void up_take(void);
extern struct Nv2aDrawRing nv2a_gl_ring[DRAW_RING];
extern uint32_t nv2a_gl_ring_n;
void ring_dump(void);
extern long g_draw_log_flip;
void draw_log_latch(void);
int write_bmp(const char *nm, const uint8_t *buf, uint32_t pw, uint32_t ph);
int dump_max(void);
void dump_fbo(uint32_t rt, const char *prefix, int *counter, int limit);
void surface_sync(void);
extern int g_wide_disp_w;
extern int g_wide_disp_h;
void res_take(void);
extern volatile float g_wide_aspect;
extern volatile float g_wide_s;
extern int g_wide_squeeze;
extern float g_wide_shift;
extern int g_wide_hud;
extern float g_wide_across;
extern float g_wide_off;
extern int g_wide_whole;
extern int g_wide_half;
extern int g_wide_bar;
extern int g_wide_slab;
extern int g_wide_lines;
extern int g_wide_map;
extern uint32_t g_wide_slab_clip[4];
extern int g_hud_side;
extern unsigned g_hud_piece;
extern unsigned g_hud_flags;
extern int g_hud_whole;
extern float g_hud_size[3];
extern int g_wide_fill;
extern int g_wide_fill_last;
extern int g_wide_moved;
extern unsigned g_wide_fill_piece;
extern int g_wide_over;
extern int g_wide_anchor_ok;
extern unsigned g_wide_strip;
extern int g_wide_copy;
extern uint32_t g_wide_copy_clip[4];
void wide_hud_frame_end(void);
extern uint32_t g_prompt_mark[NV2A_PROMPT_MARK_WORDS];
extern struct Nv2aPromptLine g_prompt_line;
void prompts_mark(void);
void prompts_upright_frame_end(void);
extern Nv2aRenderState g_draw_rs;
void vtx_convert(const VtxLive *live, int nlive, uint32_t src_i, float *dst);
extern VcEntry *nv2a_vc;
extern struct Nv2aVcStats g_vc_st;
int vc_on(void);
uint32_t vc_prepare(const VtxLive *live, int nlive, uint32_t stride_floats, uint32_t n, uint32_t fan, uint32_t out_n, int *idx32, int *seq_out);
void batch_size_note(int inl, uint32_t n);
void points_note(int inl);
int texgen_note(uint32_t n);
int gl_errors_per_draw(void);
void gl_error_check(int after_draw, uint32_t verts);
void card_mark(void);
void wide_fill_copies(int mode, uint32_t n, int indexed, int i32);
void wide_slab_right(int mode, uint32_t n, int indexed, int i32);
void wide_chain_anchor(void);
int draw_pos_mode(void);
int draw_screen_space(int slot);
void prompts_line_depth(const VtxLive *live, int nlive, const int *attr_at, int slot);
void prompts_upright_draw(float *vbuf, uint32_t out_n, uint32_t stride, const int *attr_at, int mode, int slot);
int prompts_upright_wanted(void);
extern struct Nv2aPaceStats g_pace_st;
#if defined(__linux__)
extern double g_pace_margin;
#endif
void frame_pace(void);
void cache_idle_frame(void);
extern void playback_flip(int (*shot)(const char *path)) __attribute__((weak));
extern uint32_t g_imm_n;
extern uint32_t g_imm_dropped;
int attr_method(uint32_t m);
int imm_method(uint32_t method, uint32_t param);
void imm_draw(void);
void nv2a_gl_report(void);

#endif /* NV2A_GL_UNITS_H */
