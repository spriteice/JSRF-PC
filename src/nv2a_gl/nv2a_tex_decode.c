/* The textures' formats, and their decode to RGBA. Moved from nv2a_gl.c as it
 * was. */

#include "nv2a_tex_decode.h"
#include "d3d8_swizzle.h"          /* swizzle + DXT helpers, header-only */
#include "platform/switches.h"
#include "platform/recomp_log.h"

#include <stddef.h>
#include <string.h>

/* ---- textures ----------------------------------------------------------- */

int fmt_is_dxt(uint32_t f) { return d3d8_format_dxt_block_bytes(f) != 0; }
int fmt_is_swz(uint32_t f) { return d3d8_format_is_swizzled(f) != 0; }

/* Bytes per texel for the linear formats we decode. 0 = not understood. */
uint32_t linear_bpp(uint32_t f)
{
    switch (f) {
    case 0x12: case 0x1E: case 0x3F: case 0x40: case 0x41: return 4;
    case 0x10: case 0x1C: case 0x11: case 0x1D: case 0x20: return 2;
    case 0x13: case 0x1F: return 1;
    default: return 0;
    }
}

uint32_t swz_to_linear(uint32_t f)
{
    switch (f) {
    case 0x00: return 0x13; case 0x02: return 0x10; case 0x03: return 0x1C;
    case 0x04: return 0x1D; case 0x05: return 0x11; case 0x06: return 0x12;
    case 0x07: return 0x1E; case 0x19: return 0x1F; case 0x1A: return 0x20;
    default: return f;
    }
}

/* Inlined wherever it is called, so that a loop over one format (decode_rows)
 * gets that format's code alone. */
#if defined(_MSC_VER)
#define TEXEL_INLINE static __forceinline
#else
#define TEXEL_INLINE static inline __attribute__((always_inline))
#endif
TEXEL_INLINE uint32_t decode_texel(uint32_t f, const uint8_t *p)
{
    uint32_t v;
    switch (f) {
    case 0x12: return *(const uint32_t *)p;
    case 0x1E: return *(const uint32_t *)p | 0xFF000000u;
    case 0x3F: v = *(const uint32_t *)p;      /* A8B8G8R8 */
        return (v & 0xFF00FF00u) | ((v & 0xFF) << 16) | ((v >> 16) & 0xFF);
    case 0x40: v = *(const uint32_t *)p;      /* B8G8R8A8 */
        return (v >> 8) | ((v & 0xFF) << 24);
    case 0x41: v = *(const uint32_t *)p;      /* R8G8B8A8 */
        return ((v >> 8) & 0x00FFFFFFu) | ((v & 0xFF) << 24);
    case 0x10: case 0x1C: v = *(const uint16_t *)p;
        return ((f == 0x10 && (v & 0x8000)) || f == 0x1C ? 0xFF000000u : 0u)
             | (d3d8_expand_channel((v >> 10) & 0x1F, 5) << 16)
             | (d3d8_expand_channel((v >> 5) & 0x1F, 5) << 8)
             | d3d8_expand_channel(v & 0x1F, 5);
    case 0x11: v = *(const uint16_t *)p;
        return 0xFF000000u
             | (d3d8_expand_channel((v >> 11) & 0x1F, 5) << 16)
             | (d3d8_expand_channel((v >> 5) & 0x3F, 6) << 8)
             | d3d8_expand_channel(v & 0x1F, 5);
    case 0x1D: v = *(const uint16_t *)p;
        return (d3d8_expand_channel((v >> 12) & 0xF, 4) << 24)
             | (d3d8_expand_channel((v >> 8) & 0xF, 4) << 16)
             | (d3d8_expand_channel((v >> 4) & 0xF, 4) << 8)
             | d3d8_expand_channel(v & 0xF, 4);
    case 0x13: v = p[0]; return 0xFF000000u | (v << 16) | (v << 8) | v;
    case 0x1F: return ((uint32_t)p[0] << 24) | 0x00FFFFFFu;
    case 0x20: return ((uint32_t)p[1] << 24) | (p[0] << 16) | (p[0] << 8) | p[0];
    default: return 0;
    }
}

/* A format with no alpha bits (R5G6B5, X1R5G5B5, X8R8G8B8, Y8), which the
 * console samples as alpha 1: the texel of all zero bits decodes opaque. */
int fmt_opaque(uint32_t f)
{
    static const uint32_t zero = 0;
    return decode_texel(swz_to_linear(f), (const uint8_t *)&zero) >> 24 == 0xFF;
}

