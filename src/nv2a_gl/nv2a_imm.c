/* Immediate-mode vertices: the attribute writes between SET_BEGIN_END and its
 * END, and the batch they make. Moved from nv2a_gl.c as it was. */

#include "nv2a_imm.h"
#include "nv2a_draw.h"
#include "nv2a_gl_platform.h"
#include "nv2a_pace.h"
#include "nv2a_regs.h"
#include "../xemu/nv2a_regs.h"

static int g_imm_drawing;

/*
 * Immediate-mode vertices.
 *
 * Besides its vertex arrays, the NV2A takes vertices one attribute write at a
 * time between SET_BEGIN_END and its END: NV097_SET_VERTEX3F/4F and the
 * SET_VERTEX_DATA* methods write the current value of an attribute, and the
 * write that completes the POSITION (attribute 0) sends a vertex made of every
 * attribute's current value (xemu: pgraph_finish_inline_buffer_vertex). The
 * XDK's D3DDevice_Begin / SetVertexData4f / End is this path.
 *
 * Here those methods only ever set the constant an array-less attribute
 * reads, so a batch sent this way ended with no vertices and drew nothing --
 * among them, the one that darkens what this title's shadow volumes marked in
 * the stencil buffer: the volumes were drawn, the shadows never were.
 */
#define MAX_IMM 2048
static float    g_imm[MAX_IMM][NUM_ATTRS][4];
static uint32_t g_imm_n, g_imm_dropped;

/* The position is complete: a vertex, of every attribute's current value. */
static void imm_emit(void)
{
    struct Nv2aRegs *regs = nv2a_regs_mut();
    if (!regs->prim) return;     /* outside Begin/End: a value, not a vertex */
    if (g_imm_n >= MAX_IMM) { g_imm_dropped++; return; }
    memcpy(g_imm[g_imm_n], regs->const_attr, sizeof g_imm[0]);
    g_imm_n++;
}

static void imm_set(uint32_t a, int c, float v)
{
    struct Nv2aRegs *regs = nv2a_regs_mut();
    regs->const_attr[a][c] = v;
    regs->const_set[a][c] = v;
}

/* 1 if `m` is where the per-vertex attribute methods lie: SET_VERTEX3F up to
 * the vertex arrays, and SET_VERTEX_DATA2F_M up to the textures. */
int attr_method(uint32_t m)
{
    return (m >= NV097_SET_VERTEX3F && m < NV097_SET_VERTEX_DATA_ARRAY_OFFSET)
        || (m >= NV097_SET_VERTEX_DATA2F_M && m < NV097_SET_TEXTURE_OFFSET);
}

