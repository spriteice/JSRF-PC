/* The texture cache: the sampler, the upload, and the copies made of textures
 * (upscaled and the world's). Moved from nv2a_gl.c as it was. */

#include "nv2a_tex_cache.h"
#include "nv2a_backend.h"
#include "nv2a_gl_internal.h"
#include "nv2a_gl_platform.h"
#include "nv2a_pace.h"
#include "nv2a_prof.h"
#include "nv2a_prompts.h"
#include "nv2a_prompts_draw.h"
#include "nv2a_psh.h"
#include "nv2a_regs.h"
#include "nv2a_scale.h"
#include "nv2a_surface.h"
#include "nv2a_tex_decode.h"
#include "nv2a_upscale.h"
#include "nv2a_vc.h"
#include "nv2a_wide.h"
#include "platform/hash.h"

static struct Nv2aTexEntry nv2a_gl_tcache[TEX_CACHE];
static struct Nv2aTexMade nv2a_gl_tmake;
static struct Nv2aTextureOptions s_texture_options = { .aniso_want = ANISO_NONE, .aniso_now = ANISO_NONE };

float up_weight(void)
{
    return nv2a_up_sharp_weight(s_texture_options.up_sharp_now);
}
float up_edge(void)
{
    return nv2a_up_edge_strength(s_texture_options.up_edge_now);
}

/* The cleanup the copy of the texture in cache slot k is made with, as its
 * format takes the ticks in use (nv2a_up_clean_of), into *c. */
static const Nv2aUpClean *up_clean(uint32_t k, Nv2aUpClean *c)
{
    nv2a_up_clean_of(s_texture_options.up_clean_now, nv2a_gl_tcache[k].format, c);
    return c;
}

static Nv2aUpSecond g_up_sec;   /* this second's work, for RECOMP_GL_UPSCALE_LOG */

static Nv2aUpSecond g_up3_sec;  /* this second's work, for RECOMP_GL_UPSCALE_LOG */

static Nv2aUpSecond g_upg_sec;  /* this second's work, for RECOMP_GL_UPSCALE_LOG */

/* Anisotropic filtering for a mipmapped texture: the level in use
 * (g_aniso_now, none unless asked for), and never less than the title
 * asked for itself (TEXTURE_CONTROL0's LOG_MAX_ANISO). With the chain, the
 * level is chosen for a surface's narrow side and up to that many samples are
 * taken along its long one: a road or a wall seen at a glancing angle stays
 * sharp instead of going to the blur of the level its long side needs. */
static uint8_t tex_aniso(const TexStage *t)
{
    int title = 1 << ((t->control0 >> 4) & 3);
    return (uint8_t)(s_texture_options.aniso_now > title ? s_texture_options.aniso_now : title);
}

static uint32_t upload_texture_inner(const TexStage *t);
/*
 * The texture for a stage whose address is a surface this backend renders
 * into, or 0 when it is not one.
 *
 * A linear texture is addressed in texels, and texel (x, y) of a texture
 * laid over a surface is pixel (x, y) of that surface -- so the scale that
 * normalises its coordinates is the surface's size, not the size the texture
 * was declared with. The two differ when a title samples part of a target.
 *
 * Sampling the surface that is being drawn into is a feedback loop GL leaves
 * undefined; the console reads whatever is there. The surface is copied
 * first and the copy is sampled.
 */
static int g_fb_copies;
uint32_t surface_texture_for(const TexStage *t, float *sx, float *sy, int *slot_out)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    const Nv2aGfx *gfx = nv2a_gl_device();
    const struct Nv2aSurfaces *targets = nv2a_surfaces();
    int i = surface_find(t->offset, t->width, t->height, 1);
    int linear;
    if (slot_out) *slot_out = i;
    if (i < 0) return 0;
    linear = !fmt_is_swz(t->color) && !fmt_is_dxt(t->color);
    *sx = linear ? 1.0f / (float)targets->slots[i].w : 1.0f;
    *sy = linear ? 1.0f / (float)targets->slots[i].h : 1.0f;
    if (i != targets->current) return gfx->target_texture(targets->slots[i].rt);
    if (g_fb_copies++ < 4)
        recomp_log_i(RL_INFO, GL, " draw %u samples surface %08X while drawing into it:"
                        " sampling a copy\n", regs->draws, targets->slots[i].offset);
    return gfx->target_snapshot(targets->slots[i].rt);
}

/* The cache slot upload_texture_inner's texture came from, for the bind
 * loop to note how the draw binds it (up_note); -1 for none. And how the
 * draw samples it (tex_sampler), which the bind loop binds it with. */
static int g_tex_slot = -1;
static Nv2aSampler g_tex_smp;

uint32_t upload_texture(const TexStage *t)
{
    uint32_t r; PROF_T0();
    nv2a_profile()->n_tex_lookup++;
    g_tex_slot = -1;
    r = upload_texture_inner(t);
    PROF_ADD(tex);
    return r;
}

/* Whether the resolution in use is above Default's 480 lines. */
int up_res_above(void)
{
    return gl_lines() > NV2A_SCALE_FRAME_H;
}

/* 2D upscaling's factor now: the row's, but none at Default. */
static int up_factor(void)
{
    return up_res_above() ? s_texture_options.up_now : 0;
}

/*
 * Over the picture (nv2a_upscale.h, Nv2aUpOver): each colour surface's state
 * this frame. An entry not used this frame is free; the title draws to five
 * surfaces in a frame, so a table this small is enough, and a surface it
 * can't hold is never over.
 */
#define UP_OVER_SURFS 8
static struct { uint32_t surf, frame; int used; Nv2aUpOver o; } g_up_ov[UP_OVER_SURFS];

static int up_over_at(uint32_t surf)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    int i, free_i = -1;
    for (i = 0; i < UP_OVER_SURFS; i++) {
        if (g_up_ov[i].used && g_up_ov[i].frame == regs->frames) {
            if (g_up_ov[i].surf == surf) return i;
        } else if (free_i < 0) {
            free_i = i;
        }
    }
    if (free_i < 0) return -1;
    g_up_ov[free_i].used = 1;
    g_up_ov[free_i].surf = surf;
    g_up_ov[free_i].frame = regs->frames;
    memset(&g_up_ov[free_i].o, 0, sizeof g_up_ov[free_i].o);
    return free_i;
}

/* do_clear, of colour and or depth, on the surface drawn to now. */
void up_over_clear(int colour, int depth)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    int i = up_over_at(regs->color_offset);
    if (i < 0) return;
    nv2a_up_over_clear(&g_up_ov[i].o, colour, depth);
}

/* A draw to the surface drawn to now: whether it is over the picture. */
int up_over_draw(void)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    int i = up_over_at(regs->color_offset);
    if (i < 0) return 0;
    return nv2a_up_over_draw(&g_up_ov[i].o, regs->depth_test != 0);
}

int up_log(void) { return sw_given(SW_RECOMP_GL_UPSCALE_LOG); }

/* How a texture's texels are laid out, as the rules read it. */
static int up_layout(int k)
{
    return fmt_is_dxt(nv2a_gl_tcache[k].format) ? NV2A_UP_DXT
         : fmt_is_swz(nv2a_gl_tcache[k].format) ? NV2A_UP_SWIZZLED : NV2A_UP_LINEAR;
}

/* The 3D rule's record of a binding of the texture in cache slot k, to a
 * stage of texture mode `mode`, alpha-only or not, through coordinates the
 * draw works out (`made`) or the mesh's own. */
static void up3_bind(Nv2aUp3Bind *b, int k, int screen, int over, int mode, int alpha_only,
                     int made)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    b->screen = screen;
    b->over = over;
    b->kept = !nv2a_wide_frame_sized(regs->clip_w, regs->clip_h);
    b->depth_test = regs->depth_test != 0;
    b->depth_write = regs->depth_mask != 0;
    b->mode = mode;
    b->w = nv2a_gl_tcache[k].w;
    b->h = nv2a_gl_tcache[k].h;
    b->levels = nv2a_gl_tcache[k].levels;
    b->layout = up_layout(k);
    b->bump = nv2a_gl_tcache[k].bias;
    b->alpha_only = alpha_only;
    b->taken_2d = nv2a_gl_tcache[k].up == UP_WANTED || nv2a_gl_tcache[k].up == UP_MADE
               || nv2a_gl_tcache[k].up == UP_FAILED;
    b->made = made;
}

static int up_blue_alpha(void);
static uint32_t sampler_key(const Nv2aSampler *s);
static void sampler_of_key(uint32_t key, Nv2aSampler *s);

/* A row took the texture in slot k at this draw: its copy is made with the
 * wrap and magnification this draw samples it with (copy_sampler). */
static void up_took(int k)
{
    nv2a_gl_tcache[k].sampling = sampler_key(&g_tex_smp);
}

/* A 3D census line (nv2a_up3_census_line), with whether the draw's combiner
 * uses blue-to-alpha. */
static void up3_say(int k, const Nv2aUp3Bind *b, int verdict)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    char line[240];
    Nv2aUp3Bind said = *b;
    said.blue_alpha = up_blue_alpha();
    nv2a_up3_census_line(line, sizeof line, nv2a_gl_tcache[k].offset, nv2a_gl_tcache[k].format, &said,
                         regs->xf_mode != NV2A_XF_MODE_FIXED, verdict);
    recomp_log_text(RL_INFO, UPSCALE, "%s", line);
}

/*
 * 2D upscaling (nv2a_upscale.h): a draw binding the texture in cache slot k,
 * screen-space or not (draw_screen_space), over the picture or not
 * (up_over_draw). The rule's verdict on the
 * binding, and the entry marked: taken, to have its copy made at the flip
 * (up_take); or, where the texture itself is what leaves it, never to be,
 * so that the world's textures are asked about once. A draw's reasons leave
 * the entry as it was, for a 2D draw to take it later. With
 * RECOMP_GL_UPSCALE_LOG, the census (nv2a_up_census_wants): the verdict on
 * each texture a 2D draw into the frame binds, and each the rule would take
 * that another draw binds into the frame with depth off, once an entry
 * each. Asked while either row is in use, as the 2D rule's verdict is what
 * leaves a texture to it rather than to 3D upscaling: one the 3D rule took
 * first is its no more, and a 3D copy already made is dropped at the flip
 * (up_take). Nothing is asked with both rows off and the census not logged.
 */
