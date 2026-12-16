/* The diagnostics: the draw ring and log, the surface dumps, the per-draw
 * notes and the GL error check. Moved from nv2a_gl.c as it was. */

#include "nv2a_diag.h"
#include "nv2a_backend.h"
#include "nv2a_gl_internal.h"
#include "nv2a_gl_platform.h"
#include "nv2a_pace.h"
#include "nv2a_regs.h"
#include "nv2a_surface.h"

static struct Nv2aDrawDiagnostics s_draw_diagnostics = { .dump_burst_every = 1 };

void ring_dump(void)
{
    uint32_t i, n = s_draw_diagnostics.ring_n < DRAW_RING ? s_draw_diagnostics.ring_n : DRAW_RING;
    recomp_log_i(RL_INFO, GL, " last %u draws of the frame (oldest first):\n", n);
    for (i = 0; i < n; i++) {
        uint32_t k = (s_draw_diagnostics.ring_n - n + i) % DRAW_RING;
        const struct Nv2aDrawRing *entry = &s_draw_diagnostics.ring[k];
        recomp_log_text(RL_INFO, GL, "    #%-8u %4u verts prim %u  tex %08X %ux%u  "
                "%u stage(s)  blend %d %04X/%04X  depth %d/%d  atest %d  "
                "v0 x %.0f..%.0f y %.0f..%.0f\n",
                entry->draw, entry->verts, entry->prim,
                entry->tex0_off, entry->tex0_w, entry->tex0_h,
                entry->stages, entry->blend, entry->src, entry->dst,
                entry->depth_test, entry->depth_mask, entry->alpha_test,
                entry->minx, entry->maxx, entry->miny, entry->maxy);
    }
}

/* Which frame the per-draw log is following, latched at present time once a
 * frame turns out to be busy enough to be the phase under investigation. */
static long g_draw_log_flip = -1;

void draw_log_latch(void)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    /* RECOMP_GL_DRAW_LOG_SEC=<s>: and not before s seconds into the run. */
    static long want = -2; static double sec, t0;
    if (want == -2) { const char *v = sw_text(SW_RECOMP_GL_DRAW_LOG);
                      const char *w = sw_text(SW_RECOMP_GL_DRAW_LOG_SEC);
                      want = v ? atol(v) : -1; sec = w ? atof(w) : 0.0; t0 = mono_now(); }
    if (want >= 0 && g_draw_log_flip < 0 && (long)regs->since_present >= want
        && (sec <= 0.0 || mono_now() - t0 >= sec))
        g_draw_log_flip = (long)regs->flips + 1;
}

/* One BMP from a BGRA buffer.
 *
 * Pulled out of dump_fbo so that a single frame can be written twice -- once
 * as colour and once as depth. Those two were alternatives before, chosen by
 * an environment variable, which meant comparing them required two runs and
 * two runs of an attract-mode fly-through never reach the same moment. For
 * the question at hand -- is there any geometry under the floating bus, or
 * is the deck simply never drawn -- the colour and the depth have to be the
 * same frame or they say nothing. */
int write_bmp(const char *nm, const uint8_t *buf,
                     uint32_t pw, uint32_t ph)
{
    FILE *f = fopen(nm, "wb");
    uint8_t hdr[54];
    uint32_t row, sz, x, y;
    int bad;
    if (!f) return 0;
    row = (pw * 3 + 3) & ~3u;
    sz = 54 + row * ph;
    memset(hdr, 0, sizeof hdr);
    hdr[0] = 'B'; hdr[1] = 'M';
    memcpy(hdr + 2, &sz, 4);
    { uint32_t o = 54; memcpy(hdr + 10, &o, 4); }
    { uint32_t n = 40; memcpy(hdr + 14, &n, 4); }
    memcpy(hdr + 18, &pw, 4);
    memcpy(hdr + 22, &ph, 4);
    hdr[26] = 1; hdr[28] = 24;
    fwrite(hdr, 1, sizeof hdr, f);
    /* A BMP with a positive height is stored bottom row first, which is also
     * the order glReadPixels returns, and the framebuffer holds the picture
     * the GL way up (the vertex stage sends screen y = 0 to NDC +1) -- so
     * the rows go out in the order they came. This used to write them
     * reversed, which showed every surface the title renders into upside
     * down and only a surface that had been through one render-to-texture
     * copy (which turned it over) the right way up. */
    for (y = 0; y < ph; y++) {
        const uint8_t *r = buf + (size_t)y * pw * 4;
        uint8_t pad[3] = { 0, 0, 0 };
        for (x = 0; x < pw; x++) fwrite(r + x * 4, 1, 3, f);
        fwrite(pad, 1, row - pw * 3, f);
    }
    bad = ferror(f);
    return !(fclose(f) | bad);
}

