#ifndef NV2A_TEX_CACHE_H
#define NV2A_TEX_CACHE_H

#include <stddef.h>
#include <stdint.h>
#include "nv2a_backend.h"
#include "nv2a_tex_decode.h"

/* Textures made, for the report: the time spent decoding them and the time
 * spent handing them to the device, apart, and the longest any one took. A
 * lookup that finds one is not timed: it hashes 64 bytes, and it is never
 * what a hitch is made of. */
struct Nv2aTexMade { unsigned n; double decode_s, upload_s, worst;
                /* DXT ones: handed over as they are, and decoded (tex_dxt_direct) */
                unsigned dxt, dxt_dec; double dxt_s, dxt_dec_s; };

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
    uint32_t drawn;         /* the flip it was last looked up in (each pass counts) */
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

uint32_t surface_texture_for(const TexStage *t, float *sx, float *sy, int *slot_out);
uint32_t upload_texture(const TexStage *t);
float up_weight(void);
float up_edge(void);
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
void up_seen(uint32_t what, uint32_t w, uint32_t h, int surface, int state);
void up_take(void);

struct Nv2aTextureOptions {
    volatile int aniso_want;  /* the most samples asked for */
    int          aniso_now;   /* and in use */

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
    volatile int up_want;  /* the factor asked for: 0, 2, 4 or 8 */
    int          up_now;   /* and in use */
    int          up_above; /* the resolution above Default, as up_take last saw it */

    /*
     * 3D upscaling (nv2a_upscale.h): the same, from the window's upscale_3d=
     * setting, off unless set otherwise (NV2A_UP3_DEFAULT), and at every
     * resolution: a surface close to the camera magnifies its texture at
     * Default too.
     */
    volatile int up3_want; /* the factor asked for: 0, 2, 4 or 8 */
    int          up3_now;  /* and in use */

    /*
     * Graffiti upscaling (nv2a_upscale.h): the same, from the window's
     * upscale_graffiti= setting, off unless set otherwise (NV2A_UPG_DEFAULT),
     * for the graffiti tags' sheets, with copies held under a cap of their own.
     */
    volatile int upg_want; /* the factor asked for: 0, 2, 4 or 8 */
    int          upg_now;  /* and in use */

    /*
     * Buttons upscaling (nv2a_upscale.h): the button prompts' pictures from
     * Super-xBR copies of them, from the window's upscale_buttons= setting,
     * Off unless set otherwise (NV2A_UPB_DEFAULT), taken at the next flip
     * (prompts_copies_take, whose g_prompt_copies_f is the factor in use).
     */
    volatile int upb_want; /* the factor asked for: 0, 2, 4 or 8 */

    /*
     * Sharpness (nv2a_upscale.h): Super-xBR's filter weight for all
     * three rows' copies, from the window's upscale_sharpness= setting, Normal
     * unless set otherwise (NV2A_UP_SHARP_DEFAULT), taken at the next flip as
     * the rows are.
     */
    volatile int up_sharp_want; /* the choice asked for: 0 Soft, 1 Normal, 2 Sharp */
    int          up_sharp_now;  /* and in use */

    /*
     * Edge strength (nv2a_upscale.h): Super-xBR's edge strength for all three
     * rows' copies, from the window's upscale_edge_strength= setting, Normal
     * unless set otherwise (NV2A_UP_EDGE_DEFAULT), taken at the next flip as
     * the rows are.
     */
    volatile int up_edge_want; /* the choice asked for: 0 Soft, 1 Normal, 2 Strong */
    int          up_edge_now;  /* and in use */

    /*
     * Cleanup (nv2a_upscale.h): what is done to a texture before any row's copy
     * of it is made, from the window's upscale_deblock= and upscale_dedither=
     * settings, both off unless set otherwise (NV2A_UP_CLEAN_DEFAULT), taken at
     * the next flip as the rows are.
     */
    volatile unsigned up_clean_want; /* the ticks: NV2A_UP_DEBLOCK, NV2A_UP_DEDITHER */
    unsigned          up_clean_now;  /* and in use */
};

const struct Nv2aTexEntry *texture_entries(void);
const struct Nv2aTexMade *texture_totals(void);
int texture_slot(void);

Nv2aSampler texture_sampler(void);

struct Nv2aTextureOptions *nv2a_texture_options(void);

#endif /* NV2A_TEX_CACHE_H */