static void up2_note(int k, int screen, int over, int mode, int alpha_only, int made)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    Nv2aUpBind b;
    int v, said;
    if (!up_log() && !up_factor() && !s_texture_options.up3_now) return;
    if (nv2a_gl_tcache[k].up != UP_NONE && (!up_log() || (nv2a_gl_tcache[k].up_said & UP_SAID_VERDICT)))
        return;
    b.screen = screen;
    b.over = over;
    b.depth_test = regs->depth_test;
    b.depth_write = regs->depth_mask;
    b.into_frame = nv2a_wide_frame_sized(regs->clip_w, regs->clip_h);
    b.w = nv2a_gl_tcache[k].w;
    b.h = nv2a_gl_tcache[k].h;
    b.levels = nv2a_gl_tcache[k].levels;
    b.layout = up_layout(k);
    b.bump = nv2a_gl_tcache[k].bias;
    v = nv2a_up_rule(&b);
    if (nv2a_gl_tcache[k].up == UP_NONE) {
        if (v == NV2A_UP_TAKEN) {
            nv2a_gl_tcache[k].up = UP_WANTED;
            g_up_sec.taken++;
            up_took(k);
            if (nv2a_gl_tcache[k].up3 == UP_WANTED || nv2a_gl_tcache[k].up3 == UP_FAILED
             || nv2a_gl_tcache[k].up3 == UP_MADE) {
                if (up_log()) {
                    Nv2aUp3Bind b3;
                    up3_bind(&b3, k, screen, over, mode, alpha_only, made);
                    up3_say(k, &b3, NV2A_UP3_TAKEN_2D);
                }
                if (nv2a_gl_tcache[k].up3 != UP_MADE) nv2a_gl_tcache[k].up3 = UP_NEVER;
            }
        } else if (nv2a_up_of_texture(v)) {
            nv2a_gl_tcache[k].up = UP_NEVER;
        }
    }
    said = v == NV2A_UP_NOT_2D ? UP_SAID_NOT_2D : UP_SAID_VERDICT;
    if (up_log() && !(nv2a_gl_tcache[k].up_said & said) && nv2a_up_census_wants(&b, v)) {
        char line[192];
        nv2a_gl_tcache[k].up_said |= (uint8_t)said;
        nv2a_up_census_line(line, sizeof line, nv2a_gl_tcache[k].offset, nv2a_gl_tcache[k].format, &b,
                            regs->xf_mode != NV2A_XF_MODE_FIXED, v);
        recomp_log_text(RL_INFO, UPSCALE, "%s", line);
    }
}

/*
 * 3D upscaling (nv2a_upscale.h): the same binding, as the 3D rule reads it,
 * with its stage's texture mode and whether the stage reads it alpha-only.
 * Taken, to have its copy made at the flip (world_take); left for good where
 * the texture or how its stage samples it leaves it; a draw's reasons (a 2D
 * draw, the depth test off) leave the entry as it was. After the 2D rule,
 * whose taking a texture leaves it to 2D upscaling. With
 * RECOMP_GL_UPSCALE_LOG, the census (nv2a_up3_census_wants), once an entry:
 * the verdict on the texture, and a draw with depth off of one the rule
 * would take with it on.
 */
static void up3_note(int k, int screen, int over, int mode, int alpha_only, int made)
{
    Nv2aUp3Bind b;
    int v, said;
    if (!up_log() && !s_texture_options.up3_now) return;
    if (nv2a_gl_tcache[k].up3 != UP_NONE && (!up_log() || (nv2a_gl_tcache[k].up_said & UP_SAID_3D)))
        return;
    up3_bind(&b, k, screen, over, mode, alpha_only, made);
    v = nv2a_up3_rule(&b);
    if (nv2a_gl_tcache[k].up3 == UP_NONE) {
        if (v == NV2A_UP3_TAKEN) { nv2a_gl_tcache[k].up3 = UP_WANTED; g_up3_sec.taken++; up_took(k); }
        else if (nv2a_up3_of_texture(v)) nv2a_gl_tcache[k].up3 = UP_NEVER;
    }
    said = v == NV2A_UP3_NO_DEPTH ? UP_SAID_3D_DEPTH : UP_SAID_3D;
    if (up_log() && !(nv2a_gl_tcache[k].up_said & said) && nv2a_up3_census_wants(&b, v)) {
        nv2a_gl_tcache[k].up_said |= (uint8_t)said;
        up3_say(k, &b, v);
    }
}

/* Whether the draw's combiner writes a blue-to-alpha (nv2a_psh.c's
 * OUT_AB_BLUE and OUT_CD_BLUE: bits 19 and 18 of a stage's colour output,
 * to a register), as the graffiti's spray does. For the graffiti census. */
static int up_blue_alpha(void)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    int i;
    for (i = 0; i < (int)(regs->psh.control & 0xF) && i < NV2A_PSH_STAGES; i++) {
        uint32_t o = regs->psh.rgb_ocw[i];
        if ((((o >> 19) & 1) && ((o >> 4) & 0xF) != NV2A_PSH_REG_ZERO)
         || (((o >> 18) & 1) && (o & 0xF) != NV2A_PSH_REG_ZERO))
            return 1;
    }
    return 0;
}

static void upg_capture(uint32_t k);   /* below, with world_take */

/*
 * Graffiti upscaling (nv2a_upscale.h): the same binding, as the graffiti
 * rule reads it, which takes textures larger than any the 3D rule or the
 * 2D rule takes, so the three never take the same one; into a picture the
 * title keeps, a flat draw's too (the garage picker's preview). Taken, to
 * have its copy made at its first draw of a frame (upg_capture), or at the
 * flip (world_take); left for good where the texture or how its stage
 * samples it leaves it, a texture of the 3D rule's size among them; a
 * draw's reasons leave the entry as it was. With
 * RECOMP_GL_UPSCALE_LOG, the census (nv2a_upg_census_wants), once an
 * entry, with whether the draw's combiner uses blue-to-alpha.
 */
static void upg_note(int k, int screen, int over, int mode, int alpha_only, int made)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    Nv2aUp3Bind b;
    int v, said;
    if (!up_log() && !s_texture_options.upg_now) return;
    if (nv2a_gl_tcache[k].upg != UP_NONE && (!up_log() || (nv2a_gl_tcache[k].up_said & UP_SAID_G))) {
        upg_capture((uint32_t)k);
        return;
    }
    up3_bind(&b, k, screen, over, mode, alpha_only, made);
    v = nv2a_upg_rule(&b);
    if (nv2a_gl_tcache[k].upg == UP_NONE) {
        if (v == NV2A_UP3_TAKEN) { nv2a_gl_tcache[k].upg = UP_WANTED; g_upg_sec.taken++; up_took(k); }
        else if (nv2a_up3_of_texture(v)) nv2a_gl_tcache[k].upg = UP_NEVER;
    }
    /* A texture of the 3D rule's size is never in this census. */
    if (v == NV2A_UPG_NOT_GRAFFITI) nv2a_gl_tcache[k].up_said |= UP_SAID_G | UP_SAID_G_DEPTH;
    said = v == NV2A_UP3_NO_DEPTH ? UP_SAID_G_DEPTH : UP_SAID_G;
    if (up_log() && !(nv2a_gl_tcache[k].up_said & said) && nv2a_upg_census_wants(&b, v)) {
        char line[240];
        nv2a_gl_tcache[k].up_said |= (uint8_t)said;
        b.blue_alpha = up_blue_alpha();
        nv2a_upg_census_line(line, sizeof line, nv2a_gl_tcache[k].offset, nv2a_gl_tcache[k].format, &b,
                             regs->xf_mode != NV2A_XF_MODE_FIXED, v);
        recomp_log_text(RL_INFO, UPSCALE, "%s", line);
    }
    upg_capture((uint32_t)k);
}

/* A draw binding the texture in cache slot k (-1 for none) to a stage of
 * texture mode `mode`, alpha-only or not, through coordinates the draw
 * works out (`made`, the program's tex_made) or the mesh's own: the three
 * rules' notes. */
void up_note(int k, int screen, int over, int mode, int alpha_only, int made)
{
    if (k < 0) return;
    up2_note(k, screen, over, mode, alpha_only, made);
    up3_note(k, screen, over, mode, alpha_only, made);
    upg_note(k, screen, over, mode, alpha_only, made);
}

/* With RECOMP_GL_UPSCALE_LOG, once a texture: its copy, made with the wrap
 * and magnification of the draw that took it (copy_sampler), drawn by one
 * that wraps or magnifies it another way, which then samples a copy whose
 * edges, and kept alpha, were made for the other. The draw being made
 * binds the texture in slot k as g_tex_smp says. */
void up_other_way(int k)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    static const char *const wrap[3] = { "clamped", "repeated", "mirrored" };
    Nv2aSampler made;
    const Nv2aSampler *now = &g_tex_smp;
    if (up_log() <= 0 || k < 0 || !nv2a_gl_tcache[k].above || (nv2a_gl_tcache[k].up_said & UP_SAID_OTHER))
        return;
    sampler_of_key(nv2a_gl_tcache[k].sampling, &made);
    if (made.wrap_s == now->wrap_s && made.wrap_t == now->wrap_t
     && made.mag_linear == now->mag_linear)
        return;
    nv2a_gl_tcache[k].up_said |= UP_SAID_OTHER;
    recomp_log(RL_INFO, UPSCALE, " copy of %08X %ux%u drawn another way: made %s and %s, magnified %s; "
                    "drawn %s and %s, magnified %s, into %08X\n",
            nv2a_gl_tcache[k].offset, nv2a_gl_tcache[k].w, nv2a_gl_tcache[k].h,
            wrap[made.wrap_s % 3], wrap[made.wrap_t % 3], made.mag_linear ? "linearly" : "nearest",
            wrap[now->wrap_s % 3], wrap[now->wrap_t % 3], now->mag_linear ? "linearly" : "nearest",
            regs->color_offset);
}
/* The bytes a texture's decode reads from its base level. */
static uint32_t tex_bytes(uint32_t color, uint32_t w, uint32_t h)
{
    return fmt_is_dxt(color)
         ? ((w + 3) / 4) * ((h + 3) / 4) * d3d8_format_dxt_block_bytes(color)
         : w * h * (fmt_is_swz(color) ? linear_bpp(swz_to_linear(color)) : linear_bpp(color));
}
/* 2^32 over the golden ratio, xored into the sample of a texture uploaded as
 * a bump source (g_upload_bias_bg), so it differs from the plain upload's. */