/* How many times the frame dumps (RECOMP_GL_DUMP_FB) fire: 24, or
 * RECOMP_GL_DUMP_MAX (up to the 72 pictures a surface is allowed). */
int dump_max(void)
{
    const char *v = sw_text(SW_RECOMP_GL_DUMP_MAX);
    int n = v ? atoi(v) : 24;
    if (n < 1) n = 24;
    if (n > 72) n = 72;
    return n;
}

/* Write the current framebuffer out as a BMP, for looking at.
 *
 * Reads back rather than sharing the present path's buffer: the two are asked
 * at different moments -- one at the end of a frame, one straight after a
 * draw -- and the whole value of the second is that it is not the first. */
void dump_fbo(uint32_t rt, const char *prefix, int *counter, int limit)
{
    const Nv2aGfx *gfx = nv2a_gl_device();
    const struct Nv2aSurfaces *targets = nv2a_surfaces();
    static uint8_t *buf;
    static uint32_t cap;
    uint32_t need, nz = 0, i;
    char nm[128];
    uint32_t pw, ph;
    if (!nv2a_gl_is_ready() || !targets->fbo_w || !targets->fbo_h || *counter >= limit) return;
    pw = targets->fbo_pw ? targets->fbo_pw : targets->fbo_w;
    ph = targets->fbo_ph ? targets->fbo_ph : targets->fbo_h;
    need = pw * ph * 4;
    if (cap < need) { free(buf); buf = (uint8_t *)malloc(need); cap = need; }
    if (!buf) return;

    /* Colour first, always. */
    if (!gfx->target_read(rt, 0, 0, pw, ph, 1, buf)) return;
    for (i = 0; i < pw * ph; i++)
        if (buf[i*4] | buf[i*4+1] | buf[i*4+2]) nz++;
    snprintf(nm, sizeof nm, "%s%03d.bmp", prefix, (*counter)++);
    write_bmp(nm, buf, pw, ph);
    recomp_log_i(RL_INFO, GL, " wrote %s (%u non-black)\n", nm, nz);

    /* RECOMP_GL_DUMP_DEPTH=1 writes the depth buffer as well, from the same
     * frame, beside the colour.
     *
     * "That object is in the wrong place" and "that object is in the right
     * place and the thing it stands on was never drawn" produce the same
     * picture -- a bus hanging in mid-air with nothing under it -- and only
     * the depth buffer separates them. If there is geometry under the bus at
     * a sensible distance, the deck is being drawn and then made invisible
     * by shading, and the search is about fragments. If the depth there is
     * the far plane, nothing was ever submitted, and the search moves to the
     * game's own visibility logic on the CPU side. Those are opposite ends
     * of the port, so the answer decides where the next day goes.
     *
     * Rescaled around the range actually present: a perspective depth buffer
     * is almost all 1.0 and a straight copy is a white rectangle. */
    { const int depth = sw_given(SW_RECOMP_GL_DUMP_DEPTH);
      if (depth) {
          static float *zb; static uint32_t zcap;
          uint32_t np = pw * ph;
          if (zcap < np) { free(zb); zb = (float *)malloc(np * sizeof(float));
                           zcap = np; }
          if (zb) {
              float lo = 1e30f, hi = -1e30f;
              unsigned h[10] = {0}, at1 = 0, j;
              if (!gfx->target_read_depth(rt, pw, ph, zb)) {
                  recomp_log_i(RL_INFO, GL, " depth readback: not on the %s backend\n", gfx->name);
                  return;
              }
              for (i = 0; i < np; i++) {
                  if (zb[i] < lo) lo = zb[i];
                  if (zb[i] < 1.0f && zb[i] > hi) hi = zb[i];
              }
              if (hi <= lo) hi = lo + 1e-6f;
              for (i = 0; i < np; i++) {
                  float t = (zb[i] - lo) / (hi - lo);
                  uint8_t v = (uint8_t)(255.0f * (t < 0 ? 0 : t > 1 ? 1 : t));
                  buf[i*4] = buf[i*4+1] = buf[i*4+2] = (uint8_t)(255 - v);
                  buf[i*4+3] = 255;
              }
              /* A histogram, not a range: "everything is at 1.0 except a few
               * pixels" and "everything is crammed near zero" have the same
               * minimum and maximum and mean opposite things. */
              for (j = 0; j < np; j++) {
                  float z = zb[j];
                  if (z >= 1.0f) { at1++; continue; }
                  h[(int)(z * 10.0f) % 10]++;
              }
              /* And what a w-buffered frame's depths are in the title's own
               * units (w = depth x 2^24): the spread of a sample of them. */
              { static float smp[4096]; uint32_t ns = 0, step = np / 4096 + 1, a, b;
                for (j = 0; j < np && ns < 4096; j += step) if (zb[j] < 1.0f) smp[ns++] = zb[j];
                for (a = 1; a < ns; a++) { float v = smp[a]; for (b = a; b > 0 && smp[b-1] > v; b--) smp[b] = smp[b-1]; smp[b] = v; }
                if (ns) recomp_log_i(RL_INFO, GL, " depth as w (x 2^24): 1%% %.2f, 10%% %.2f, median %.2f, "
                                "90%% %.2f, 99%% %.2f (%u samples)\n",
                                smp[ns / 100] * 16777216.0, smp[ns / 10] * 16777216.0,
                                smp[ns / 2] * 16777216.0, smp[ns * 9 / 10] * 16777216.0,
                                smp[ns * 99 / 100] * 16777216.0, ns); }
              snprintf(nm, sizeof nm, "%s%03d_z.bmp", prefix, *counter - 1);
              write_bmp(nm, buf, pw, ph);
              recomp_log_i(RL_INFO, GL, " wrote %s -- %u px at the far plane "
                      "(nothing drawn there); rest by tenth: "
                      "%u %u %u %u %u %u %u %u %u %u  (nearest %.8f)\n",
                      nm, at1, h[0],h[1],h[2],h[3],h[4],
                      h[5],h[6],h[7],h[8],h[9], (double)lo);
          }
      } }
}