/* 1 if `method` is one of the per-vertex attribute methods (handled here). */
int imm_method(uint32_t method, uint32_t param)
{
    float f;
    uint32_t a, part;
    /* Every other method, the index words among them, leaves here, not after
     * each of the tests below. tests/attr_method builds this without it too
     * (-DIMM_WITHOUT_ATTR_METHOD; the engine never sets it), to see that it
     * turns away only methods the tests below would. */
#ifndef IMM_WITHOUT_ATTR_METHOD
    if (!attr_method(method)) return 0;
#endif
    memcpy(&f, &param, 4);
    if (method >= NV097_SET_VERTEX3F && method < NV097_SET_VERTEX3F + 12) {
        part = (method - NV097_SET_VERTEX3F) / 4;
        imm_set(0, (int)part, f); imm_set(0, 3, 1.0f);
        if (part == 2) imm_emit();
        return 1;
    }
    if (method >= NV097_SET_VERTEX4F && method < NV097_SET_VERTEX4F + 16) {
        part = (method - NV097_SET_VERTEX4F) / 4;
        imm_set(0, (int)part, f);
        if (part == 3) imm_emit();
        return 1;
    }
    if (method >= NV097_SET_NORMAL3F && method < NV097_SET_NORMAL3F + 12) {
        imm_set(2, (int)((method - NV097_SET_NORMAL3F) / 4), f);
        return 1;
    }
    if (method >= NV097_SET_NORMAL3S && method < NV097_SET_NORMAL3S + 8) {
        float lo = (float)(int16_t)(param & 0xFFFF) / 32767.0f;
        float hi = (float)(int16_t)(param >> 16) / 32767.0f;
        if (lo < -1.0f) lo = -1.0f;
        if (hi < -1.0f) hi = -1.0f;
        if (method == NV097_SET_NORMAL3S) { imm_set(2, 0, lo); imm_set(2, 1, hi); }
        else imm_set(2, 2, lo);
        return 1;
    }
    /* Diffuse (3) and specular (4): 4F, 3F (alpha 1), 4UB. */
    if ((method >= NV097_SET_DIFFUSE_COLOR4F && method < NV097_SET_DIFFUSE_COLOR3F)
     || (method >= NV097_SET_SPECULAR_COLOR4F && method < NV097_SET_SPECULAR_COLOR3F)) {
        a = method < NV097_SET_SPECULAR_COLOR4F ? 3 : 4;
        imm_set(a, (int)((method & 0xF) / 4), f);
        return 1;
    }
    if ((method >= NV097_SET_DIFFUSE_COLOR3F && method < NV097_SET_DIFFUSE_COLOR4UB)
     || (method >= NV097_SET_SPECULAR_COLOR3F && method < NV097_SET_SPECULAR_COLOR4UB)) {
        a = method < NV097_SET_SPECULAR_COLOR4F ? 3 : 4;
        imm_set(a, (int)(((method - (a == 3 ? NV097_SET_DIFFUSE_COLOR3F : NV097_SET_SPECULAR_COLOR3F))) / 4), f);
        imm_set(a, 3, 1.0f);
        return 1;
    }
    if (method == NV097_SET_DIFFUSE_COLOR4UB || method == NV097_SET_SPECULAR_COLOR4UB) {
        int c;
        a = method == NV097_SET_DIFFUSE_COLOR4UB ? 3 : 4;
        for (c = 0; c < 4; c++) imm_set(a, c, (float)((param >> (8 * c)) & 0xFF) / 255.0f);
        return 1;
    }
    /* Texture coordinates 0..3 (attributes 9..12): 2F, 2S, 4F, 4S. */
    {
        static const uint32_t b2f[4] = {
            NV097_SET_TEXCOORD0_2F, NV097_SET_TEXCOORD1_2F,
            NV097_SET_TEXCOORD2_2F, NV097_SET_TEXCOORD3_2F
        };
        static const uint32_t b2s[4] = {
            NV097_SET_TEXCOORD0_2S, NV097_SET_TEXCOORD1_2S,
            NV097_SET_TEXCOORD2_2S, NV097_SET_TEXCOORD3_2S
        };
        static const uint32_t b4f[4] = {
            NV097_SET_TEXCOORD0_4F, NV097_SET_TEXCOORD1_4F,
            NV097_SET_TEXCOORD2_4F, NV097_SET_TEXCOORD3_4F
        };
        static const uint32_t b4s[4] = {
            NV097_SET_TEXCOORD0_4S, NV097_SET_TEXCOORD1_4S,
            NV097_SET_TEXCOORD2_4S, NV097_SET_TEXCOORD3_4S
        };
        int t;
        for (t = 0; t < 4; t++) {
            a = 9 + (uint32_t)t;
            if (method >= b2f[t] && method < b2f[t] + 8) {
                imm_set(a, (int)((method - b2f[t]) / 4), f);
                imm_set(a, 2, 0.0f); imm_set(a, 3, 1.0f);
                return 1;
            }
            if (method == b2s[t]) {
                imm_set(a, 0, (float)(int16_t)(param & 0xFFFF));
                imm_set(a, 1, (float)(int16_t)(param >> 16));
                imm_set(a, 2, 0.0f); imm_set(a, 3, 1.0f);
                return 1;
            }
            if (method >= b4f[t] && method < b4f[t] + 16) {
                imm_set(a, (int)((method - b4f[t]) / 4), f);
                return 1;
            }
            if (method >= b4s[t] && method < b4s[t] + 8) {
                part = (method - b4s[t]) / 4;
                imm_set(a, (int)part * 2, (float)(int16_t)(param & 0xFFFF));
                imm_set(a, (int)part * 2 + 1, (float)(int16_t)(param >> 16));
                return 1;
            }
        }
    }
    if (method == NV097_SET_FOG_COORD) { imm_set(5, 0, f); return 1; }
    if (method == NV097_SET_WEIGHT1F) { imm_set(1, 0, f); return 1; }
    if (method >= NV097_SET_WEIGHT2F && method < NV097_SET_WEIGHT2F + 8) {
        imm_set(1, (int)((method - NV097_SET_WEIGHT2F) / 4), f);
        return 1;
    }
    if (method >= NV097_SET_WEIGHT3F && method < NV097_SET_WEIGHT3F + 12) {
        imm_set(1, (int)((method - NV097_SET_WEIGHT3F) / 4), f);
        return 1;
    }
    if (method >= NV097_SET_WEIGHT4F && method < NV097_SET_WEIGHT4F + 16) {
        imm_set(1, (int)((method - NV097_SET_WEIGHT4F) / 4), f);
        return 1;
    }
    if (method >= NV097_SET_VERTEX_DATA2F_M && method < NV097_SET_VERTEX_DATA2S) {
        a = (method - NV097_SET_VERTEX_DATA2F_M) / 8;
        part = ((method - NV097_SET_VERTEX_DATA2F_M) / 4) & 1;
        imm_set(a, (int)part, f); imm_set(a, 2, 0.0f); imm_set(a, 3, 1.0f);
        if (a == 0 && part == 1) imm_emit();
        return 1;
    }
    if (method >= NV097_SET_VERTEX_DATA2S && method < NV097_SET_VERTEX_DATA4UB) {
        a = (method - NV097_SET_VERTEX_DATA2S) / 4;
        imm_set(a, 0, (float)(int16_t)(param & 0xFFFF));
        imm_set(a, 1, (float)(int16_t)(param >> 16));
        imm_set(a, 2, 0.0f); imm_set(a, 3, 1.0f);
        if (a == 0) imm_emit();
        return 1;
    }
    if (method >= NV097_SET_VERTEX_DATA4UB && method < NV097_SET_VERTEX_DATA4S_M) {
        int c;
        a = (method - NV097_SET_VERTEX_DATA4UB) / 4;
        for (c = 0; c < 4; c++) imm_set(a, c, (float)((param >> (8 * c)) & 0xFF) / 255.0f);
        if (a == 0) imm_emit();
        return 1;
    }
    if (method >= NV097_SET_VERTEX_DATA4S_M && method < NV097_SET_VERTEX_DATA4F_M) {
        a = (method - NV097_SET_VERTEX_DATA4S_M) / 8;
        part = ((method - NV097_SET_VERTEX_DATA4S_M) / 4) & 1;
        imm_set(a, (int)part * 2, (float)(int16_t)(param & 0xFFFF));
        imm_set(a, (int)part * 2 + 1, (float)(int16_t)(param >> 16));
        if (a == 0 && part == 1) imm_emit();
        return 1;
    }
    if (method >= NV097_SET_VERTEX_DATA4F_M && method < NV097_SET_TEXTURE_OFFSET) {
        a = (method - NV097_SET_VERTEX_DATA4F_M) / 16;
        part = ((method - NV097_SET_VERTEX_DATA4F_M) / 4) & 3;
        imm_set(a, (int)part, f);
        if (a == 0 && part == 3) imm_emit();
        return 1;
    }
    return 0;
}