#define TEX_SAMPLE_BIAS 0x9E3779B9u
/* The sparse sample a lookup compares: 64 of the bytes, cheap enough for
 * every lookup, and it catches a title that reuses one address for many
 * textures -- the case that matters most. */
static uint32_t tex_sample(uint32_t color, const uint8_t *src, uint32_t bytes, int bias)
{
    uint32_t step = bytes > 4096 ? bytes / 64 : 64, hash, i;
    /* RECOMP_GL_TEXHASH_FULL=1: hash every byte (slow; for testing
     * whether a texture the CPU rewrote in place is being served stale). */
    { const int full = sw_given(SW_RECOMP_GL_TEXHASH_FULL);
      if (full) step = 1; }
    hash = hash_mul32(color);
    for (i = 0; i < bytes && step; i += step)
        hash = hash * 31u + src[i];
    hash = hash * 31u + bytes;
    if (bias) hash ^= TEX_SAMPLE_BIAS;   /* a different upload */
    return hash;
}
/* Every byte a texture's decode reads -- row by row at the pitch for a linear
 * one -- hashed as the vertex cache hashes its sources. */
static uint32_t tex_content(uint32_t color, uint32_t height, uint32_t pitch,
                            const uint8_t *src, uint32_t bytes)
{
    int lin = !fmt_is_swz(color) && !fmt_is_dxt(color);
    uint32_t rows = lin ? height : 1, row = bytes / rows, i;
    uint64_t h = color;
    if (!(lin && pitch)) pitch = row;
    for (i = 0; i < rows; i++)
        h = vc_hash(src + (size_t)i * pitch, row, h);
    return (uint32_t)(h ^ (h >> 32));
}
/* Empty a slot but keep its place in the probe chains: a tombstone that
 * matches no lookup, and that the next upload probing past it fills. */
void tcache_drop(uint32_t k)
{
    GlProfile *profile = nv2a_profile();
    const Nv2aGfx *gfx = nv2a_gl_device();
    if (nv2a_gl_tcache[k].used && nv2a_gl_tcache[k].tex) {
        gfx->tex_free(nv2a_gl_tcache[k].tex);
        profile->tex_held--;
        profile->tex_held_bytes -= (unsigned long long)nv2a_gl_tcache[k].held;
    }
    nv2a_gl_tcache[k].tex = 0;
    nv2a_gl_tcache[k].offset = 0xFFFFFFFFu;
    nv2a_gl_tcache[k].hash = 0xFFFFFFFFu;
}
/* Once a frame: drop every texture whose memory the title has freed since
 * it was uploaded. JSRF's D3D frees a stage's textures when it leaves it
 * (MmFreeContiguousMemory), and nothing looks those entries up again: they
 * stayed on the GPU until the table was full, stage after stage. A texture
 * read from outside the contiguous window has no allocation to go by. */
void tcache_sweep(void)
{
    uint32_t k;
    for (k = 0; k < TEX_CACHE; k++)
        if (nv2a_gl_tcache[k].tex && nv2a_gl_tcache[k].serial
         && contig_serial(nv2a_gl_tcache[k].va) != nv2a_gl_tcache[k].serial)
            tcache_drop(k);
}
/* Once a frame, after the sweep: the whole content of the textures being
 * drawn, compared a few at a time.
 *
 * The sample misses a texture the title rewrites in place where those 64
 * bytes do not change: the graffiti picker loads each chosen design into its
 * one 1024x1024 source image (01808000), and the preview and the wall posters
 * kept the default. Comparing every texture in full at its first lookup of
 * each frame fixes that, and cost a Mac in 99th Street 0.6 ms a frame --
 * textures 3.6% of the wall time where they took 0.7% -- and two and a half
 * times the frames that missed their vblank. So the comparison runs here, at
 * most RECOMP_GL_TEXCHECK_KB of source a frame (1024; 0 turns it off) and
 * always one texture however large, in turn through the textures drawn this
 * frame or the last. One that no longer matches is dropped, and the next
 * lookup uploads what is there now: a rewrite shows a few frames later rather
 * than on the next.
 *
 * Only where the sample still matches: a different picture that the sample
 * does see is the lookup's to handle, and a title that puts two pictures
 * through one place in a frame keeps an entry for each. */
void tcache_verify(void)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    static uint32_t cursor;
    const char *e = sw_text(SW_RECOMP_GL_TEXCHECK_KB);
    long budget = (e ? atol(e) : 1024) * 1024L;
    uint64_t spent = 0;
    uint32_t n;
    if (budget < 0) budget = 0;
    if (!budget) return;
    for (n = 0; n < TEX_CACHE && spent < (uint64_t)budget; n++) {
        uint32_t k = cursor, bytes;
        const uint8_t *src;
        cursor = (cursor + 1) % TEX_CACHE;
        if (!nv2a_gl_tcache[k].tex || regs->flips - nv2a_gl_tcache[k].drawn > 1) continue;
        bytes = tex_bytes(nv2a_gl_tcache[k].format, nv2a_gl_tcache[k].w, nv2a_gl_tcache[k].h);
        src = nv2a_gl_guest(nv2a_gl_tcache[k].va);
        spent += bytes;
        if (tex_sample(nv2a_gl_tcache[k].format, src, bytes, nv2a_gl_tcache[k].bias) != nv2a_gl_tcache[k].hash)
            continue;
        nv2a_profile()->tex_verified += bytes;
        if (tex_content(nv2a_gl_tcache[k].format, nv2a_gl_tcache[k].h, nv2a_gl_tcache[k].pitch, src, bytes)
            != nv2a_gl_tcache[k].content) {
            tcache_drop(k);
            nv2a_profile()->n_tex_rewritten++;
        }
    }
}

/* How a texture is sampled, from its stage's registers: filtering and
 * wrapping, for `nlev` levels of the title's chain (tex_title_levels). */
/* RECOMP_GL_MIPMAP=1: a chain the device makes for every texture without
 * one of the title's (tex_sampler, tex_chain), to compare. */
static int tex_want_mips(void)
{
    return sw_int(SW_RECOMP_GL_MIPMAP);
}

static void tex_sampler(const TexStage *t, uint32_t nlev, Nv2aSampler *out)
{
    Nv2aSampler smp;
    /*
     * Filtering, as the title asked for it.
     *
     * NV097_SET_TEXTURE_FILTER was being read into t->filter and then
     * ignored: every texture in the game got LINEAR/LINEAR and no mipmaps at
     * all. That is wrong in both directions. A title that asks for point
     * sampling -- interface art, palettised sprites, anything whose texels
     * are meant to be square -- got it blurred; and a title that asks for a
     * mipmapped minification filter, which this one does for most of the
     * city, got none, so every surface at a distance sampled its full-size
     * texture at one texel per several pixels and aliased.
     *
     * The aliasing gets worse the better the rest of the renderer gets. At
     * 640x480 it is a shimmer; at the 2560x1920 the launcher now uses, the
     * same surfaces are being minified four times as hard and it is the most
     * obvious thing left in a still frame.
     *
     * The chain is generated rather than decoded from the title's own levels.
     * The console supplies its mipmaps in the texture and this reads only
     * level zero, so glGenerateMipmap is not what the hardware sampled -- it
     * is a box filter over the same image. For a title's own artist-authored
     * chain the difference is visible in principle and small in practice, and
     * it costs one call at upload against decoding a swizzled, DXT-compressed
     * chain per level. Worth revisiting; not worth blocking the fix on.
     */
    {
        uint32_t minf = (t->filter >> 16) & 0xF;
        uint32_t magf = (t->filter >> 24) & 0xF;
        int want_mips = tex_want_mips();

        /* A generated chain is not the title's chain, and on this title's art
         * that difference is not small.
         *
         * The reasoning above was that a box filter over level zero is close
         * enough to an artist's chain to be worth having. On a photograph it
         * would be. This title's textures are mostly ATLASES -- many small
         * pieces packed into one image, addressed by uv rectangle -- and a box
         * filter does not know where the seams are. Every level mixes
         * neighbouring pieces into each other, and by the third level a sign
         * is carrying its neighbour's colour. Trilinear then blends toward
         * those levels for anything not filling the screen, so the whole
         * world goes soft and slightly wrong at once. The first player to
         * see it called it straight away: worse than before.
         *
         * The console had the real chain sitting in the texture. Until this
         * decodes it -- swizzled and DXT-compressed, per level -- the honest
         * thing is to sample level zero, which is what the port did for
         * months and what nobody complained about. The half of the fix that
         * was a real bug stays: the title asks for NEAREST on art that must
         * not be blurred, and for mirrored wrap, and was getting neither.
         *
         * So a mipmapped mode is honoured as its base filter -- 3 and 5 are
         * the NEAREST pair, 4 and 6 the LINEAR pair -- and no chain is
         * invented. RECOMP_GL_MIPMAP=1 puts the generated chain back for
         * anyone who wants to compare.
         *
         * The title's own chain is decoded now (tex_title_levels), and a
         * texture that has one is sampled as the title asked, mipmaps,
         * trilinear and all, with anisotropic filtering (tex_aniso). One
         * without a chain is still sampled at its base level.
         */
        memset(&smp, 0, sizeof smp);
        if (minf >= 3 && minf <= 6) {
            if (nlev > 1 || want_mips) {
                /* 3 and 5 sample nearest within a level, 4 and 6 linear;
                 * 3 and 4 take the nearest level, 5 and 6 blend two. */
                smp.min_linear = (minf == 4 || minf == 6);
                smp.mip = (minf == 3 || minf == 4) ? 1 : 2;
                /* The title's levels, in rgba after the base; none (0)
                 * asks the device to make a chain itself. */
                smp.levels = (uint8_t)(nlev > 1 ? nlev : 0);
                /* Anisotropy only makes sense alongside a chain, and it was
                 * the other half of what made distant surfaces look smeared
                 * rather than sharp. It goes with the chain. */
                smp.aniso = tex_aniso(t);
            } else {
                smp.min_linear = !(minf == 3 || minf == 5);
            }
        } else {
            smp.min_linear = (minf != 1);
        }
        smp.mag_linear = (magf != 1);
    }
    /* Wrap. Mode 1 is repeat, 2 mirrors, 4 uses the border colour and 3 and 5
     * clamp; everything that was not 1 used to clamp, so a mirrored texture
     * came out as its left half stretched across the whole surface. Fixing
     * that was the point and it stays fixed.
     *
     * Mode 4 goes back to clamping, though, and for the same reason the
     * invented mipmaps had to go: it needs a border colour this does not
     * read yet. NV097_SET_TEXTURE_BORDER_COLOR is not decoded anywhere here,
     * so asking GL for CLAMP_TO_BORDER asks for GL's default border, which
     * is transparent black -- and a texture atlas sampled a hair outside its
     * rectangle then returns black instead of the neighbouring texel. That
     * is a thin dark line along every seam in the world, which is exactly
     * what the player saw appear. Clamping is wrong in the same small way it was
     * wrong before, and wrong invisibly rather than wrong in black. */
    /* 0 clamp, 1 repeat, 2 mirrored repeat -- in the device's terms. */
    { static const uint8_t wrap_of[8] = { 0, 1, 2, 0, 0, 0, 0, 0 };
      smp.wrap_s = wrap_of[t->addr & 7u];
      smp.wrap_t = wrap_of[(t->addr >> 8) & 7u]; }
    *out = smp;
}

