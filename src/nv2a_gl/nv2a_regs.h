#ifndef NV2A_REGS_H
#define NV2A_REGS_H

#include "nv2a_backend.h"
#include "nv2a_tex_decode.h"

#define NV2A_XF_MODE_FIXED          0u      /* hardware T&L; 2 = program */

#define M_SET_TRANSFORM_CONSTANT    0x0B80   /* +0..0x7C, 32 dwords    */
#define M_SET_TRANSFORM_CONSTANT_LD 0x1EA4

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

/* The method decoder owns the register file. Readers borrow it for a call.
 * Draw, program, immediate, prompt, surface and present paths also update it. */
const struct Nv2aRegs *nv2a_regs(void);
struct Nv2aRegs *nv2a_regs_mut(void);

#endif /* NV2A_REGS_H */