#define OLD_BATCH_MAX   16384u  /* MAX_INDICES and MAX_INLINE, up to 9d21bd8 */
#define BIG_BATCH_SAID  12      /* big batches described one by one, */
#define BIG_BATCH_EVERY 1000    /* then one in this many */
#define CUT_BATCH_SAID  4       /* batches cut, said at most */

/* How big batches get, against the 16384 indices and 16384 inline words
 * that used to be the limit (see MAX_INDICES): every batch that would have
 * been cut then is counted, the first few described; and a batch that fills
 * even today's room says so. */
void batch_size_note(int inl, uint32_t n)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    static unsigned long over_idx, over_inl, said, full;
    static uint32_t big_idx, big_inl;
    if (inl) {
        if (regs->inline_count >= MAX_INLINE && full++ < CUT_BATCH_SAID)
            recomp_log_i(RL_INFO, GL, " draw %u: an inline batch filled %u words and was cut\n", regs->draws, MAX_INLINE);
        if (regs->inline_count <= OLD_BATCH_MAX) return;
        over_inl++;
        if (regs->inline_count > big_inl) big_inl = regs->inline_count;
    } else {
        if (n >= MAX_INDICES && full++ < CUT_BATCH_SAID)
            recomp_log_i(RL_INFO, GL, " draw %u: a batch filled %u indices and was cut\n", regs->draws, MAX_INDICES);
        if (n <= OLD_BATCH_MAX) return;
        over_idx++;
        if (n > big_idx) big_idx = n;
    }
    if (said < BIG_BATCH_SAID || (over_idx + over_inl) % BIG_BATCH_EVERY == 0) {
        said++;
        recomp_log_i(RL_INFO, GL, " big batch: draw %u flip %u prim %u %s %u %s -- past the old %u "
                        "(%lu index batches so far, largest %u; %lu inline, largest %u words)\n",
                regs->draws, regs->flips, regs->prim, regs->xf_mode == NV2A_XF_MODE_FIXED ? "ff" : "vp",
                inl ? regs->inline_count : n, inl ? "inline words" : "indices", OLD_BATCH_MAX,
                over_idx, big_idx, over_inl, big_inl);
    }
}