/*
 * The sampler as one number, as an entry keeps it: the way its copies are
 * made (copy_sampler), and for the census to tell two ways apart.
 *
 * How a texture is sampled is each draw's, bound beside it (the device's
 * texture()), as each of the console's stages has its own filters and wrap.
 * It was once part of the texture: a device texture was made with its
 * sampling and kept it, and the cache first found a texture by where it was
 * and what it looked like alone, so whichever draw uploaded it first fixed
 * its wrapping and filtering for every draw after it. The characters are
 * shaded through one shared texture of tone ramps -- a coordinate from the
 * light on the surface picks the tone -- which some of their materials
 * address clamped and some wrapped, so a face or an arm came out in another
 * material's tones. The sampling then became part of what a texture was in
 * the cache, and one picture sampled two ways was held, and upscaled, twice:
 * the garage's graffiti sheet, drawn into the picker's picture and into its
 * preview, took two of the three graffiti copies there. Now each draw's own
 * sampling goes with its binding, and the picture is held once.
 */
static uint32_t sampler_key(const Nv2aSampler *s)
{
    return (uint32_t)s->min_linear | (uint32_t)s->mag_linear << 1 | (uint32_t)(s->mip & 3) << 2
         | (uint32_t)(s->wrap_s & 3) << 4 | (uint32_t)(s->wrap_t & 3) << 6 | (uint32_t)s->aniso << 8
         | (uint32_t)s->levels << 16;
}

/* The sampler a key was made from (sampler_key), as the entry keeps it. */
static void sampler_of_key(uint32_t key, Nv2aSampler *s)
{
    s->min_linear = (uint8_t)(key & 1);
    s->mag_linear = (uint8_t)(key >> 1 & 1);
    s->mip = (uint8_t)(key >> 2 & 3);
    s->wrap_s = (uint8_t)(key >> 4 & 3);
    s->wrap_t = (uint8_t)(key >> 6 & 3);
    s->aniso = (uint8_t)(key >> 8 & 0xFF);
    s->levels = (uint8_t)(key >> 16 & 0xFF);
}

/* The chain a texture with nlev of the title's levels holds, into c's mip
 * and levels, as tex_new takes them: the title's own where it has one, or
 * with RECOMP_GL_MIPMAP one the device makes; else level 0 alone. The
 * picture's, whichever way its draws sample it. */
static void tex_chain(uint32_t nlev, Nv2aSampler *c)
{
    c->mip = (uint8_t)(nlev > 1 || tex_want_mips() ? 2 : 0);
    c->levels = (uint8_t)(nlev > 1 ? nlev : 0);
}

/* The sampler a copy of the texture in slot k is made with (tex_upscale):
 * the wrap Super-xBR reads its neighbours at and the magnification the
 * game's alpha is kept by, of the draw that took it for a row (its
 * `sampling`, up_took), over the chain the texture holds. Every
 * draw then samples the copy its own way. */
static void copy_sampler(uint32_t k, Nv2aSampler *s)
{
    sampler_of_key(nv2a_gl_tcache[k].sampling, s);
    tex_chain(nv2a_gl_tcache[k].levels, s);
    s->above = 0;
}

/* A copy at factor f's levels above the game's size (Nv2aSampler's
 * `above`): 1 at 2x, 2 at 4x, 3 at 8x. */
static uint8_t copy_above(int f)
{
    return (uint8_t)(f >= 8 ? 3 : f >= 4 ? 2 : 1);
}

/* At the flip: a level of anisotropy asked for since the last one, which
 * every draw of a mipmapped texture samples with from now on (tex_aniso):
 * how a texture is sampled is the draw's, so nothing is made again. */
void aniso_take(void)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    int want = s_texture_options.aniso_want, was = s_texture_options.aniso_now;
    if (want == was) return;
    s_texture_options.aniso_now = want;
    recomp_log_i(RL_INFO, GL, " anisotropic filtering: %dx from present %u (was %dx), at every draw\n",
            want, regs->flips, was);
}

/* An entry's part in the 3D row or, with `graffiti`, the graffiti row. */
static uint8_t *world_of(uint32_t k, int graffiti)
{
    return graffiti ? &nv2a_gl_tcache[k].upg : &nv2a_gl_tcache[k].up3;
}

/* The copy of the texture in slot k at *factor, or at the largest smaller
 * one the device makes (tex_upscale refuses a side past its own largest);
 * 0 for none. *factor is then the one made. */
static uint32_t world_copy(uint32_t k, int *factor, const Nv2aSampler *smp)
{
    const Nv2aGfx *gfx = nv2a_gl_device();
    Nv2aUpClean c;
    uint32_t copy;
    if (!gfx->tex_upscale) return 0;
    for (;;) {
        copy = gfx->tex_upscale(nv2a_gl_tcache[k].tex, nv2a_gl_tcache[k].w, nv2a_gl_tcache[k].h, *factor, 1,
                              up_weight(), up_edge(), up_clean(k, &c), smp);
        if (copy || *factor <= 2) return copy;
        *factor /= 2;
    }
}

/*
 * At the flip, after the 2D copies: 3D upscaling's, then graffiti
 * upscaling's, with what is left of the flip's budget of texels (the first
 * copy of a flip made however large, as for 2D), each of a texture the
 * row's rule took (up3_note, upg_note) that was drawn in the frame just
 * shown or the one before it and uploaded before the frame just shown, so
 * one the title rewrites every frame, which is uploaded again each time, is
 * never copied. Frames, not flips: a flip ends each of the title's render
 * passes, and the garage's graffiti picker ends seven a frame; counted in
 * flips, a texture drawn early in such a frame was never recent enough, and
 * the picker and the garage behind it kept the game's own. The copy keeps
 * the game's alpha and its own chain under the new levels (tex_upscale), at
 * most the row's longest side (nv2a_up3_factor: at 8x, a 512 texture's 3D
 * copy is 4x; nv2a_upg_factor), and at a smaller factor where the device
 * can't make it at that one (past its largest side). The bytes each row's
 * copies hold stay under the row's cap, NV2A_UP3_HELD_MAX or
 * NV2A_UPG_HELD_MAX (nv2a_up3_room): to make room, the row's copies not
 * drawn for two seconds are dropped, the longest idle first, made again as
 * the game's own at their next draw; when that isn't enough, the texture
 * waits and the game's own is drawn. What the flip spent, from `spent`.
 */
static Nv2aUp3Held g_up3_held[TEX_CACHE];   /* a row's copies held, a flip's */
static uint32_t    g_up3_held_at[TEX_CACHE];/* ... and their slots */
static int         g_up3_drop[TEX_CACHE];

/* The row's copies held, as the cap weighs them: into g_up3_held, their
 * slots into g_up3_held_at; how many, their bytes into *held. */
static int world_held(int graffiti, uint64_t *held)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    uint32_t j;
    int n = 0;
    *held = 0;
    for (j = 0; j < TEX_CACHE; j++) {
        if (!nv2a_gl_tcache[j].tex || *world_of(j, graffiti) != UP_MADE) continue;
        g_up3_held[n].bytes = nv2a_gl_tcache[j].held;
        g_up3_held[n].idle = regs->frames - nv2a_gl_tcache[j].seen;
        g_up3_held_at[n++] = j;
        *held += nv2a_gl_tcache[j].held;
    }
    return n;
}

/* Entry k's copy for the row, at factor *ft (lowered where the device took
 * only a smaller one), room having been found for it among the *n copies
 * held with the r drops in g_up3_drop (nv2a_up3_room): those dropped, the
 * copy in the entry, and the copies held and *held brought up to date. The
 * texels made, or 0 where the device couldn't make it (UP_FAILED). */
static uint64_t world_make(uint32_t k, int graffiti, int *ft, const Nv2aSampler *smp, int r,
                           int *n, uint64_t *held)
{
    GlProfile *profile = nv2a_profile();
    const Nv2aGfx *gfx = nv2a_gl_device();
    Nv2aUpSecond *sec = graffiti ? &g_upg_sec : &g_up3_sec;
    uint64_t texels, bytes;
    uint32_t copy = world_copy(k, ft, smp);
    int i;
    if (!copy) {
        *world_of(k, graffiti) = UP_FAILED;
        sec->failed++;
        return 0;
    }
    /* Made at a smaller factor, if the device took only that: fewer
     * bytes, which fit where the first did. */
    texels = nv2a_up_texels(nv2a_gl_tcache[k].w, nv2a_gl_tcache[k].h, *ft);
    bytes = nv2a_up_bytes(nv2a_gl_tcache[k].w, nv2a_gl_tcache[k].h, *ft, smp->mip != 0, smp->levels);
    for (i = 0; i < r; i++) {
        int d = g_up3_drop[i];
        tcache_drop(g_up3_held_at[d]);
        *held -= g_up3_held[d].bytes;
        g_up3_held[d].bytes = 0;
        g_up3_held[d].idle = 0;
        sec->dropped++;
    }
    gfx->tex_free(nv2a_gl_tcache[k].tex);
    profile->tex_held_bytes -= (unsigned long long)nv2a_gl_tcache[k].held;
    profile->tex_held_bytes += (unsigned long long)bytes;
    nv2a_gl_tcache[k].tex = copy;
    nv2a_gl_tcache[k].held = (size_t)bytes;
    nv2a_gl_tcache[k].above = copy_above(*ft);
    prompts_copy(k, *ft);
    *world_of(k, graffiti) = UP_MADE;
    g_up3_held[*n].bytes = bytes;
    g_up3_held[*n].idle = 0;
    g_up3_held_at[(*n)++] = k;
    *held += bytes;
    sec->made++;
    sec->texels += texels;
    return texels;
}

