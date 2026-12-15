/*
 * The textures' formats, and their decode to RGBA (nv2a_tex_decode.c): which
 * formats are DXT and which swizzled, the bytes a texel of each, a level
 * decoded, and how many levels of the title's own mipmap chain a stage
 * samples.
 *
 * Plain C, with nothing of GL's or SDL's, so a test builds it
 * (tests/tex_decode).
 */
#ifndef NV2A_TEX_DECODE_H
#define NV2A_TEX_DECODE_H

#include <stdint.h>

/* A texture stage's registers, as the title set them (struct Nv2aRegs). */
typedef struct {
    uint32_t offset, format, addr, control0, control1, filter, image_rect;
    uint32_t width, height, pitch, color, levels;
    int      enabled;
    /* NV097_SET_TEXTURE_SET_BUMP_ENV_MAT/_SCALE/_OFFSET, in this stage's own
     * block: the 2x2 matrix a BUMPENVMAP stage applies to the (du, dv) it
     * reads from its source stage, and the luminance scale and offset. */
    float    bump_mat[4], bump_scale, bump_off;
} TexStage;

int fmt_is_dxt(uint32_t f);
int fmt_is_swz(uint32_t f);
uint32_t linear_bpp(uint32_t f);
uint32_t swz_to_linear(uint32_t f);
int fmt_opaque(uint32_t f);
void tex_alpha_census(const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t fmt, int is_dxt);
int tex_upload_bias(void);
void tex_set_upload_bias(int bias);
int decode_level(uint32_t color, const uint8_t *src, uint32_t w, uint32_t h, uint32_t pitch, uint8_t *rgba);
uint32_t tex_title_levels(const TexStage *t, uint32_t w, uint32_t h);

#endif