/*
 * RECOMP_GL_POINTLOG=<s>: the point lists the title draws -- which are not
 * drawn (see do_draw_body) -- a line each for the first few, with the point
 * state, then a count every s seconds.
 */
void points_note(int inl)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    static int on = -1, lines; static double every, next;
    static unsigned long draws[2], verts[2];
    int k;
    uint32_t n = inl ? regs->inline_count : regs->idx_count;
    if (on < 0) { const char *v = sw_text(SW_RECOMP_GL_POINTLOG);
                  on = v ? 1 : 0; every = v ? atof(v) : 0.0; if (every <= 0) every = 10.0;
                  next = mono_now() + every; }
    if (!on) return;
    k = (regs->xf_mode == NV2A_XF_MODE_FIXED) ? 0 : 1;
    draws[k]++; verts[k] += n;
    if (lines < 24) {
        lines++;
        recomp_log(RL_INFO, POINTS, " draw %u flip %u %s start %u, %u %s; size %u/8, params %s "
                "(%g %g %g %g %g %g %g %g), smooth %s; tex0 %s %ux%u fmt %08X; blend %d, depth test %d mask %d\n",
                regs->draws, regs->flips, k ? "prog" : "ff", regs->prog_start, n, inl ? "inline words" : "indices",
                regs->point_size, regs->point_params_enable ? "on" : "off",
                regs->point_params[0], regs->point_params[1], regs->point_params[2], regs->point_params[3],
                regs->point_params[4], regs->point_params[5], regs->point_params[6], regs->point_params[7],
                regs->point_smooth_enable ? "on" : "off",
                regs->tex[0].enabled ? "on" : "off", regs->tex[0].width, regs->tex[0].height, regs->tex[0].format,
                regs->blend_enable, regs->depth_test, regs->depth_mask);
    }
    if (mono_now() >= next) {
        next = mono_now() + every;
        recomp_log(RL_INFO, POINTS, " so far: %lu fixed-function draws (%lu), %lu programmable (%lu)\n",
                draws[0], verts[0], draws[1], verts[1]);
    }
}

/*
 * RECOMP_GL_TEXGENLOG=<s>: the fixed-function batches that generate texture
 * coordinates -- a line for each new arrangement, with its texture matrix,
 * then a count every s seconds. RECOMP_GL_SKIP_TEXGEN=1 leaves them out of the
 * picture, to see what they are (=ab: every other frame). Returns 1 to drop
 * the draw.
 */