static uint64_t world_take(int graffiti, uint64_t spent)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    uint64_t held = 0, waits = UINT64_MAX;  /* waits: the least that found no room */
    uint64_t cap = graffiti ? NV2A_UPG_HELD_MAX : NV2A_UP3_HELD_MAX;
    uint32_t k;
    int f = graffiti ? s_texture_options.upg_now : s_texture_options.up3_now, n = -1, r;
    for (k = 0; f && k < TEX_CACHE; k++) {
        Nv2aSampler smp;
        uint64_t texels, bytes;
        int ft;                 /* this texture's factor (nv2a_up3_factor, nv2a_upg_factor) */
        /* regs->frames already counts the frame just shown: what it drew is 1
         * behind, what the one before drew 2. */
        if (*world_of(k, graffiti) != UP_WANTED || !nv2a_gl_tcache[k].tex
         || regs->frames - nv2a_gl_tcache[k].seen > 2 || regs->frames - nv2a_gl_tcache[k].born < 2)
            continue;
        ft = graffiti ? nv2a_upg_factor(nv2a_gl_tcache[k].w, nv2a_gl_tcache[k].h, f)
                      : nv2a_up3_factor(nv2a_gl_tcache[k].w, nv2a_gl_tcache[k].h, f);
        if (!ft) continue;
        texels = nv2a_up_texels(nv2a_gl_tcache[k].w, nv2a_gl_tcache[k].h, ft);
        if (spent && spent + texels > NV2A_UP_TEXELS_A_FLIP) continue;
        copy_sampler(k, &smp);
        bytes = nv2a_up_bytes(nv2a_gl_tcache[k].w, nv2a_gl_tcache[k].h, ft, smp.mip != 0, smp.levels);
        if (bytes >= waits) continue;
        /* The row's copies held, once a flip, when there is one to make. */
        if (n < 0) n = world_held(graffiti, &held);
        r = nv2a_up3_room(g_up3_held, n, held, bytes, cap, g_up3_drop);
        if (r < 0) { waits = bytes; continue; }
        spent += world_make(k, graffiti, &ft, &smp, r, &n, &held);
    }
    return spent;
}

/*
 * A draw into a picture the title keeps keeps what it samples there: the
 * character select draws its tags once into a picture of its own, on screen
 * from then on, so a copy made at a later flip (world_take) comes too late
 * for it. A graffiti texture taken and waiting has its copy made at its
 * first draw of a frame, wherever it is drawn, whatever the flip's budget
 * and however new the texture: a pause as a menu opens or changes design,
 * rather than its picture left at the game's own size. Under the cap as at
 * the flip; with no room, it waits for the flip, and is tried at a draw
 * again the next frame. Not for a texture at an address that had one within
 * the last frame: one the title rewrites every frame, uploaded again each
 * time, is left to the flip, which never copies it.
 */
static void upg_capture(uint32_t k)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    static uint32_t last_at = 0xFFFFFFFFu, last_frame;
    Nv2aSampler smp;
    uint64_t held, made;
    int ft, n, r;
    if (nv2a_gl_tcache[k].upg != UP_WANTED || !s_texture_options.upg_now || !nv2a_gl_tcache[k].tex
     || nv2a_gl_tcache[k].asked == regs->frames + 1u)
        return;
    nv2a_gl_tcache[k].asked = regs->frames + 1u;
    if (nv2a_gl_tcache[k].offset == last_at && regs->frames - last_frame < 2) {
        last_frame = regs->frames;
        return;
    }
    ft = nv2a_upg_factor(nv2a_gl_tcache[k].w, nv2a_gl_tcache[k].h, s_texture_options.upg_now);
    if (!ft) return;
    copy_sampler(k, &smp);
    n = world_held(1, &held);
    r = nv2a_up3_room(g_up3_held, n, held,
                      nv2a_up_bytes(nv2a_gl_tcache[k].w, nv2a_gl_tcache[k].h, ft, smp.mip != 0, smp.levels),
                      NV2A_UPG_HELD_MAX, g_up3_drop);
    if (r < 0) return;
    last_at = nv2a_gl_tcache[k].offset;
    last_frame = regs->frames;
    made = world_make(k, 1, &ft, &smp, r, &n, &held);
    if (up_log() > 0)
        recomp_log(RL_INFO, UPSCALE, " graffiti copy %s at the draw: %08X %ux%u at %dx, for a draw "
                        "into %08X, %ux%u\n", made ? "made" : "failed", nv2a_gl_tcache[k].offset,
                nv2a_gl_tcache[k].w, nv2a_gl_tcache[k].h, ft, regs->color_offset, (unsigned)regs->clip_w,
                (unsigned)regs->clip_h);
}

/*
 * With RECOMP_GL_UPSCALE_LOG, the larger pictures a frame draws from: each
 * texture of more than NV2A_UP_SIDE_MAX a side a draw binds, with its
 * graffiti copy's state then, and each surface a draw samples, with the
 * surface drawn into and the pass of the frame (a flip ends each), once a
 * pair a frame. Written at the frame's end (up_take) when it differs from
 * the last one written, at most once a second: which picture the garage's
 * graffiti picker shows a design from, and whether that is drawn every
 * frame.
 */
#define UP_SEEN_MAX 16
static struct {
    uint32_t what, into;
    uint32_t w, h, pass;
    int surface, state;
} g_up_seen[UP_SEEN_MAX];
static int g_up_seen_n, g_up_seen_more;
static uint32_t g_up_seen_base;     /* Pass count at the last frame's end */

void up_seen(uint32_t what, uint32_t w, uint32_t h, int surface, int state)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    int i;
    for (i = 0; i < g_up_seen_n; i++)
        if (g_up_seen[i].what == what && g_up_seen[i].into == regs->color_offset
         && g_up_seen[i].surface == surface)
            return;
    if (g_up_seen_n == UP_SEEN_MAX) { g_up_seen_more = 1; return; }
    g_up_seen[i].what = what;
    g_up_seen[i].into = regs->color_offset;
    g_up_seen[i].w = w;
    g_up_seen[i].h = h;
    g_up_seen[i].pass = regs->flips - g_up_seen_base;
    g_up_seen[i].surface = surface;
    g_up_seen[i].state = state;
    g_up_seen_n++;
}

/* Appends to a line of n bytes at *o, as far as it goes. */
static void up_put(char *line, size_t n, size_t *o, const char *fmt, ...)
{
    va_list ap;
    int k;
    if (*o + 1 >= n) return;
    va_start(ap, fmt);
    k = vsnprintf(line + *o, n - *o, fmt, ap);
    va_end(ap);
    if (k > 0) *o += (size_t)k < n - *o ? (size_t)k : n - *o - 1;
}

static void up_seen_frame(void)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    static const char *const state[] = { "not taken", "waiting", "left", "made", "failed" };
    static char last[1024];
    static double t;
    char line[1024];
    size_t o = 0;
    int i;
    if (up_log() > 0 && g_up_seen_n) {
        up_put(line, sizeof line, &o, "[" RL_TAG_UPSCALE "] larger pictures drawn this frame, of %u "
               "passes:", regs->flips - g_up_seen_base);
        for (i = 0; i < g_up_seen_n; i++) {
            if (g_up_seen[i].surface)
                up_put(line, sizeof line, &o, "%s surface %08X %ux%u", i ? ";" : "",
                       g_up_seen[i].what, g_up_seen[i].w, g_up_seen[i].h);
            else
                up_put(line, sizeof line, &o, "%s %08X %ux%u (graffiti %s)", i ? ";" : "",
                       g_up_seen[i].what, g_up_seen[i].w, g_up_seen[i].h,
                       g_up_seen[i].state >= 0 && g_up_seen[i].state < 5
                       ? state[g_up_seen[i].state] : "?");
            up_put(line, sizeof line, &o, " into %08X in pass %u", g_up_seen[i].into,
                   g_up_seen[i].pass);
        }
        up_put(line, sizeof line, &o, "%s\n", g_up_seen_more ? "; and more" : "");
        if (strcmp(line, last) && mono_now() - t >= 1.0) {
            recomp_log_text(RL_INFO, UPSCALE, "%s", line);
            memcpy(last, line, sizeof last);
            t = mono_now();
        }
    }
    g_up_seen_n = g_up_seen_more = 0;
    g_up_seen_base = regs->flips;
}

/* With RECOMP_GL_UPSCALE_LOG, a row's textures waiting for a copy, up to
 * four, with the frames since each was last drawn and since it was
 * uploaded: one drawn more than two frames ago waits to be drawn again, one
 * uploaded in the frame just shown for the next. At most one line every
 * five seconds a row. */
static void up_waiting_line(int graffiti)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    static double t[2];
    char line[512];
    size_t o = 0;
    uint32_t k;
    int n = 0, more = 0;
    if (mono_now() - t[graffiti] < 5.0) return;
    t[graffiti] = mono_now();
    up_put(line, sizeof line, &o, "[" RL_TAG_UPSCALE "] %s waiting:", graffiti ? "graffiti" : "3D");
    for (k = 0; k < TEX_CACHE; k++) {
        if (!nv2a_gl_tcache[k].tex || *world_of(k, graffiti) != UP_WANTED) continue;
        if (n == 4) { more++; continue; }
        up_put(line, sizeof line, &o, "%s %08X %ux%u drawn %u frames ago, uploaded %u ago",
               n ? ";" : "", nv2a_gl_tcache[k].offset, nv2a_gl_tcache[k].w, nv2a_gl_tcache[k].h,
               regs->frames - nv2a_gl_tcache[k].seen, regs->frames - nv2a_gl_tcache[k].born);
        n++;
    }
    if (more) up_put(line, sizeof line, &o, "; and %d more", more);
    up_put(line, sizeof line, &o, "\n");
    recomp_log_text(RL_INFO, UPSCALE, "%s", line);
}