/*
 * How much of each uploaded texture is transparent, by source format.
 *
 * Turning alpha testing off brings back a whole glass panel that was
 * invisible with it on, so surfaces in this game really are being discarded
 * per fragment -- and a road deck whose texture decodes to zero alpha would
 * vanish completely while every bollard and bus standing on it stayed
 * exactly where it is. That is the picture.
 *
 * The classic way for this to happen is a format with no alpha channel
 * decoded as though it had one: X8R8G8B8 read as A8R8G8B8 hands back
 * whatever is in the unused byte, which is usually zero, and the whole
 * texture disappears. DXT1 has its own version -- a block whose first colour
 * is not greater than its second means the fourth index is transparent, and
 * a decoder that applies that rule where the title did not intend it punches
 * holes through solid ground.
 *
 * Reading the decoder cannot settle which, if either, is happening here.
 * Counting can: one pass over each texture as it is uploaded, grouped by the
 * format it came from. A format whose textures are reliably a few percent
 * transparent is doing its job. One that is reliably half transparent is not
 * a texture with holes in it, it is a decode that has lost the alpha
 * channel, and the format number says exactly which case to go and read.
 */
void tex_alpha_census(const uint8_t *rgba, uint32_t w, uint32_t h,
                             uint32_t fmt, int is_dxt)
{
    enum { NF = 24 };
    static struct { uint32_t fmt; int dxt; uint64_t texels, clear, n; } f[NF];
    static int nf;
    static uint32_t uploads, last_report;
    size_t i, n = (size_t)w * h;
    uint64_t clear = 0;
    int k;

    { const int on = sw_given(SW_RECOMP_GL_TEXALPHA);
      if (!on) return; }

    for (i = 0; i < n; i++) if (rgba[i * 4 + 3] < 16) clear++;

    for (k = 0; k < nf; k++) if (f[k].fmt == fmt) break;
    if (k == nf) { if (nf == NF) return; f[nf].fmt = fmt; f[nf].dxt = is_dxt; nf++; }
    f[k].texels += n; f[k].clear += clear; f[k].n++;

    if (++uploads - last_report < 48u) return;
    last_report = uploads;
    recomp_log_i(RL_INFO, TEXA, " transparent texels by source format, over %u "
                    "uploads:\n", uploads);
    for (k = 0; k < nf; k++)
        recomp_log_i(RL_INFO, TEXA, "   format 0x%02X%s  %llu texture(s), "
                        "%.1f%% of texels clear\n",
                f[k].fmt, f[k].dxt ? " (DXT)" : "        ",
                (unsigned long long)f[k].n,
                f[k].texels ? 100.0 * (double)f[k].clear / (double)f[k].texels
                            : 0.0);
}

/* One level of a texture -- w x h texels at `src`, `pitch` bytes a row for a
 * linear one -- decoded to RGBA8, row 0 first, into `rgba`. 0 for a format
 * this cannot decode. */
static int g_upload_bias_bg;   /* see psh_sync_textures: bump sources */
int tex_upload_bias(void) { return g_upload_bias_bg; }
void tex_set_upload_bias(int bias) { g_upload_bias_bg = bias; }

/* A texel, ARGB, as the bytes R, G, B, A, in one write: every host this runs
 * on is little-endian. */
TEXEL_INLINE void put_rgba(uint8_t *o, uint32_t argb)
{
    uint32_t v = (argb & 0xFF00FF00u) | ((argb >> 16) & 0xFFu) | ((argb & 0xFFu) << 16);
    memcpy(o, &v, 4);
}
/* A swizzled or linear level's rows in one format, `lin` a constant: each
 * format a loop of its own, where every texel used to ask decode_texel which
 * format it was: two to seven times as fast here, texel for texel the same. */
TEXEL_INLINE void decode_rows(uint32_t lin, uint32_t bpp, int swz, const uint8_t *src,
                              uint32_t w, uint32_t h, uint32_t pitch, const uint32_t *offx,
                              const uint32_t *offy, uint32_t bias, uint8_t *rgba)
{
    uint32_t x, y;
    for (y = 0; y < h; y++) {
        const uint8_t *row = swz ? src + (size_t)offy[y] * bpp : src + (size_t)y * pitch;
        uint8_t *o = rgba + (size_t)y * w * 4;
        if (swz)
            for (x = 0; x < w; x++)
                put_rgba(o + (size_t)x * 4, decode_texel(lin, row + (size_t)offx[x] * bpp) ^ bias);
        else
            for (x = 0; x < w; x++)
                put_rgba(o + (size_t)x * 4, decode_texel(lin, row + (size_t)x * bpp) ^ bias);
    }
}
/* decode_level's for every format but DXT: apart, so that the DXT loop keeps
 * its block decode inlined. */