int texgen_note(uint32_t n)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    static int on = -1, skip, lines; static double every, next;
    static unsigned long draws, tris;
    static uint32_t seen[64]; static int nseen;
    int s, c, any = 0;
    uint32_t key = 0;
    if (on < 0) { const char *v = sw_text(SW_RECOMP_GL_TEXGENLOG);
                  on = v ? 1 : 0; every = v ? atof(v) : 0.0; if (every <= 0) every = 10.0;
                  next = mono_now() + every;
                  { const char *k = sw_text(SW_RECOMP_GL_SKIP_TEXGEN);
                    skip = !k ? 0 : (*k == 'a' || *k == 'A') ? 2 : 1; } }
    if (!on && !skip) return 0;
    for (s = 0; s < 4; s++)
        for (c = 0; c < 4; c++)
            if (regs->texgen[s][c]) { any = 1; key = key * 31u + (uint32_t)(s * 4 + c) * 0x10001u + regs->texgen[s][c]; }
    if (!any) return 0;
    if (on) {
        int i, found = 0;
        draws++; tris += n / 3;
        key = key * 31u + regs->ff_texmat_enable * 7u + (uint32_t)regs->ff_lighting * 3u
            + (regs->attr[2].size ? 1u : 0u) + (regs->tex[0].enabled ? 0x100u : 0u) + (regs->tex[1].enabled ? 0x200u : 0u);
        for (i = 0; i < nseen; i++) if (seen[i] == key) { found = 1; break; }
        if (!found && nseen < 64 && lines < 40) {
            const float *m = &regs->u.ff_texmat[0][0];
            seen[nseen++] = key; lines++;
            recomp_log(RL_INFO, TEXGEN, " draw %u flip %u n %u: stage0 %04X %04X %04X %04X stage1 %04X %04X %04X %04X; "
                    "texmat %X; lit %d normal array %d normalize %u; tex0 %s %ux%u fmt %08X tex1 %s %ux%u fmt %08X; "
                    "texmat0 [%g %g %g %g | %g %g %g %g | %g %g %g %g | %g %g %g %g]\n",
                    regs->draws, regs->flips, n,
                    regs->texgen[0][0], regs->texgen[0][1], regs->texgen[0][2], regs->texgen[0][3],
                    regs->texgen[1][0], regs->texgen[1][1], regs->texgen[1][2], regs->texgen[1][3],
                    regs->ff_texmat_enable, regs->ff_lighting, regs->attr[2].size ? 1 : 0, regs->normalization,
                    regs->tex[0].enabled ? "on" : "off", regs->tex[0].width, regs->tex[0].height, regs->tex[0].format,
                    regs->tex[1].enabled ? "on" : "off", regs->tex[1].width, regs->tex[1].height, regs->tex[1].format,
                    m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7],
                    m[8], m[9], m[10], m[11], m[12], m[13], m[14], m[15]);
        }
        if (mono_now() >= next) {
            next = mono_now() + every;
            recomp_log(RL_INFO, TEXGEN, " so far: %lu draws, %lu triangles\n", draws, tris);
        }
    }
    /* =ab: every other displayed frame without them */
    return skip == 2 ? (int)(regs->frames & 1u) : skip;
}

/* A GL error turns every later call into a no-op, so a single bad enum
 * early on reads as "nothing draws" for the rest of the run. Say the first
 * few, and where they were found.
 *
 * Once a frame, not after every draw. glGetError is a round trip to the
 * driver: with Mesa's GL thread, on by default for radeonsi, it waits until
 * the driver's thread has run every call queued before it, so asked after
 * every draw it made every draw wait for the driver. On the Ally X, at 99th
 * Street, a draw took 7.8 us with it and 5.1 without.
 * RECOMP_GL_ERRORS_PER_DRAW=1 asks after every draw again, to name the draw
 * that raised one. */
int gl_errors_per_draw(void)
{
    return sw_given(SW_RECOMP_GL_ERRORS_PER_DRAW);
}
void gl_error_check(int after_draw, uint32_t verts)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    const struct Nv2aSurfaces *targets = nv2a_surfaces();
    static int said;
    GLenum e;
    if (!nv2a_gl_is_opengl() || said >= 8) return;
    e = glGetError();
    if (e == GL_NO_ERROR) return;
    if (after_draw)
        recomp_log_i(RL_ERROR, GL, " glGetError 0x%04X after draw %u "
                "(prim=%u verts=%u fbo=%ux%u status=0x%04X)\n",
                e, regs->draws, regs->prim, verts, targets->fbo_w, targets->fbo_h,
                glCheckFramebufferStatus(GL_FRAMEBUFFER));
    else
        recomp_log_i(RL_ERROR, GL, " glGetError 0x%04X in frame %u, by draw %u "
                "(fbo=%ux%u status=0x%04X); RECOMP_GL_ERRORS_PER_DRAW=1 "
                "names the draw\n",
                e, regs->frames, regs->draws, targets->fbo_w, targets->fbo_h,
                glCheckFramebufferStatus(GL_FRAMEBUFFER));
    said++;
}

struct Nv2aDrawDiagnostics *nv2a_draw_diagnostics(void) { return &s_draw_diagnostics; }

int draw_log_active(uint32_t flip, long count)
{
    return g_draw_log_flip >= 0 && (long)flip >= g_draw_log_flip
        && (long)flip < g_draw_log_flip + count;
}