/* Drops every texture with a copy of any row's, to be the game's own again
 * and copied anew at its next draw; how many. */
static uint32_t up_drop_copies(void)
{
    uint32_t k, n = 0;
    for (k = 0; k < TEX_CACHE; k++)
        if (nv2a_gl_tcache[k].tex && (nv2a_gl_tcache[k].up == UP_MADE || nv2a_gl_tcache[k].up3 == UP_MADE
                                || nv2a_gl_tcache[k].upg == UP_MADE)) {
            tcache_drop(k);
            n++;
        }
    return n;
}

/*
 * At the flip, after aniso_take: the upscaling rows, if they changed, and
 * the copies of the textures waiting for one (nv2a_upscale.h).
 *
 * A change of a row drops every texture with a copy of its own, made again
 * at its next draw as the game's own or a new copy, as aniso_take does; one
 * the device couldn't copy is tried again. A change of sharpness, edge
 * strength or cleanup drops every texture with a copy of any row's
 * (up_drop_copies).
 * Then each texture the 2D rule took that was drawn this frame or the last
 * gets its copy, while the flip's budget of texels lasts
 * (NV2A_UP_TEXELS_A_FLIP, and always one): the game's texture is freed and
 * the copy takes its place, sampled the same way; one with a 3D copy, made
 * before a 2D draw bound it, is dropped instead, to be the game's own again
 * and then the 2D rule's. Then the 3D copies and the graffiti copies
 * (world_take), with what is left of the budget. At the flip, so no draw is
 * still using what is freed, and the next frame draws the copy.
 * With RECOMP_GL_UPSCALE_LOG, a summary line a second for each row while
 * anything is happening, and the frame's larger pictures (up_seen_frame).
 */
void up_take(void)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    const Nv2aGfx *gfx = nv2a_gl_device();
    static double t0;
    uint64_t spent = 0;
    uint32_t k;
    int f;
    up_seen_frame();
    /* The row changed, or the resolution went to Default or above it: the
     * copies made go, to be made again at the factor up_factor gives. */
    if (s_texture_options.up_want != s_texture_options.up_now || up_res_above() != s_texture_options.up_above) {
        uint32_t n = 0;
        int was = s_texture_options.up_now;
        s_texture_options.up_now = s_texture_options.up_want;
        s_texture_options.up_above = up_res_above();
        for (k = 0; k < TEX_CACHE; k++) {
            if (nv2a_gl_tcache[k].tex && nv2a_gl_tcache[k].up == UP_MADE) { tcache_drop(k); n++; }
            else if (nv2a_gl_tcache[k].up == UP_FAILED) nv2a_gl_tcache[k].up = UP_WANTED;
        }
        if (was != s_texture_options.up_now)
            recomp_log_i(RL_INFO, GL, " 2D upscaling: %dx from present %u (was %dx; 0 is off), "
                    "%u textures made again\n", s_texture_options.up_now, regs->flips, was, n);
        else if (s_texture_options.up_now)
            recomp_log_i(RL_INFO, GL, " 2D upscaling: %s from present %u, for the resolution; "
                    "%u textures made again\n", s_texture_options.up_above ? "made again" : "none made at Default",
                    regs->flips, n);
    }
    if (s_texture_options.up3_want != s_texture_options.up3_now) {
        uint32_t n = 0;
        int was = s_texture_options.up3_now;
        s_texture_options.up3_now = s_texture_options.up3_want;
        for (k = 0; k < TEX_CACHE; k++) {
            if (nv2a_gl_tcache[k].tex && nv2a_gl_tcache[k].up3 == UP_MADE) { tcache_drop(k); n++; }
            else if (nv2a_gl_tcache[k].up3 == UP_FAILED) nv2a_gl_tcache[k].up3 = UP_WANTED;
        }
        recomp_log_i(RL_INFO, GL, " 3D upscaling: %dx from present %u (was %dx; 0 is off), "
                "%u textures made again\n", s_texture_options.up3_now, regs->flips, was, n);
    }
    if (s_texture_options.upg_want != s_texture_options.upg_now) {
        uint32_t n = 0;
        int was = s_texture_options.upg_now;
        s_texture_options.upg_now = s_texture_options.upg_want;
        for (k = 0; k < TEX_CACHE; k++) {
            if (nv2a_gl_tcache[k].tex && nv2a_gl_tcache[k].upg == UP_MADE) { tcache_drop(k); n++; }
            else if (nv2a_gl_tcache[k].upg == UP_FAILED) nv2a_gl_tcache[k].upg = UP_WANTED;
        }
        recomp_log_i(RL_INFO, GL, " graffiti upscaling: %dx from present %u (was %dx; 0 is off), "
                "%u textures made again\n", s_texture_options.upg_now, regs->flips, was, n);
    }
    if (s_texture_options.up_sharp_want != s_texture_options.up_sharp_now) {
        int was = s_texture_options.up_sharp_now;
        uint32_t n;
        s_texture_options.up_sharp_now = nv2a_up_sharp(s_texture_options.up_sharp_want);
        n = up_drop_copies();
        recomp_log_i(RL_INFO, GL, " upscale sharpness: %s from present %u (was %s; weight %.1f), "
                "%u textures made again\n", nv2a_up_sharp_names[s_texture_options.up_sharp_now], regs->flips,
                nv2a_up_sharp_names[was], (double)up_weight(), n);
    }
    if (s_texture_options.up_edge_want != s_texture_options.up_edge_now) {
        int was = s_texture_options.up_edge_now;
        uint32_t n;
        s_texture_options.up_edge_now = nv2a_up_edge(s_texture_options.up_edge_want);
        n = up_drop_copies();
        recomp_log_i(RL_INFO, GL, " upscale edge strength: %s from present %u (was %s; strength %.1f), "
                "%u textures made again\n", nv2a_up_edge_names[s_texture_options.up_edge_now], regs->flips,
                nv2a_up_edge_names[was], (double)up_edge(), n);
    }
    if (s_texture_options.up_clean_want != s_texture_options.up_clean_now) {
        unsigned was = s_texture_options.up_clean_now;
        uint32_t n;
        s_texture_options.up_clean_now = s_texture_options.up_clean_want;
        n = up_drop_copies();
        recomp_log_i(RL_INFO, GL, " upscale cleanup: %s from present %u (was %s), %u textures made again\n",
                nv2a_up_clean_said(s_texture_options.up_clean_now), regs->flips, nv2a_up_clean_said(was), n);
    }
    f = up_factor();
    for (k = 0; f && k < TEX_CACHE; k++) {
        Nv2aSampler smp;
        Nv2aUpClean c;
        uint64_t texels, bytes;
        uint32_t copy;
        if (nv2a_gl_tcache[k].up != UP_WANTED || !nv2a_gl_tcache[k].tex || regs->flips - nv2a_gl_tcache[k].drawn > 1)
            continue;
        if (nv2a_gl_tcache[k].up3 == UP_MADE) { tcache_drop(k); continue; }
        texels = nv2a_up_texels(nv2a_gl_tcache[k].w, nv2a_gl_tcache[k].h, f);
        if (spent && spent + texels > NV2A_UP_TEXELS_A_FLIP) continue;
        copy_sampler(k, &smp);
        copy = gfx->tex_upscale ? gfx->tex_upscale(nv2a_gl_tcache[k].tex, nv2a_gl_tcache[k].w, nv2a_gl_tcache[k].h, f, 0,
                                               up_weight(), up_edge(), up_clean(k, &c), &smp) : 0;
        if (!copy) {
            nv2a_gl_tcache[k].up = UP_FAILED;
            g_up_sec.failed++;
            continue;
        }
        bytes = nv2a_up_bytes(nv2a_gl_tcache[k].w, nv2a_gl_tcache[k].h, f, smp.mip != 0, smp.levels);
        gfx->tex_free(nv2a_gl_tcache[k].tex);
        nv2a_profile()->tex_held_bytes -= (unsigned long long)nv2a_gl_tcache[k].held;
        nv2a_profile()->tex_held_bytes += (unsigned long long)bytes;
        nv2a_gl_tcache[k].tex = copy;
        nv2a_gl_tcache[k].held = (size_t)bytes;
        nv2a_gl_tcache[k].above = copy_above(f);
        prompts_copy(k, f);
        nv2a_gl_tcache[k].up = UP_MADE;
        spent += texels;
        g_up_sec.made++;
        g_up_sec.texels += texels;
    }
    spent = world_take(0, spent);
    world_take(1, spent);
    if (up_log() > 0 && mono_now() - t0 >= 1.0) {
        char line[224];
        t0 = mono_now();
        g_up_sec.factor = f;
        g_up_sec.waiting = g_up_sec.held = 0;
        g_up_sec.held_bytes = 0;
        g_up3_sec.factor = s_texture_options.up3_now;
        g_up3_sec.waiting = g_up3_sec.held = 0;
        g_up3_sec.held_bytes = 0;
        g_upg_sec.factor = s_texture_options.upg_now;
        g_upg_sec.waiting = g_upg_sec.held = 0;
        g_upg_sec.held_bytes = 0;
        for (k = 0; k < TEX_CACHE; k++) {
            if (!nv2a_gl_tcache[k].tex) continue;
            if (nv2a_gl_tcache[k].up == UP_WANTED && f) g_up_sec.waiting++;
            if (nv2a_gl_tcache[k].up == UP_MADE) { g_up_sec.held++; g_up_sec.held_bytes += nv2a_gl_tcache[k].held; }
            if (nv2a_gl_tcache[k].up3 == UP_WANTED && s_texture_options.up3_now) g_up3_sec.waiting++;
            if (nv2a_gl_tcache[k].up3 == UP_MADE) { g_up3_sec.held++; g_up3_sec.held_bytes += nv2a_gl_tcache[k].held; }
            if (nv2a_gl_tcache[k].upg == UP_WANTED && s_texture_options.upg_now) g_upg_sec.waiting++;
            if (nv2a_gl_tcache[k].upg == UP_MADE) { g_upg_sec.held++; g_upg_sec.held_bytes += nv2a_gl_tcache[k].held; }
        }
        if (g_up_sec.taken || g_up_sec.made || g_up_sec.failed || g_up_sec.waiting) {
            nv2a_up_second_line(line, sizeof line, &g_up_sec);
            recomp_log_text(RL_INFO, UPSCALE, "%s", line);
        }
        if (g_up3_sec.taken || g_up3_sec.made || g_up3_sec.failed || g_up3_sec.waiting
         || g_up3_sec.dropped) {
            nv2a_up3_second_line(line, sizeof line, &g_up3_sec);
            recomp_log_text(RL_INFO, UPSCALE, "%s", line);
            if (g_up3_sec.waiting) up_waiting_line(0);
        }
        if (g_upg_sec.taken || g_upg_sec.made || g_upg_sec.failed || g_upg_sec.waiting
         || g_upg_sec.dropped) {
            nv2a_upg_second_line(line, sizeof line, &g_upg_sec);
            recomp_log_text(RL_INFO, UPSCALE, "%s", line);
            if (g_upg_sec.waiting) up_waiting_line(1);
        }
        memset(&g_up_sec, 0, sizeof g_up_sec);
        memset(&g_up3_sec, 0, sizeof g_up3_sec);
        memset(&g_upg_sec, 0, sizeof g_upg_sec);
    }
}