static int decode_texels(uint32_t color, const uint8_t *src, uint32_t w, uint32_t h,
                         uint32_t pitch, uint8_t *rgba)
{
    /* Where each column and each row lands in a swizzled image, worked
     * out once per level: swizzle_offset(x, y) is offx[x] | offy[y], and
     * working it out per texel was most of the time a swizzled upload
     * took. */
    static uint32_t offx[4096], offy[4096];
    uint32_t lin = fmt_is_swz(color) ? swz_to_linear(color) : color;
    uint32_t bpp = linear_bpp(lin), bias = g_upload_bias_bg ? 0x00008080u : 0u;
    uint32_t x, y;
    int swz = fmt_is_swz(color);
    if (!bpp) return 0;
    if (swz) {
        uint32_t mx, my;
        xbox_swizzle_masks(w, h, &mx, &my);
        for (x = 0; x < w; x++) offx[x] = swizzle_deposit(x, mx);
        for (y = 0; y < h; y++) offy[y] = swizzle_deposit(y, my);
    }
    if (!pitch) pitch = w * bpp;
#define ROWS(f, b) case f: decode_rows(f, b, swz, src, w, h, pitch, offx, offy, bias, rgba); break
    switch (lin) {
    ROWS(0x12, 4); ROWS(0x1E, 4); ROWS(0x3F, 4); ROWS(0x40, 4); ROWS(0x41, 4);
    ROWS(0x10, 2); ROWS(0x1C, 2); ROWS(0x11, 2); ROWS(0x1D, 2); ROWS(0x20, 2);
    ROWS(0x13, 1); ROWS(0x1F, 1);
    default: return 0;
    }
#undef ROWS
    return 1;
}
int decode_level(uint32_t color, const uint8_t *src, uint32_t w, uint32_t h,
                        uint32_t pitch, uint8_t *rgba)
{
    if (fmt_is_dxt(color)) {
        /* Decoded here only where the device doesn't take the blocks as
         * they are, or the texels are read (tex_dxt_direct says when).
         *
         * Handing every texture over compressed would make it depend on
         * the host advertising S3TC -- and when it does not,
         * glCompressedTexImage2D fails, the texture stays undefined, and
         * every surface samples black. So the blocks go straight through
         * only where the device says it takes them.
         *
         * A block at a time: decoded per texel, every block was decoded
         * sixteen times -- 4 ms a texture, and the 49 a new area brings at
         * once were a 200 ms stall in the middle of play. */
        uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4, bb = d3d8_format_dxt_block_bytes(color);
        uint32_t bx, by, k;
        for (by = 0; by < bh; by++)
            for (bx = 0; bx < bw; bx++) {
                uint32_t px[16];
                d3d8_dxt_decode_block(src + ((size_t)by * bw + bx) * bb, color, px);
                for (k = 0; k < 16; k++) {
                    uint32_t x = bx * 4 + (k & 3u), y = by * 4 + (k >> 2), argb = px[k];
                    uint8_t *o;
                    if (x >= w || y >= h) continue;
                    if (g_upload_bias_bg) argb ^= 0x00008080u;
                    o = rgba + ((size_t)y * w + x) * 4;
                    o[0] = (uint8_t)(argb >> 16);
                    o[1] = (uint8_t)(argb >> 8);
                    o[2] = (uint8_t)argb;
                    o[3] = (uint8_t)(argb >> 24);
                }
            }
        return 1;
    }
    return decode_texels(color, src, w, h, pitch, rgba);
}

/*
 * The title's own mipmap chain: how many of its levels to upload.
 *
 * The console sampled a mipmapped texture from the chain stored in it, level
 * after level -- each a swizzled or compressed image half the size of the one
 * before, packed one after another from the texture's address, as many as
 * the format register's MIPMAP_LEVELS says. For a long time only level 0 was
 * decoded here, and a chain made by box-filtering it (RECOMP_GL_MIPMAP=1)
 * blurred this title's texture atlases into each other; so a distant surface
 * sampled its full-size image at several texels a pixel and shimmered. The
 * title's chain is what it was drawn with.
 *
 * All of it when the stage samples with a mipmapped filter (3 to 6), as many
 * as the format register says -- no more than the size allows, and no more
 * than TEXTURE_CONTROL0's MAX_LOD_CLAMP lets the sampler reach, as xemu reads
 * it -- and 1 otherwise: a linear texture has no chain.
 */
uint32_t tex_title_levels(const TexStage *t, uint32_t w, uint32_t h)
{
    uint32_t minf = (t->filter >> 16) & 0xF, n, m, maxl, clamp;
    if (minf < 3 || minf > 6 || t->levels < 2) return 1;
    if (!fmt_is_swz(t->color) && !fmt_is_dxt(t->color)) return 1;
    m = w > h ? w : h;
    for (maxl = 1; (1u << (maxl - 1)) < m; maxl++) { }
    n = t->levels < maxl ? t->levels : maxl;
    clamp = ((t->control0 >> 6) & 0xFFFu) >> 8;      /* MAX_LOD_CLAMP, 4.8 fixed point */
    if (clamp + 1 < n) n = clamp + 1;
    return n ? n : 1;
}