/* The batch Begin/End sent one vertex at a time, drawn as an inline array of
 * floats: the attributes that differ between its vertices (and the position)
 * as arrays, the rest as the constants they are. */
void imm_draw(void)
{
    struct Nv2aRegs *regs = nv2a_regs_mut();
    static Attr saved[NUM_ATTRS];
    uint32_t live = 1u, a, v, k = 0;
    for (a = 1; a < NUM_ATTRS; a++)
        for (v = 0; v < g_imm_n; v++)
            if (memcmp(g_imm[v][a], regs->const_attr[a], sizeof g_imm[0][0])) { live |= 1u << a; break; }
    memcpy(saved, regs->attr, sizeof saved);
    for (a = 0; a < NUM_ATTRS; a++) {
        regs->attr[a].size = (live >> a) & 1u ? 4 : 0;
        regs->attr[a].type = 2;
        regs->attr[a].stride = 0;
    }
    for (v = 0; v < g_imm_n; v++)
        for (a = 0; a < NUM_ATTRS; a++)
            if ((live >> a) & 1u) {
                if (k + 4 > MAX_INLINE) break;
                memcpy(&regs->inline_buf[k], g_imm[v][a], 16);
                k += 4;
            }
    regs->inline_count = k;
    /* [IMM]: each kind of batch sent this way, once, the first time it is
     * drawn (its primitive and size, which attributes vary from vertex to
     * vertex, the stencil test, the blend), then every kind's count every
     * 30 s -- what this path adds to the picture, at a glance. */
    { enum { NK = 48 };
      static struct { uint64_t key; unsigned long n; } kinds[NK];
      static int nk; static double next;
      uint64_t key = (uint64_t)regs->prim | (uint64_t)(g_imm_n < 15 ? g_imm_n : 15) << 4
                   | (uint64_t)live << 8 | (uint64_t)(regs->stencil_en ? 1 : 0) << 24
                   | (uint64_t)(regs->stencil_func & 0xF) << 25 | (uint64_t)(regs->blend_enable ? 1 : 0) << 29
                   | (uint64_t)(regs->blend_src & 0xFFF) << 30 | (uint64_t)(regs->blend_dst & 0xFFF) << 42
                   | (uint64_t)(regs->xf_mode & 3) << 54 | (uint64_t)(regs->tex[0].enabled ? 1 : 0) << 56;
      int k;
      for (k = 0; k < nk; k++) if (kinds[k].key == key) break;
      if (k == nk && nk < NK) {
          kinds[nk].key = key; kinds[nk].n = 0; nk++;
          recomp_log(RL_INFO, IMM, " kind %d, first at flip %u draw %u: %u vertices (prim %u), per-vertex "
                  "attributes %04X, first (%.1f %.1f %.3f %.3f) diffuse (%.2f %.2f %.2f %.2f) | stencil %u "
                  "func %X ref %X ops %X/%X/%X | blend %d %04X/%04X depth %d/%d func %X | xf %u tex0 %d%s\n",
                  k, regs->flips, regs->since_present, g_imm_n, regs->prim, live,
                  g_imm[0][0][0], g_imm[0][0][1], g_imm[0][0][2], g_imm[0][0][3],
                  g_imm[0][3][0], g_imm[0][3][1], g_imm[0][3][2], g_imm[0][3][3],
                  regs->stencil_en, regs->stencil_func, regs->stencil_ref,
                  regs->stencil_op[0], regs->stencil_op[1], regs->stencil_op[2],
                  regs->blend_enable, regs->blend_src, regs->blend_dst, regs->depth_test, regs->depth_mask,
                  (unsigned)regs->depth_func, regs->xf_mode, regs->tex[0].enabled,
                  g_imm_dropped ? " (vertices dropped: batch too long)" : "");
      }
      if (k < nk) kinds[k].n++;
      if (mono_now() >= next) {
          if (next > 0.0) {
              recomp_log(RL_INFO, IMM, " so far:");
              for (k = 0; k < nk; k++) recomp_log_more(" kind %d %lu;", k, kinds[k].n);
              recomp_log_more("\n");
          }
          next = mono_now() + 30.0;
      } }
    g_imm_drawing = 1;
    /* RECOMP_GL_STENCILVIS=1 (a probe): a batch drawn under a stencil test
     * other than "always" -- this title's shadow passes -- is replaced by
     * the stencil buffer's contents over the area it covers: 1 red, 2 green,
     * 3 blue, 4 and more white, 0 left alone. */
    { const int vis = sw_int(SW_RECOMP_GL_STENCILVIS);
      if (vis && regs->stencil_en && regs->stencil_func != 0x207) {
          static const float col[4][4] = { { 1, 0, 0, 1 }, { 0, 1, 0, 1 }, { 0, 0, 1, 1 }, { 1, 1, 1, 1 } };
          uint32_t f = regs->stencil_func, r = regs->stencil_ref, fm = regs->stencil_fmask, o2 = regs->stencil_op[2];
          int be = regs->blend_enable, cv;
          float keep[4];
          memcpy(keep, regs->const_attr[3], sizeof keep);
          regs->blend_enable = 0; regs->stencil_fmask = 0xFF; regs->stencil_op[2] = 0x1E00;
          for (cv = 0; cv < 4; cv++) {
              /* EQUAL k for 1..3, LEQUAL 4 (4 <= stencil) for the rest. The
               * colour as the diffuse constant, unless the batch sends one. */
              regs->stencil_func = cv < 3 ? 0x202 : 0x203;
              regs->stencil_ref = (uint32_t)cv + 1;
              memcpy(regs->const_attr[3], col[cv], sizeof col[cv]);
              if ((live >> 3) & 1u)
                  for (v = 0; v < g_imm_n; v++)
                      memcpy(&regs->inline_buf[(v * (uint32_t)__builtin_popcount(live)
                                            + (uint32_t)__builtin_popcount(live & 7u)) * 4],
                             col[cv], 16);
              do_draw();
          }
          memcpy(regs->const_attr[3], keep, sizeof keep);
          regs->stencil_func = f; regs->stencil_ref = r; regs->stencil_fmask = fm; regs->stencil_op[2] = o2;
          regs->blend_enable = be;
          g_imm_drawing = 0;
          memcpy(regs->attr, saved, sizeof saved);
          regs->inline_count = 0;
          return;
      } }
    do_draw();
    g_imm_drawing = 0;
    memcpy(regs->attr, saved, sizeof saved);
    regs->inline_count = 0;
}

void imm_begin(void) { g_imm_n = 0; g_imm_dropped = 0; }
void imm_end(void) { g_imm_n = 0; }
int imm_pending(void) { return g_imm_n != 0; }
int imm_drawing(void) { return g_imm_drawing; }