/*
 * DXT textures handed to the device as the title stored them.
 *
 * They were all decoded to RGBA8 here (decode_level), so that no texture
 * depended on the driver taking S3TC. Entering a level makes 50 to 110
 * textures in one frame, and on the Ally X decoding them was 61 to 75% of
 * the time they took, in frames of 50 to 217 ms. Where the device takes
 * them (tex_new_dxt), DXT1, 3 and 5 now go to it as they are: nothing to
 * decode, and a quarter to an eighth of the bytes to hand over. Where it
 * doesn't, they are decoded as before, and so they are where the texels are
 * read -- a bump source's bias (g_upload_bias_bg), the transparency census,
 * the texture dump -- or for a chain the device makes itself
 * (RECOMP_GL_MIPMAP). RECOMP_GL_DXT=0 decodes them all, to compare. The log
 * says once which it is.
 */
static int g_dxt_direct = -1;   /* not asked yet; 0 decoded; 1 as they are */
static int tex_dxt_direct(const Nv2aSampler *smp)
{
    const Nv2aGfx *gfx = nv2a_gl_device();
    if (g_dxt_direct < 0) {
        const char *v = sw_text(SW_RECOMP_GL_DXT), *why = NULL;
        if (v && atoi(v) == 0) why = "RECOMP_GL_DXT=0";
        else if (!gfx->tex_new_dxt) why = "this device has no way to take them";
        else if (sw_given(SW_RECOMP_GL_TEXALPHA) || sw_text(SW_RECOMP_GL_DUMP_TEX))
            why = "the census or the dump reads their texels";
        g_dxt_direct = !why;
        if (why) recomp_log_i(RL_INFO, GL, " DXT textures decoded (%s)\n", why);
    }
    return g_dxt_direct && !tex_upload_bias() && !(smp->mip && smp->levels < 2);
}

static uint32_t upload_texture_inner(const TexStage *t)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    const Nv2aGfx *gfx = nv2a_gl_device();
    uint32_t va = nv2a_gl_resolve(t->offset);
    const uint8_t *src = nv2a_gl_guest(va);
    uint32_t w = t->width, h = t->height, i, hash, key, bytes, nlev, sampling;
    uint32_t tex;
    uint8_t *rgba = NULL;
    size_t rgba_bytes = 0;      /* handed over: RGBA8, or DXT as it is */
    Nv2aSampler smp, chain;     /* how this draw samples it; the chain it holds */
    int slot = -1, stale = -1, tomb = -1, dxt = 0, prompt = -1;
    double start, dec;

    if (!w || !h || w > 4096 || h > 4096) return 0;
    nlev = tex_title_levels(t, w, h);
    tex_sampler(t, nlev, &smp);
    sampling = sampler_key(&smp);
    g_tex_smp = smp;
    memset(&chain, 0, sizeof chain);
    tex_chain(nlev, &chain);

    /* Same routing census as the vertex arrays, for textures: a texture at
     * a heap VA below the arena mark is decoded from the window instead. */
    { const int dc = sw_given(SW_RECOMP_GL_DMACENSUS); static uint64_t n[5]; static uint32_t said;
      if (dc) {
          uint32_t off = t->offset, mark = xbox_ContiguousAllocatedBytes(); int cls;
          if (off & 0x80000000u)      cls = 0;
          else if (off < GL_HEAP_BASE) cls = off < mark ? 1 : 4;
          else                         cls = off < mark ? 2 : 3;
          n[cls]++;
          if (++said % 2000 == 0)
              recomp_log_i(RL_INFO, DMA, " texture uploads by route: bit31 %llu, contiguous %llu, "
                              "HEAP-BELOW-MARK %llu, heap-above-mark %llu, low-above-mark %llu\n",
                      (unsigned long long)n[0], (unsigned long long)n[1],
                      (unsigned long long)n[2], (unsigned long long)n[3],
                      (unsigned long long)n[4]);
      } }

    /* Cache on where it came from and what it looks like: the sample, at every
     * lookup, and the whole content once in a while (tcache_verify). Not on
     * how the draw samples it, which goes with the binding (sampler_key), so
     * a picture sampled two ways is one entry.
     *
     * A changed texture is uploaded over its old entry; a new entry would
     * leave the old picture behind, never looked up again, until the table
     * filled. The one exception is an old picture this frame has drawn: a
     * title that puts two pictures through one place within a frame keeps an
     * entry for each. */
    bytes = tex_bytes(t->color, w, h);
    hash = tex_sample(t->color, src, bytes, tex_upload_bias());
    key = (t->offset ^ (w << 16) ^ (h << 4) ^ t->color) * TEX_CACHE_HASH;
    for (i = 0; i < TEX_CACHE; i++) {
        uint32_t k = (key + i) % TEX_CACHE;
        if (nv2a_gl_tcache[k].used && nv2a_gl_tcache[k].offset == t->offset
         && nv2a_gl_tcache[k].format == t->color && nv2a_gl_tcache[k].w == w
         && nv2a_gl_tcache[k].h == h && nv2a_gl_tcache[k].bias == tex_upload_bias()
         && nv2a_gl_tcache[k].levels == nlev) {
            if (nv2a_gl_tcache[k].hash != hash) {
                /* The sample changed. Not this frame's: upload over it,
                 * unless a later entry already holds the new picture. */
                if (stale < 0 && nv2a_gl_tcache[k].drawn != regs->flips) stale = (int)k;
                continue;
            }
            nv2a_gl_tcache[k].drawn = regs->flips;
            nv2a_gl_tcache[k].seen = regs->frames;
            nv2a_gl_tcache[k].last_draw = regs->draws;
            g_tex_slot = (int)k;
            return nv2a_gl_tcache[k].tex;
        }
        if (!nv2a_gl_tcache[k].used) { slot = (int)k; break; }
        if (!nv2a_gl_tcache[k].tex && tomb < 0) tomb = (int)k;   /* see tcache_drop */
    }
    if (stale >= 0) slot = stale;
    else if (tomb >= 0) slot = tomb;
    if (slot < 0) {
        /* Full: evict, but never something this draw is still using. Four
         * texture stages can be bound at once, so anything touched within the
         * last few lookups is live. */
        uint32_t best = key % TEX_CACHE, oldest = 0xFFFFFFFFu;
        for (i = 0; i < 16; i++) {
            uint32_t k = (key + i * 37u) % TEX_CACHE;
            if (regs->draws - nv2a_gl_tcache[k].last_draw < 8) continue;
            if (nv2a_gl_tcache[k].last_draw < oldest) { oldest = nv2a_gl_tcache[k].last_draw;
                                                  best = k; }
        }
        slot = (int)best;
    }

    /* RECOMP_GL_TEXLOG_SEC=<s>: every texture uploaded (a cache miss) from
     * s seconds on -- where, what size and format -- to find the texture a
     * newly appearing object is drawn with. */
    { static int on = -1; static double from, t0; static int n;
      if (on < 0) { const char *v = sw_text(SW_RECOMP_GL_TEXLOG_SEC);
                    on = v ? 1 : 0; from = v ? atof(v) : 0; t0 = mono_now(); }
      if (on && n < 400 && mono_now() - t0 >= from) {
          n++;
          recomp_log(RL_INFO, TEXUP, " draw %u flip %u: %08X %ux%u fmt %02X pitch %u (draw uses prog %s)\n",
                  regs->draws, regs->flips, t->offset, w, h, t->color, t->pitch,
                  regs->xf_mode == NV2A_XF_MODE_FIXED ? "ff" : "vp");
      } }
    /* Until the new texture exists the slot holds nothing. */
    tcache_drop((uint32_t)slot);
    start = mono_now();

    /* One of the button prompts' textures (nv2a_prompts.h): decoded below,
     * whatever its format, with its icons drawn over. */
    prompt = nv2a_prompts_find(nv2a_prompt_textures, nv2a_prompt_ntextures, t->color, w, h, src, bytes);

    /* DXT as it is, where the device takes it (tex_dxt_direct). */
    if (fmt_is_dxt(t->color) && prompt < 0 && tex_dxt_direct(&chain)) {
        tex = gfx->tex_new_dxt(w, h, t->color == 0x0C ? 1 : t->color == 0x0E ? 3 : 5, src, &chain);
        if (tex) {
            uint32_t l, wl = w, hl = h;
            for (l = 0; l < nlev; l++) {
                rgba_bytes += tex_bytes(t->color, wl, hl);
                wl = wl > 1 ? wl / 2 : 1;
                hl = hl > 1 ? hl / 2 : 1;
            }
            if (!nv2a_gl_tmake.dxt)
                recomp_log_i(RL_INFO, GL, " DXT textures handed to the device as they are\n");
            dec = 0.0;
            dxt = 1;
            goto made;
        }
        g_dxt_direct = 0;
        recomp_log_i(RL_INFO, GL, " DXT textures decoded (the device doesn't take them)\n");
    }

    /* Level 0, and the rest of the title's chain after it when it has one
     * (tex_title_levels): each level decoded as the base is, from where the
     * last one ended, into one buffer level after level. */
    {
        uint32_t l, wl = w, hl = h;
        size_t so = 0, dof = 0;
        for (l = 0; l < nlev; l++) {
            rgba_bytes += (size_t)wl * hl * 4;
            wl = wl > 1 ? wl / 2 : 1;
            hl = hl > 1 ? hl / 2 : 1;
        }
        rgba = (uint8_t *)malloc(rgba_bytes);
        if (!rgba) return 0;
        for (l = 0, wl = w, hl = h; l < nlev; l++) {
            if (!decode_level(t->color, src + so, wl, hl, t->pitch, rgba + dof)) {
                /* Say so: a texture in a format this cannot decode draws as
                 * nothing (or black), and it is otherwise invisible in every
                 * log. Once per distinct format and size, then a count. */
                static uint32_t seen[32]; static int nseen; static unsigned long total;
                uint32_t k = (t->color << 16) ^ (w << 4) ^ h; int q, found = 0;
                total++;
                for (q = 0; q < nseen; q++) if (seen[q] == k) { found = 1; break; }
                if (!found && nseen < 32) {
                    seen[nseen++] = k;
                    recomp_log_i(RL_INFO, GL, " TEXTURE FORMAT %02X NOT DECODED: %ux%u at %08X "
                            "(pitch %u, draw %u; %lu such uploads so far)\n",
                            t->color, w, h, t->offset, t->pitch, regs->draws, total);
                }
                free(rgba);
                return 0;
            }
            so  += tex_bytes(t->color, wl, hl);
            dof += (size_t)wl * hl * 4;
            wl = wl > 1 ? wl / 2 : 1;
            hl = hl > 1 ? hl / 2 : 1;
        }
        dec = mono_now() - start;
        tex_alpha_census(rgba, w, h, t->color, fmt_is_dxt(t->color));
        if (prompt >= 0) {
            Nv2aPromptShows shows;
            prompts_shows(&shows);
            nv2a_prompts_draw(&nv2a_prompt_textures[prompt], rgba, w, h, nlev, &shows);
        }
    }
    /* RECOMP_GL_DUMP_TEX=<prefix>: every texture as uploaded. A frame that
     * shades to black is either sampling the wrong place or sampling a black
     * texture, and nothing short of looking at the texture separates them. */
    {
        static int shots;
        const char *pfx = sw_text(SW_RECOMP_GL_DUMP_TEX);
        const char *a = sw_text(SW_RECOMP_GL_DUMP_TEX_3D);
        uint32_t after3d = a ? (uint32_t)strtoul(a, 0, 0) : 0;
        /* RECOMP_GL_DUMP_TEX_OFF=<hex>: only the texture at this address. A
         * scene uploads hundreds, and the one worth looking at is usually a
         * particular address that showed up in a draw dump. */
        { static uint32_t only[8]; static int oinit, nonly;
          int hit = 0, q;
          if (!oinit) { const char *o = sw_text(SW_RECOMP_GL_DUMP_TEX_OFF);
                        oinit = 1;
                        /* A comma-separated list now: "0250F000,02512000". */
                        while (o && *o && nonly < 8) {
                            char *e; only[nonly++] = (uint32_t)strtoul(o, &e, 16);
                            o = (*e == ',') ? e + 1 : NULL;
                        } }
          for (q = 0; q < nonly; q++) if (t->offset == only[q]) hit = 1;
        if (pfx && shots < 24 && regs->draws_3d >= after3d
            && (!nonly || hit)) {
            uint8_t *back = (uint8_t *)malloc((size_t)w * h * 4);
            if (back) {
                char nm[128]; FILE *f; uint32_t x, y, row, sz, nz = 0;
                uint8_t hdr[54];
                /* What is being uploaded, as BGRA: the same bytes the
                 * device gets, without asking it for them back. */
                for (x = 0; x < w * h; x++) {
                    back[x*4+0] = rgba[x*4+2]; back[x*4+1] = rgba[x*4+1];
                    back[x*4+2] = rgba[x*4+0]; back[x*4+3] = rgba[x*4+3];
                }
                for (x = 0; x < w * h; x++)
                    if (back[x*4] | back[x*4+1] | back[x*4+2]) nz++;
                snprintf(nm, sizeof nm, "%s%02d_%08X_f%02X_%ux%u.bmp",
                         pfx, shots++, t->offset, t->color, w, h);
                /* One header for both files: the alpha file's below is
                 * written even when this one couldn't be opened. */
                row = (w * 3 + 3) & ~3u; sz = 54 + row * h;
                memset(hdr, 0, sizeof hdr);
                hdr[0]='B'; hdr[1]='M'; memcpy(hdr+2,&sz,4);
                { uint32_t o=54; memcpy(hdr+10,&o,4); }
                { uint32_t n=40; memcpy(hdr+14,&n,4); }
                memcpy(hdr+18,&w,4); memcpy(hdr+22,&h,4);
                hdr[26]=1; hdr[28]=24;
                f = fopen(nm, "wb");
                if (f) {
                    fwrite(hdr,1,sizeof hdr,f);
                    for (y = 0; y < h; y++) {
                        const uint8_t *r = back + (size_t)(h-1-y) * w * 4;
                        uint8_t pad[3] = {0,0,0};
                        for (x = 0; x < w; x++) fwrite(r + x*4, 1, 3, f);
                        fwrite(pad, 1, row - w*3, f);
                    }
                    fclose(f);
                    recomp_log_i(RL_INFO, GL, " texture %s (%u non-black)\n", nm, nz);
                }
                /* And its alpha, as grey: a texture that decodes with alpha
                 * one everywhere draws opaque where the title meant soft. */
                { char na[144]; snprintf(na, sizeof na, "%s_a.bmp", nm);
                  f = fopen(na, "wb");
                  if (f) {
                      fwrite(hdr, 1, sizeof hdr, f);
                      for (y = 0; y < h; y++) {
                          const uint8_t *r = back + (size_t)(h-1-y) * w * 4;
                          uint8_t pad[3] = {0,0,0}, px[3];
                          for (x = 0; x < w; x++) { px[0] = px[1] = px[2] = r[x*4+3]; fwrite(px, 1, 3, f); }
                          fwrite(pad, 1, row - w*3, f);
                      }
                      fclose(f);
                  } }
                free(back);
            }
        } }
    }
    tex = gfx->tex_new(w, h, rgba, &chain);
    free(rgba);
    if (!tex) return 0;

made:
    /* How much of the city has a chain, once a while: uploads with one,
     * and the levels they carried. */
    { static unsigned long n, with, lv;
      n++;
      if (nlev > 1) { with++; lv += nlev; }
      if (n == 200 || n % 2000 == 0)
          recomp_log_i(RL_INFO, GL, " mipmaps: %lu of %lu textures uploaded with the title's own "
                          "chain (%.1f levels each)\n",
                  with, n, with ? (double)lv / with : 0.0); }
    /* Made: what it took, decoding and the rest apart (see nv2a_gl_tmake). */
    { double dt = mono_now() - start;
      pace_note_texture(dt, dxt);
      nv2a_gl_tmake.n++;
      nv2a_gl_tmake.decode_s += dec;
      nv2a_gl_tmake.upload_s += dt - dec;
      if (dt > nv2a_gl_tmake.worst) nv2a_gl_tmake.worst = dt;
      if (dxt) { nv2a_gl_tmake.dxt++; nv2a_gl_tmake.dxt_s += dt; }
      else if (fmt_is_dxt(t->color)) { nv2a_gl_tmake.dxt_dec++; nv2a_gl_tmake.dxt_dec_s += dt; } }
    nv2a_profile()->n_tex_upload++;
    nv2a_profile()->tex_held++;
    nv2a_profile()->tex_held_bytes += (unsigned long long)rgba_bytes;
    nv2a_gl_tcache[slot].held = rgba_bytes;
    nv2a_gl_tcache[slot].used = 1;
    nv2a_gl_tcache[slot].offset = t->offset; nv2a_gl_tcache[slot].format = t->color;
    nv2a_gl_tcache[slot].w = w; nv2a_gl_tcache[slot].h = h; nv2a_gl_tcache[slot].pitch = t->pitch;
    nv2a_gl_tcache[slot].levels = nlev;
    nv2a_gl_tcache[slot].sampling = sampling;
    nv2a_gl_tcache[slot].hash = hash; nv2a_gl_tcache[slot].tex = tex;
    nv2a_gl_tcache[slot].bias = tex_upload_bias();
    nv2a_gl_tcache[slot].va = va; nv2a_gl_tcache[slot].serial = contig_serial(va);
    nv2a_gl_tcache[slot].content = tex_content(t->color, h, t->pitch, src, bytes);
    nv2a_gl_tcache[slot].drawn = regs->flips;
    nv2a_gl_tcache[slot].last_draw = regs->draws;
    nv2a_gl_tcache[slot].up = UP_NONE;
    nv2a_gl_tcache[slot].up3 = UP_NONE;
    nv2a_gl_tcache[slot].upg = UP_NONE;
    nv2a_gl_tcache[slot].up_said = 0;
    nv2a_gl_tcache[slot].born = nv2a_gl_tcache[slot].seen = regs->frames;
    nv2a_gl_tcache[slot].asked = 0;
    nv2a_gl_tcache[slot].above = 0;
    nv2a_gl_tcache[slot].prompt = (uint8_t)(prompt + 1);
    g_tex_slot = slot;
    return tex;
}

const struct Nv2aTexEntry *texture_entries(void) { return nv2a_gl_tcache; }
const struct Nv2aTexMade *texture_totals(void) { return &nv2a_gl_tmake; }

int texture_slot(void) { return g_tex_slot; }

Nv2aSampler texture_sampler(void) { return g_tex_smp; }

struct Nv2aTextureOptions *nv2a_texture_options(void) { return &s_texture_options; }
