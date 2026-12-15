/* The draw's probes: the logs and debugging views behind the RECOMP_GL_
 * switches, and the lines every run prints, each a function, called at the
 * points of the draw they look at (draw_probes_fetched to draw_probes_last).
 * Moved from nv2a_gl.c as it was. */

#include "nv2a_draw_probes.h"
#include "nv2a_backend.h"
#include "nv2a_diag.h"
#include "nv2a_draw.h"
#include "nv2a_gl_internal.h"
#include "nv2a_gl_platform.h"
#include "nv2a_imm.h"
#include "nv2a_pace.h"
#include "nv2a_prof.h"
#include "nv2a_program.h"
#include "nv2a_psh.h"
#include "nv2a_regs.h"
#include "nv2a_surface.h"
#include "nv2a_tex_decode.h"
#include "nv2a_vc.h"
#include "nv2a_vsh.h"
#include "nv2a_wide.h"
#include "nv2a_widescreen.h"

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
    if (!nv2a_gl_reversed()) return f;
    switch (f) {
    case GL_LESS:    return GL_GREATER;
    case GL_LEQUAL:  return GL_GEQUAL;
    case GL_GREATER: return GL_LESS;
    case GL_GEQUAL:  return GL_LEQUAL;
    default:         return f;
    }
}

/* RECOMP_GL_STICKYLOG=1: every lit fixed-function draw with no normal
 * array, and the normal it inherits; and the fixed-function draws with
 * no diffuse array whose inherited diffuse is not white. */
static void probe_sticky_unset(uint32_t n)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    { static int nl;
      if (sw_given(SW_RECOMP_GL_STICKYLOG) && nl < 120 && regs->xf_mode == NV2A_XF_MODE_FIXED) {
          if (regs->ff_lighting && !regs->attr[2].size) {
              nl++;
              recomp_log("[STICKY] draw %u flip %u lit, no normal array: "
                      "normal (%.3f %.3f %.3f %.3f) n=%u\n", regs->draws, regs->flips,
                      regs->const_attr[2][0], regs->const_attr[2][1],
                      regs->const_attr[2][2], regs->const_attr[2][3], n);
          }
          if (!regs->attr[3].size && (regs->const_attr[3][0] != 1.0f || regs->const_attr[3][1] != 1.0f
                                  || regs->const_attr[3][2] != 1.0f || regs->const_attr[3][3] != 1.0f)) {
              nl++;
              recomp_log("[STICKY] draw %u flip %u %s, no diffuse array: "
                      "diffuse (%.3f %.3f %.3f %.3f)\n", regs->draws, regs->flips,
                      regs->ff_lighting ? "lit" : "unlit",
                      regs->const_attr[3][0], regs->const_attr[3][1],
                      regs->const_attr[3][2], regs->const_attr[3][3]);
          }
      } }
}

/* The debugging filters that leave a draw out, in turn, with texgen_note's
 * (RECOMP_GL_SKIP_TEXGEN) among them: 1 when one does. */
int draw_left_out(uint32_t n)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    /* RECOMP_GL_NO_TEX1: drop every draw that has a second texture stage.
     * JSRF paints its cel shading as a second blended pass over the same
     * geometry, so this shows what is underneath -- which separates "the base
     * pass is wrong" from "the overlay is covering it". */
    { const int no_t1 = sw_given(SW_RECOMP_GL_NO_TEX1);
      if (no_t1 && regs->tex[1].enabled) return 1; }
    /* RECOMP_GL_ONLY_UNTEX / _ONLY_TEX: show one half of the frame's draws.
     * Most of this screen is covered by geometry drawn with no texture stage
     * bound, and the question that matters is what that geometry IS -- the
     * city, which would mean we are losing its texture, or sky and effect
     * planes, which are meant to be flat. Drawing one set without the other
     * answers it in one frame. */
    { const int half = sw_given(SW_RECOMP_GL_ONLY_UNTEX) ? 1
                     : sw_given(SW_RECOMP_GL_ONLY_TEX)   ? 2 : 0;
      if (half == 1 && regs->psh.tex_bound[0]) return 1;
      if (half == 2 && !regs->psh.tex_bound[0]) return 1; }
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
      if (only_xf >= 0 && (long)regs->xf_mode != only_xf) return 1; }
    if (regs->xf_mode == NV2A_XF_MODE_FIXED && texgen_note(n)) return 1;
    /* RECOMP_GL_SKIPVOL=1 / =2 (a probe): leave out the shadow volumes drawn
     * by vertex programs (the characters') / by the fixed-function pipeline
     * (the scenery's): the batches that only count in the stencil buffer. */
    { const int sv = sw_int(SW_RECOMP_GL_SKIPVOL);
      if (sv && regs->stencil_en && regs->stencil_func == 0x207
          && (regs->stencil_op[2] == 0x1E02 || regs->stencil_op[2] == 0x1E03)
          && (sv == 1) == (regs->xf_mode != NV2A_XF_MODE_FIXED)) return 1; }
    /* RECOMP_GL_SKIP_LIT=1: leave out the fixed-function batches the T&L
     * unit lights (=ab: every other displayed frame), to see what they are. */
    { const char *k = sw_text(SW_RECOMP_GL_SKIP_LIT);
      const int sk = !k ? 0 : (*k == 'a' || *k == 'A') ? 2 : 1;
      if (sk && regs->xf_mode == NV2A_XF_MODE_FIXED && regs->ff_lighting
          && (sk == 1 || (regs->frames & 1u))) return 1; }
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
int draw_left_out_slot(int slot)
{
    const struct Nv2aProgSlot *pcache = program_slots();
    { const int only_a0 = sw_int(SW_RECOMP_GL_ONLY_A0);   /* -1 unless set */
      if (only_a0 >= 0 && (pcache[slot].uses_a0 ? 1 : 0) != only_a0) return 1; }
    return 0;
}

/* RECOMP_GL_STICKYLOG: the draws that read an inherited attribute value
 * different from the one the title last set -- everything the sticky
 * attributes change. A line each for the first few, then a count per
 * attribute every 120 flips. */
static void probe_sticky_inherited(uint32_t n, int slot, uint32_t const_mask)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    const struct Nv2aProgSlot *pcache = program_slots();
    uint32_t i;
    { const int sl = sw_given(SW_RECOMP_GL_STICKYLOG);
      static int nl; static uint32_t cnt[NUM_ATTRS], since = 0, any;
      if (sl && const_mask) {
          for (i = 0; i < NUM_ATTRS; i++) {
              if (!(const_mask & (1u << i))) continue;
              if (!memcmp(regs->const_attr[i], regs->const_set[i], sizeof regs->const_set[i])) continue;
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
                            regs->draws, regs->flips,
                            regs->xf_mode == NV2A_XF_MODE_FIXED ? "ff" : "prog", slot,
                            regs->prog_start, n, i,
                            regs->const_attr[i][0], regs->const_attr[i][1],
                            regs->const_attr[i][2], regs->const_attr[i][3],
                            regs->const_set[i][0], regs->const_set[i][1],
                            regs->const_set[i][2], regs->const_set[i][3]);
                    for (q = 0; q < NUM_ATTRS; q++)
                        if (regs->attr[q].size)
                            recomp_log(" v%d(t%u s%u)", q, regs->attr[q].type, regs->attr[q].size);
                    recomp_log(" inputs %04X\n", pcache[slot].inputs);
                    found = 0;
                    for (q = 0; q < nslots; q++) if (seen_slot[q] == slot) { found = 1; break; }
                    if (!found && nslots < 64) {
                        seen_slot[nslots++] = slot;
                        if (pcache[slot].dis) recomp_log("%s", pcache[slot].dis);
                    }
                } }
          }
      }
      if (sl && any && regs->flips - since >= 120u) {
          recomp_log("[STICKY] flips %u..%u, draws reading an inherited value:", since, regs->flips);
          for (i = 0; i < NUM_ATTRS; i++)
              if (cnt[i]) recomp_log(" attr%u=%u", i, cnt[i]);
          recomp_log("\n");
          memset(cnt, 0, sizeof cnt); any = 0; since = regs->flips;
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
    const struct Nv2aRegs *regs = nv2a_regs();
    { const int dc = sw_given(SW_RECOMP_GL_DMACENSUS); static uint64_t tri[5], nd[5], zwin, nzheap;
      static uint32_t dlast, mark;
      if (dc && !inl) {
          uint32_t off = regs->attr[0].offset; int cls;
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
      if (dc && regs->draws - dlast >= 200000u) {
          dlast = regs->draws;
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
    const struct Nv2aRegs *regs = nv2a_regs();
    const struct Nv2aProgSlot *pcache = program_slots();
    if ((dump_slot() >= 0 && slot == dump_slot())
     || (dump_big() > 0 && (long)out_n >= dump_big())) {
        static int done;
        const char *v = sw_text(SW_RECOMP_GL_DUMP_N), *x = sw_text(SW_RECOMP_GL_DUMP_XF);
        const long want_n = v ? atol(v) : 1, want_xf = x ? atol(x) : -1;
        if (done < want_n && (want_xf < 0 || (long)regs->xf_mode == want_xf)) {
            done++;
            recomp_log("===== slot %d, inputs %04X, prog_start %u, "
                    "xf_mode %u, %u verts =====\n",
                    slot, pcache[slot].inputs, regs->prog_start,
                    regs->xf_mode, out_n);
            /* The fixed-function pipeline keeps its matrices in the same
             * constant file the programs read, at slots the hardware fixes:
             * c[0..3] is the composite (model x view x projection) matrix,
             * c[58]/c[59] the viewport scale and offset. Printing them
             * unconditionally says whether a fixed-function batch has a real
             * matrix waiting for it or nothing at all. */
            { int k;
              for (k = 0; k < 4; k++)
                  recomp_log("  CMAT row %d  c[%d] = %12.4f %12.4f %12.4f %12.4f\n",
                          k, k, regs->u.c[k][0], regs->u.c[k][1],
                          regs->u.c[k][2], regs->u.c[k][3]);
              recomp_log("  VPSCL  c[58] = %12.4f %12.4f %12.4f %12.4f\n"
                              "  VPOFF  c[59] = %12.4f %12.4f %12.4f %12.4f\n"
                              "  T0MAT  c[68] = %12.4f %12.4f %12.4f %12.4f\n",
                      regs->u.c[58][0], regs->u.c[58][1], regs->u.c[58][2], regs->u.c[58][3],
                      regs->u.c[59][0], regs->u.c[59][1], regs->u.c[59][2], regs->u.c[59][3],
                      regs->u.c[68][0], regs->u.c[68][1], regs->u.c[68][2], regs->u.c[68][3]); }
            if (pcache[slot].dis) recomp_log("%s", pcache[slot].dis);
            else recomp_log("  (no disassembly kept)\n");
            recomp_log("----- constants this program names -----\n");
            if (pcache[slot].dis) {
                const char *q = pcache[slot].dis;
                int seen[NV2A_VSH_NUM_CONSTS];
                memset(seen, 0, sizeof seen);
                while ((q = strstr(q, "c[")) != NULL) {
                    int n = atoi(q + 2);
                    q += 2;
                    if (n >= 0 && n < NV2A_VSH_NUM_CONSTS && !seen[n]) {
                        seen[n] = 1;
                        recomp_log("  c[%3d] = %12.5f %12.5f %12.5f %12.5f\n",
                                n, regs->u.c[n][0], regs->u.c[n][1],
                                regs->u.c[n][2], regs->u.c[n][3]);
                    }
                }
            }
            /* A program that indexes the constant file through A0 reads
             * constants no "c[" in its text names: print the user range. */
            if (pcache[slot].uses_a0) {
                int n;
                recomp_log("----- c[96..135] (the program indexes through A0) -----\n");
                for (n = 96; n < 136 && n < NV2A_VSH_NUM_CONSTS; n++)
                    recomp_log("  c[%3d] = %12.5f %12.5f %12.5f %12.5f\n",
                            n, regs->u.c[n][0], regs->u.c[n][1], regs->u.c[n][2], regs->u.c[n][3]);
            }
            recomp_log("----- vertex 0 as fetched -----\n");
            { uint32_t j;
              for (j = 0; j < NUM_ATTRS; j++)
                  if (pcache[slot].inputs & (1u << j))
                      recomp_log("  v%-2u = %10.4f %10.4f %10.4f %10.4f"
                              "   (off=%08X type=%u size=%u stride=%u)\n", j,
                              vbuf[j * 4 + 0], vbuf[j * 4 + 1],
                              vbuf[j * 4 + 2], vbuf[j * 4 + 3],
                              regs->attr[j].offset, regs->attr[j].type,
                              regs->attr[j].size, regs->attr[j].stride); }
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
    const struct Nv2aRegs *regs = nv2a_regs();
    const struct Nv2aSurfaces *targets = nv2a_surfaces();
    const struct Nv2aProgSlot *pcache = program_slots();
    {
        static int shown;
        if (nv2a_gl_verbose() && shown < 6) {
            uint32_t j;
            shown++;
            if (nv2a_gl_is_opengl()) {
                GLint fb = 0, vp4[4] = {0,0,0,0}, cp = 0, va = 0;
                glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fb);
                glGetIntegerv(GL_VIEWPORT, vp4);
                glGetIntegerv(GL_CURRENT_PROGRAM, &cp);
                glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &va);
                recomp_log("  [GL] context: fbo=%d (ours %u) viewport=%d,%d %dx%d "
                        "program=%d vao=%d depth=%d blend=%d cull=%d scissor=%d\n",
                        fb, nv2a_gfx_gl_fbo(targets->rt), vp4[0], vp4[1], vp4[2], vp4[3], cp, va,
                        glIsEnabled(GL_DEPTH_TEST), glIsEnabled(GL_BLEND),
                        glIsEnabled(GL_CULL_FACE), glIsEnabled(GL_SCISSOR_TEST));
            }
            recomp_log("  [GL] draw prim=%u verts=%u inputs=%04X inline=%d\n",
                    regs->prim, out_n, pcache[slot].inputs, inl);
            for (j = 0; j < NUM_ATTRS; j++)
                if (regs->attr[j].size)
                    recomp_log("        v%u: off=%08X type=%u size=%u stride=%u\n",
                            j, regs->attr[j].offset, regs->attr[j].type,
                            regs->attr[j].size, regs->attr[j].stride);
            for (j = 0; j < 3 && j < out_n; j++)
                recomp_log("        vert%u v0=(%.3f %.3f %.3f %.3f)\n", j,
                        vbuf[j * stride_floats + 0], vbuf[j * stride_floats + 1],
                        vbuf[j * stride_floats + 2], vbuf[j * stride_floats + 3]);
            recomp_log("        c[0]=(%.3f %.3f %.3f %.3f) c[1]=(%.3f %.3f %.3f %.3f)\n",
                    regs->u.ff_mat[0][0], regs->u.ff_mat[0][1], regs->u.ff_mat[0][2], regs->u.ff_mat[0][3],
                    regs->u.c[1][0], regs->u.c[1][1], regs->u.c[1][2], regs->u.c[1][3]);
            recomp_log("        prog_start=%u\n", regs->prog_start);
            recomp_log("        c[96..99] rows: "
                    "(%.3f %.3f %.3f %.3f) (%.3f %.3f %.3f %.3f)\n",
                    regs->u.c[96][0], regs->u.c[96][1], regs->u.c[96][2], regs->u.c[96][3],
                    regs->u.c[97][0], regs->u.c[97][1], regs->u.c[97][2], regs->u.c[97][3]);
            { int nz = 0, first = -1, k;
              for (k = 0; k < NV2A_VSH_NUM_CONSTS; k++)
                  if (regs->u.c[k][0] || regs->u.c[k][1] || regs->u.c[k][2] || regs->u.c[k][3]) {
                      if (first < 0) first = k;
                      nz++;
                  }
              recomp_log("        %d non-zero constants, first at c[%d]; "
                      "const_load now %u, prog_load %u\n",
                      nz, first, regs->const_load, regs->prog_load); }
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
    const struct Nv2aRegs *regs = nv2a_regs();
    { static uint32_t seenz[24]; static int nseenz;
      uint32_t kz = nv2a_gl_fnv(&regs->u.z_clip[0], sizeof regs->u.z_clip)
                  ^ (uint32_t)(regs->u.vp_scale[2] * 7.0f)
                  ^ ((uint32_t)(regs->u.vp_off[2] * 13.0f) * KNUTH_HASH);
      int iz, freshz = 1;
      for (iz = 0; iz < nseenz; iz++) if (seenz[iz] == kz) { freshz = 0; break; }
      if (freshz && nseenz < 24) {
          seenz[nseenz++] = kz;
          recomp_log("  [DEPTH] #%d: clip %.1f..%.1f, viewport z scale "
                  "%.1f offset %.1f -> %s  (test %d func 0x%X write %d)\n",
                  nseenz, regs->u.z_clip[0], regs->u.z_clip[1],
                  regs->u.vp_scale[2], regs->u.vp_off[2],
                  regs->u.z_clip[1] > regs->u.z_clip[0] ? "uses CLIP_MIN/MAX"
                                                : "falls back to the viewport",
                  regs->depth_test, regs->depth_func, regs->depth_mask);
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
    const struct Nv2aRegs *regs = nv2a_regs();
    const struct Nv2aSurfaces *targets = nv2a_surfaces();
    { static uint32_t seen[16]; static int nseen;
      uint32_t k = nv2a_gl_fnv(&regs->u.vp_scale[0], sizeof regs->u.vp_scale)
                 ^ (nv2a_gl_fnv(&regs->u.vp_off[0], sizeof regs->u.vp_off) * FNV32_PRIME)
                 ^ (uint32_t)(regs->xf_mode * KNUTH_HASH);
      int i, fresh = 1;
      for (i = 0; i < nseen; i++) if (seen[i] == k) { fresh = 0; break; }
      if (fresh && nseen < 16) {
          seen[nseen++] = k;
          recomp_log(
              "  [GL] viewport #%d: scale (%.1f %.1f %.1f) offset (%.1f %.1f %.1f)"
              "  %s  surface 0x%08X %ux%u  %s\n",
              nseen, regs->u.vp_scale[0], regs->u.vp_scale[1], regs->u.vp_scale[2],
              regs->u.vp_off[0], regs->u.vp_off[1], regs->u.vp_off[2],
              regs->xf_mode == NV2A_XF_MODE_FIXED ? "fixed-function" : "program",
              regs->color_offset, targets->fbo_w, targets->fbo_h,
              regs->u.vp_scale[1] < 0.0f ? "y flips (normal)"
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
void draw_tint(const float *vbuf, uint32_t out_n, int slot, uint32_t stride_floats,
                      const int *attr_at)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    { const int tc = sw_given(SW_RECOMP_GL_TINTCLIP);
      if (tc && nv2a_gl_uses(slot, NV2A_U_DRAWTINT) && out_n >= 3
             && regs->xf_mode != NV2A_XF_MODE_FIXED) {
          Nv2aVshProgram vp;
          uint32_t pstart = regs->prog_start < NV2A_VSH_MAX_INSNS ? regs->prog_start : 0;
          int len = nv2a_vsh_decode(regs->prog + pstart * 4,
                                    (int)(NV2A_VSH_MAX_INSNS - pstart), &vp);
          int clipped = 0, ok = 0, k2; uint32_t vi2;
          for (vi2 = 0; vi2 < out_n && vi2 < 24; vi2++) {
              float vin[16][4], op[4];
              memset(vin, 0, sizeof vin);
              for (k2 = 0; k2 < NUM_ATTRS; k2++) {
                  if (attr_at[k2] >= 0)
                      memcpy(vin[k2], &vbuf[(size_t)vi2 * stride_floats
                                            + attr_at[k2]], 16);
                  else memcpy(vin[k2], regs->const_attr[k2], 16);
              }
              if (!nv2a_vsh_interp(&vp, vin, regs->u.c, op)) continue;
              /* The epilogue's own z mapping, mode 0: ndc.z from the clip
               * range, then compared against the clip volume in [-1,1]. */
              { float z01 = (regs->u.z_clip[1] > regs->u.z_clip[0])
                          ? (op[2] - regs->u.z_clip[0]) / (regs->u.z_clip[1] - regs->u.z_clip[0])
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
            if (regs->depth_func == 0x206)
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
            int fixed = (regs->xf_mode == NV2A_XF_MODE_FIXED);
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
            uint32_t i = regs->since_present;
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
void draw_probes_textures(const int srcslot[4])
{
    const struct Nv2aRegs *regs = nv2a_regs();
    struct Nv2aDrawDiagnostics *diag = nv2a_draw_diagnostics();
    { static int bump_said;
      int bump = 0, k;
      for (k = 1; k < 4; k++)
          if (regs->psh.tex_bound[k] && (regs->psh.tex_mode[k] == 6 || regs->psh.tex_mode[k] == 7)) bump = 1;
      if ((diag->pass_trace_until && regs->frames < diag->pass_trace_until)
       || (bump && bump_said < 12)) {
          char line[1400]; int len = 0;
          if (bump) bump_said++;
          len += snprintf(line + len, sizeof line - len,
                  "[PASS] f%u d%u surf %08X %ux%u prim %u n %u modes %05X blend %d %X/%X ztest %d cm %08X comb %08X |",
                  regs->frames, regs->draws, regs->color_offset, regs->clip_w, regs->clip_h, regs->prim,
                  regs->inline_count ? regs->inline_count : regs->idx_count,
                  regs->shader_stage_prog, regs->blend_enable, regs->blend_src, regs->blend_dst,
                  regs->depth_test, regs->color_mask, regs->psh.control);
          for (k = 0; k < 4; k++) {
              const TexStage *t = &regs->tex[k];
              if (!regs->psh.tex_bound[k]) continue;
              len += snprintf(line + len, sizeof line - len,
                      " t%d %08X %ux%u c%02X p%u f%08X a%08X %s", k, t->offset,
                      t->width, t->height, t->color, t->pitch, t->filter, t->addr,
                      srcslot[k] >= 0 ? "FBO" : "mem");
              if (regs->psh.tex_mode[k] == 6 || regs->psh.tex_mode[k] == 7)
                  len += snprintf(line + len, sizeof line - len,
                          " bump<-t%d m(%.4f %.4f %.4f %.4f) s%.3f o%.3f",
                          regs->psh.bump_src[k], t->bump_mat[0], t->bump_mat[1],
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
void draw_depth_views(Nv2aRenderState *rs, int slot, uint32_t out_n)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    const struct Nv2aProgSlot *pcache = program_slots();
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
          int a0 = (slot >= 0 && pcache[slot].uses_a0) ? 1 : 0, i;
          for (i = 0; i < ndc; i++)
              if (dc[i].t == regs->depth_test && dc[i].f == regs->depth_func
               && dc[i].m == regs->depth_mask && dc[i].a0 == a0
               && dc[i].surf == regs->color_offset
               && dc[i].cm == regs->color_mask
               && dc[i].wb == (int)regs->psh.w_buffer) break;
          if (i == ndc && ndc < DC) { dc[ndc].t = regs->depth_test;
              dc[ndc].f = regs->depth_func; dc[ndc].m = regs->depth_mask;
              dc[ndc].a0 = a0; dc[ndc].surf = regs->color_offset;
              dc[ndc].cm = regs->color_mask; dc[ndc].wb = (int)regs->psh.w_buffer;
              ndc++; }
          if (i < ndc) { dc[i].draws++; dc[i].tris += out_n / 3; }
          if (regs->draws - last >= 150000u) {
              last = regs->draws;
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
    const struct Nv2aRegs *regs = nv2a_regs();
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
                    regs->attr[0].offset, regs->attr[0].type, regs->attr[0].size,
                    regs->attr[0].stride, regs->depth_test, regs->depth_func,
                    regs->clear_zstencil);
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
    const struct Nv2aRegs *regs = nv2a_regs();
    { const int dz = sw_given(SW_RECOMP_GL_DUMP_Z); static int shown;
      if (dz && shown < 10 && out_n > 16 && attr_at[0] == 0
          && regs->xf_mode == NV2A_XF_MODE_FIXED && regs->draws > 20000) {
          const float *v = &vbuf[0];
          float px = v[0]*regs->u.ff_mat[0][0] + v[1]*regs->u.ff_mat[0][1]
                   + v[2]*regs->u.ff_mat[0][2] + v[3]*regs->u.ff_mat[0][3];
          float py = v[0]*regs->u.ff_mat[1][0] + v[1]*regs->u.ff_mat[1][1]
                   + v[2]*regs->u.ff_mat[1][2] + v[3]*regs->u.ff_mat[1][3];
          float pz = v[0]*regs->u.ff_mat[2][0] + v[1]*regs->u.ff_mat[2][1]
                   + v[2]*regs->u.ff_mat[2][2] + v[3]*regs->u.ff_mat[2][3];
          float pw = v[0]*regs->u.ff_mat[3][0] + v[1]*regs->u.ff_mat[3][1]
                   + v[2]*regs->u.ff_mat[3][2] + v[3]*regs->u.ff_mat[3][3];
          /* The whole batch, not one vertex, and only the vertices that
           * land on screen: an off-screen vertex sits at whatever the
           * projection does to something behind the camera, and averaging
           * those in says nothing about the depth range the scene occupies. */
          { uint32_t q; float zlo = 1e30f, zhi = -1e30f, wlo = 1e30f, whi = -1e30f; int on = 0;
            for (q = 0; q < out_n; q++) {
                const float *vv = &vbuf[q * stride_floats];
                float ax = vv[0]*regs->u.ff_mat[0][0] + vv[1]*regs->u.ff_mat[0][1]
                         + vv[2]*regs->u.ff_mat[0][2] + vv[3]*regs->u.ff_mat[0][3];
                float ay = vv[0]*regs->u.ff_mat[1][0] + vv[1]*regs->u.ff_mat[1][1]
                         + vv[2]*regs->u.ff_mat[1][2] + vv[3]*regs->u.ff_mat[1][3];
                float az = vv[0]*regs->u.ff_mat[2][0] + vv[1]*regs->u.ff_mat[2][1]
                         + vv[2]*regs->u.ff_mat[2][2] + vv[3]*regs->u.ff_mat[2][3];
                float aw = vv[0]*regs->u.ff_mat[3][0] + vv[1]*regs->u.ff_mat[3][1]
                         + vv[2]*regs->u.ff_mat[3][2] + vv[3]*regs->u.ff_mat[3][3];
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
                        (double)wlo, (double)whi, regs->psh.w_buffer ? "on" : "off");
          }
          if (!shown)
              recomp_log("  [Z] composite matrix rows:\n"
                  "  [Z]   (%.4f %.4f %.4f %.4f)\n"
                  "  [Z]   (%.4f %.4f %.4f %.4f)\n"
                  "  [Z]   (%.4f %.4f %.4f %.4f)\n"
                  "  [Z]   (%.4f %.4f %.4f %.4f)\n",
                  regs->u.ff_mat[0][0],regs->u.ff_mat[0][1],regs->u.ff_mat[0][2],regs->u.ff_mat[0][3],
                  regs->u.ff_mat[1][0],regs->u.ff_mat[1][1],regs->u.ff_mat[1][2],regs->u.ff_mat[1][3],
                  regs->u.ff_mat[2][0],regs->u.ff_mat[2][1],regs->u.ff_mat[2][2],regs->u.ff_mat[2][3],
                  regs->u.ff_mat[3][0],regs->u.ff_mat[3][1],regs->u.ff_mat[3][2],regs->u.ff_mat[3][3]);
          shown++;
          recomp_log("  [Z] xf=%u v0=(%.2f %.2f %.2f %.2f) -> "
                  "p=(%.2f %.2f %.4f %.4f)  p/w=(%.1f %.1f %.6f)  "
                  "ndc.z=%.6f\n", regs->xf_mode, v[0], v[1], v[2], v[3],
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
    const struct Nv2aRegs *regs = nv2a_regs();
    { const int mode_c = sw_given(SW_RECOMP_GL_CURTAIN);
      if (mode_c && out_n == 4 && regs->blend_enable
          && !regs->tex[0].enabled && !regs->tex[1].enabled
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
              if (regs->frames != cur_frame) {
                  if (per_frame > worst) worst = per_frame;
                  cur_frame = regs->frames; per_frame = 0; first_alpha = c[3];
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
                          regs->tex[0].enabled, regs->tex[0].offset,
                          regs->tex[0].width, regs->tex[0].height, regs->tex[0].format,
                          regs->tex[1].enabled, regs->tex[1].offset, regs->color_offset,
                          regs->stencil_en, regs->stencil_func, regs->stencil_ref,
                          regs->stencil_op[0], regs->stencil_op[1], regs->stencil_op[2],
                          regs->blend_src, regs->blend_dst, regs->depth_test, regs->depth_mask,
                          (unsigned)regs->depth_func, p0[2], p0[3], regs->color_mask);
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
    struct Nv2aDrawDiagnostics *diag = nv2a_draw_diagnostics();
    if (slot >= 0 && slot < SLOTCENSUS_MAX) diag->slot_draws[slot]++;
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
    const struct Nv2aRegs *regs = nv2a_regs();
    const struct Nv2aProgSlot *pcache = program_slots();
    { static struct { uint32_t surf; unsigned long mover, world; } cls[8];
      static int ncls; static double last_cls;
      int mover = (slot >= 0 && pcache[slot].uses_a0
                   && regs->xf_mode != NV2A_XF_MODE_FIXED);
      int ci;
      double now_cls = prof_probe_time();
      for (ci = 0; ci < ncls; ci++) if (cls[ci].surf == regs->color_offset) break;
      if (ci == ncls && ncls < 8) { cls[ncls].surf = regs->color_offset; ncls++; }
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
    const struct Nv2aRegs *regs = nv2a_regs();
    const struct Nv2aProgSlot *pcache = program_slots();
    if (slot >= 0 && pcache[slot].uses_a0 && out_n >= 3
        && regs->xf_mode != NV2A_XF_MODE_FIXED) {
        static double last_pos; static int per_burst;
        double now_pos = prof_probe_time();
        if (now_pos - last_pos > 5.0) { last_pos = now_pos; per_burst = 0; }
        if (per_burst < 4 && now_pos - last_pos < 0.25) {
            Nv2aVshProgram vp2;
            uint32_t ps2 = regs->prog_start < NV2A_VSH_MAX_INSNS ? regs->prog_start : 0;
            int len2 = nv2a_vsh_decode(regs->prog + ps2 * 4,
                                       (int)(NV2A_VSH_MAX_INSNS - ps2), &vp2);
            int q3, base3 = -1, a0s3[8], na3, k3;
            float vin3[16][4];
            for (q3 = 0; q3 < len2; q3++)
                if (vp2.insns[q3].rel_addr) { base3 = vp2.insns[q3].const_index; break; }
            if (base3 >= 0) {
                /* The draw's first vertex, converted here: a draw from the
                 * vertex cache has no converted copy in vbuf to read. */
                float v03[NUM_ATTRS * 4];
                vtx_convert(live, nlive, regs->idx[0], v03);
                memset(vin3, 0, sizeof vin3);
                for (k3 = 0; k3 < NUM_ATTRS; k3++) {
                    if (attr_at[k3] >= 0)
                        memcpy(vin3[k3], &v03[attr_at[k3]], 16);
                    else memcpy(vin3[k3], regs->const_attr[k3], 16);
                }
                na3 = nv2a_vsh_interp_a0(&vp2, vin3, regs->u.c, a0s3, 8);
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
                          else memcpy(dif3, regs->const_attr[3], 16);
                        recomp_log("  [MOVERPOS] slot %4d verts %4u A0=%d "
                                "c[%d] -> world (%.1f %.1f %.1f) | diffuse "
                                "(%.2f %.2f %.2f a=%.2f) | blend=%d(%04X/%04X) "
                                "alphatest=%d func=%04X ref=%.2f | depth=%d/%04X "
                                "write=%d | tex0=%d fmt=%08X %ux%u | surf=%08X "
                                "prim=%u cull=%d/%04X\n",
                                slot, out_n, a0s3[0], idx3,
                                regs->u.c[idx3][3], regs->u.c[idx3+1][3], regs->u.c[idx3+2][3],
                                dif3[0], dif3[1], dif3[2], dif3[3],
                                regs->blend_enable, regs->blend_src, regs->blend_dst,
                                regs->alpha_test, (unsigned)regs->alpha_func, regs->alpha_ref,
                                regs->depth_test, regs->depth_func, regs->depth_mask,
                                regs->tex[0].enabled, regs->tex[0].format,
                                regs->tex[0].width, regs->tex[0].height,
                                regs->color_offset, regs->prim,
                                regs->cull_enable, regs->cull_face); }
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
      double now_st = prof_probe_time();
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
    const struct Nv2aRegs *regs = nv2a_regs();
    struct Nv2aDrawDiagnostics *diag = nv2a_draw_diagnostics();
    const struct Nv2aProgSlot *pcache = program_slots();
    if (slot >= 0 && pcache[slot].uses_a0 && n >= 150
        && regs->xf_mode != NV2A_XF_MODE_FIXED) diag->frame_chars++;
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
    const struct Nv2aRegs *regs = nv2a_regs();
    { static double last_pipe; static unsigned long fixed_n, prog_n;
      static unsigned long fixed_big, prog_big;
      double now_pipe = prof_probe_time();
      if (regs->xf_mode == NV2A_XF_MODE_FIXED) {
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
    const struct Nv2aRegs *regs = nv2a_regs();
    const Nv2aGfx *gfx = nv2a_gl_device();
    const struct Nv2aSurfaces *targets = nv2a_surfaces();
    const struct Nv2aProgSlot *pcache = program_slots();
    struct Nv2aLastSet *last_set = program_last();
    { int is_mover = (slot >= 0 && pcache[slot].uses_a0
                      && regs->xf_mode != NV2A_XF_MODE_FIXED);
      static double last_box; static int box_mover, box_world;
      int probe_this = 0;
      { double now_box = prof_probe_time();
        if (now_box - last_box > 5.0) { last_box = now_box;
                                        box_mover = 0; box_world = 0; } }
      /* RECOMP_GL_CHARDIAG=1 turns on everything in this block. It runs a
       * CPU interpreter over sampled vertices, reads back occlusion queries
       * (a GPU stall) and prints a great deal, so it stays off in the build
       * that is actually played. */
      const int chardiag = sw_given(SW_RECOMP_GL_CHARDIAG);
      if (chardiag && out_n >= 3 && slot >= 0 && regs->xf_mode != NV2A_XF_MODE_FIXED
          /* Characters, not street furniture. Every burst so far was spent
           * on two-bone lamp posts and bollards, because they are drawn first
           * and the budget ran out before a skater arrived. A character batch
           * is hundreds of vertices; a prop is a few dozen. */
          && (is_mover ? (box_mover < 12 && out_n >= 150) : box_world < 8)) {
          Nv2aVshProgram vpb;
          uint32_t psb = regs->prog_start < NV2A_VSH_MAX_INSNS ? regs->prog_start : 0;
          int lenb = nv2a_vsh_decode(regs->prog + psb * 4,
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
                  else memcpy(vinb[kb], regs->const_attr[kb], 16);
              }
              nas = nv2a_vsh_interp_a0(&vpb, vinb, regs->u.c, a0s, 8);
              for (j = 0; j < nas; j++) {
                  int f, dup = 0;
                  for (f = 0; f < na0; f++)
                      if (a0seen[f] == a0s[j]) { dup = 1; break; }
                  if (!dup && na0 < 16) a0seen[na0++] = a0s[j];
              }
              if (!nv2a_vsh_interp(&vpb, vinb, regs->u.c, opb)) continue;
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
                n3[0] = (opb[0] - regs->u.vp_off[0])
                      / (regs->u.vp_scale[0] != 0.0f ? regs->u.vp_scale[0] : 1.0f);
                n3[1] = (opb[1] - regs->u.vp_off[1])
                      / (regs->u.vp_scale[1] != 0.0f ? regs->u.vp_scale[1] : 1.0f);
                n3[2] = (regs->u.z_clip[1] > regs->u.z_clip[0])
                      ? (opb[2] - regs->u.z_clip[0])
                        / (regs->u.z_clip[1] - regs->u.z_clip[0])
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
                        : regs->const_attr[0];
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
                    const Attr *ad = &regs->attr[a2];
                    if (attr_at[a2] >= 0)
                        recomp_log(" v%d=type%u/size%u/stride%u",
                                a2, ad->type, ad->size, ad->stride);
                    else if (pcache[slot].inputs & (1u << a2))
                        recomp_log(" v%d=const(%.2f %.2f %.2f %.2f)", a2,
                                regs->const_attr[a2][0], regs->const_attr[a2][1],
                                regs->const_attr[a2][2], regs->const_attr[a2][3]);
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
                              dn * 0.5f * (float)targets->fbo_h * wm / du);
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
                              else memcpy(vv[kk], regs->const_attr[kk], 16);
                          }
                          nas2 = nv2a_vsh_interp_a0(&vpb, vv, regs->u.c, a0s2, 8);
                          if (nas2 < 1) continue;
                          idx2 = base_p + a0s2[0];
                          if (idx2 < 0 || idx2 + 2 >= NV2A_VSH_NUM_CONSTS) continue;
                          for (a5 = 0; a5 < 3; a5++)
                              wp[a5] = regs->u.c[idx2+a5][0] * vv[0][0]
                                     + regs->u.c[idx2+a5][1] * vv[0][1]
                                     + regs->u.c[idx2+a5][2] * vv[0][2]
                                     + regs->u.c[idx2+a5][3];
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
                          const float *rw = regs->u.c[idx + r2];
                          len[r2] = sqrtf(rw[0]*rw[0] + rw[1]*rw[1] + rw[2]*rw[2]);
                      }
                      { const float *a = regs->u.c[idx], *b2 = regs->u.c[idx+1],
                                    *c2 = regs->u.c[idx+2];
                        det = a[0]*(b2[1]*c2[2] - b2[2]*c2[1])
                            - a[1]*(b2[0]*c2[2] - b2[2]*c2[0])
                            + a[2]*(b2[0]*c2[1] - b2[1]*c2[0]); }
                      recomp_log("  [BONES]     A0=%3d c[%3d..%3d] row"
                              " lengths %.3f %.3f %.3f det %+.3f | translation"
                              " (%.2f %.2f %.2f) | row3 (%.2f %.2f %.2f %.2f)\n",
                              a0seen[bi], idx, idx + 3,
                              len[0], len[1], len[2], det,
                              regs->u.c[idx][3], regs->u.c[idx+1][3], regs->u.c[idx+2][3],
                              regs->u.c[idx+3][0], regs->u.c[idx+3][1],
                              regs->u.c[idx+3][2], regs->u.c[idx+3][3]);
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
                    else memcpy(vin0[k0], regs->const_attr[k0], 16);
                }
                if (nv2a_vsh_interp(&vpb, vin0, regs->u.c, op0))
                    recomp_log("  [VPCHK] %-5s slot %4d | raw oPos (%.2f %.2f"
                            " %.1f w=%.3f) | c58 (%.2f %.2f %.1f %.2f) c59 (%.2f"
                            " %.2f %.1f %.2f) | regs scale (%.1f %.1f) off (%.1f"
                            " %.1f)\n", is_mover ? "MOVER" : "world", slot,
                            op0[0], op0[1], op0[2], op0[3],
                            regs->u.c[58][0], regs->u.c[58][1], regs->u.c[58][2], regs->u.c[58][3],
                            regs->u.c[59][0], regs->u.c[59][1], regs->u.c[59][2], regs->u.c[59][3],
                            regs->u.vp_scale[0], regs->u.vp_scale[1],
                            regs->u.vp_off[0], regs->u.vp_off[1]); }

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
                      else memcpy(vin1[k1], regs->const_attr[k1], 16);
                  }
                  if (nv2a_vsh_interp(&vpb, vin1, regs->u.c, op1)) wv = op1[3]; }
                if (is_mover && slot == 343
                    && ((wv > 0.0f && wv < 20.0f && shown_close < 2)
                     || (wv > 100.0f && shown_far < 1))) {
                    if (wv < 20.0f) shown_close++; else shown_far++;
                    recomp_log("===== CAMDUMP slot %d %s (vertex 0 w=%.2f)"
                            " =====\n", slot, wv < 20.0f ? "DIALOGUE" : "TITLE",
                            wv);
                    if (pcache[slot].dis) recomp_log("%s", pcache[slot].dis);
                    recomp_log("----- non-palette constants it names -----\n");
                    if (pcache[slot].dis) {
                        const char *q = pcache[slot].dis;
                        int seen2[NV2A_VSH_NUM_CONSTS];
                        memset(seen2, 0, sizeof seen2);
                        while ((q = strstr(q, "c[")) != NULL) {
                            int n2 = atoi(q + 2);
                            q += 2;
                            if (n2 >= 0 && n2 < 107 && !seen2[n2]) {
                                seen2[n2] = 1;
                                recomp_log("  c[%3d] = %12.5f %12.5f %12.5f"
                                        " %12.5f\n", n2, regs->u.c[n2][0],
                                        regs->u.c[n2][1], regs->u.c[n2][2], regs->u.c[n2][3]);
                            }
                        }
                    }
                    recomp_log("----- fixed-function composite (the world's"
                            " camera) -----\n");
                    { int r3;
                      for (r3 = 0; r3 < 4; r3++)
                          recomp_log("  ff[%d] = %12.5f %12.5f %12.5f"
                                  " %12.5f\n", r3, regs->u.ff_mat[r3][0],
                                  regs->u.ff_mat[r3][1], regs->u.ff_mat[r3][2],
                                  regs->u.ff_mat[r3][3]); }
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
                                  regs->u.c[ix][1], regs->u.c[ix+1][1], regs->u.c[ix+2][1],
                                  regs->u.c[ix][2], regs->u.c[ix+1][2], regs->u.c[ix+2][2],
                                  regs->u.c[ix][3], regs->u.c[ix+1][3], regs->u.c[ix+2][3]);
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
                          : regs->const_attr[0];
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
                              else memcpy(vv3[kk3], regs->const_attr[kk3], 16);
                          }
                          nas3 = nv2a_vsh_interp_a0(&vpb, vv3, regs->u.c, a0s3, 8);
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
                    else memcpy(vinc[kk2], regs->const_attr[kk2], 16);
                }
                nv2a_vsh_interp(&vpb, vinc, regs->u.c, opc);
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
                        regs->shader_stage_prog, regs->tex[0].enabled); }

              { int writes_fog = 0, q7;
                for (q7 = 0; q7 < lenb; q7++)
                    if ((vpb.insns[q7].mac_mask && vpb.insns[q7].mac_temp == NV2A_OREG_FOG)
                     || (vpb.insns[q7].out_mask && vpb.insns[q7].out_reg == NV2A_OREG_FOG))
                        { writes_fog = 1; break; }
                recomp_log("  [DIST] %-5s slot %4d verts %5u: distance"
                        " %.0f..%.0f | writes fog: %s | fog enable %d colour"
                        " %08X\n", is_mover ? "MOVER" : "world", slot,
                        out_n, wlo, whi, writes_fog ? "yes" : "NO",
                        regs->fog_enable, regs->fog_color); }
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
                      regs->blend_enable, regs->blend_src, regs->blend_dst,
                      regs->alpha_test, (unsigned)regs->alpha_func, regs->alpha_ref,
                      regs->depth_test, regs->depth_func, regs->depth_mask,
                      regs->tex[0].enabled, regs->cull_enable, regs->cull_face,
                      regs->front_face, regs->color_offset, regs->prim);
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
      if (nv2a_gl_is_opengl() && probe_this && !targets->lost && slot >= 0) {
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
              int af = regs->alpha_test ? (regs->alpha_func - 0x0200 + 1) : 0;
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
                  if (regs->depth_test) { glEnable(GL_DEPTH_TEST);
                                      glDepthFunc(depth_dir(gl_depth_func((uint32_t)regs->depth_func))); }
                  else glDisable(GL_DEPTH_TEST);
                  if (regs->cull_enable) glEnable(GL_CULL_FACE);
                  else glDisable(GL_CULL_FACE);
                  if (nv2a_gl_uses(slot, NV2A_U_ALPHAFUNC))
                      gfx->uniform_i(NV2A_U_ALPHAFUNC, af);
                  /* Every pass uses "greater than t" so the counts are
                   * directly comparable; culling stays off throughout so a
                   * back face does not masquerade as a transparent one. */
                  glDisable(GL_CULL_FACE);
                  if (nv2a_gl_uses(slot, NV2A_U_ALPHAFUNC))
                      gfx->uniform_i(NV2A_U_ALPHAFUNC, 0);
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
              if (regs->depth_test) { glEnable(GL_DEPTH_TEST);
                                  glDepthFunc(depth_dir(gl_depth_func((uint32_t)regs->depth_func))); }
              else glDisable(GL_DEPTH_TEST);
              glDepthMask(regs->depth_mask ? GL_TRUE : GL_FALSE);
              if (regs->blend_enable) { glEnable(GL_BLEND);
                                    glBlendFunc(gl_blend((uint32_t)regs->blend_src),
                                                gl_blend((uint32_t)regs->blend_dst)); }
              else glDisable(GL_BLEND);
              if (regs->cull_enable) glEnable(GL_CULL_FACE);
              else glDisable(GL_CULL_FACE);
              if (nv2a_gl_uses(slot, NV2A_U_ALPHAFUNC)) {
                  gfx->uniform_i(NV2A_U_ALPHAFUNC, af);
                  nv2a_gl_uni1f(NV2A_U_ALPHAREF, regs->alpha_ref);
              }
              glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
              /* And the device's own idea of the state, exactly as given. */
              gfx->state_invalidate();
              gfx->state(draw_render_state());
          }
      }

      /* The x-ray itself: draw the skinned batches a second time with every
       * per-fragment reject removed, so the picture on screen says the same
       * thing the counter above says. Off by default now that the counter
       * exists; RECOMP_GL_XRAY=1 turns it back on. */
      { const int xray = sw_int(SW_RECOMP_GL_XRAY);
        if (xray && is_mover && !targets->lost) {
            Nv2aRenderState xr = *draw_render_state();
            xr.blend_enable = 0;
            xr.cull_enable = 0;
            xr.depth_func = 0x0207;              /* ALWAYS */
            gfx->state(&xr);
            if (nv2a_gl_uses(slot, NV2A_U_ALPHAFUNC))
                gfx->uniform_i(NV2A_U_ALPHAFUNC, 0);
            PROF_T0(); gfx->draw(mode, out_n); PROF_ADD(draw);
            gfx->state_invalidate();
            last_set->alpha_func   = -1;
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
    const struct Nv2aRegs *regs = nv2a_regs();
    const Nv2aGfx *gfx = nv2a_gl_device();
    const struct Nv2aSurfaces *targets = nv2a_surfaces();
    struct Nv2aDrawDiagnostics *diag = nv2a_draw_diagnostics();
    { const char *h = sw_text(SW_RECOMP_GL_DARKHUNT), *ht = sw_text(SW_RECOMP_GL_DARKHUNT_TRIS);
      const int hunt = h ? atoi(h) : -1;
      int hunt_tris = ht ? atoi(ht) : -1;
      static uint32_t hunt_frame; static double prev_mean;
#define hunt_at diag->darkhunt_at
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
        if (after > 0 && regs->flips < (uint32_t)after) hunt_tris = hunt_tris; /* not yet */
        else if (hunt_tris > 0 && hunt_at < 0 && regs->frame_tris >= (uint32_t)hunt_tris
                 && (after <= 0 || regs->flips >= (uint32_t)after)) {
            hunt_at = (int)regs->frames + 1;
            recomp_log("  [DARK] present %u frame %u had %u triangles;"
                            " hunting frame %d\n",
                    regs->flips, regs->frames, regs->frame_tris, hunt_at);
        }
      }
      if (0 && hunt_tris > 0 && hunt_at < 0 && regs->frame_tris >= (uint32_t)hunt_tris) {
          hunt_at = (int)regs->frames + 1;   /* the next whole frame, from its start */
          recomp_log("  [DARK] frame %u had %u triangles; hunting frame %d\n",
                  regs->frames, regs->frame_tris, hunt_at);
      }
      if ((hunt >= 0 && (int)regs->frames == hunt)
       || (hunt_at >= 0 && (int)regs->frames == hunt_at)) {
          static uint8_t small[64 * 48 * 4];
          double m = 0.0; int q;
          /* One row every ph/48, one column every pw/64: a thumbnail without
           * a downscale pass. A readback cannot stride, so read a strip. */
          gfx->target_read(targets->rt, 0, (targets->fbo_ph ? targets->fbo_ph : targets->fbo_h) / 2,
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
                      hunt_frame, prev_mean, m, regs->xf_mode, out_n,
                      regs->blend_enable, regs->blend_src, regs->blend_dst,
                      regs->depth_test, regs->depth_func, regs->alpha_test, slot);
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
                    } else if (regs->const_attr[a][0] != 0.0f
                            || regs->const_attr[a][1] != 0.0f
                            || regs->const_attr[a][2] != 0.0f
                            || regs->const_attr[a][3] != 0.0f) {
                        recomp_log("  [DARK]   attr %-2d constant : "
                                "(%.3f %.3f %.3f %.3f)\n", a,
                                regs->const_attr[a][0], regs->const_attr[a][1],
                                regs->const_attr[a][2], regs->const_attr[a][3]);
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
                      if (!regs->tex[st].enabled) {
                          recomp_log("  [DARK]   tex %d: disabled\n", st);
                          continue;
                      }
                      surf = surface_texture(regs->tex[st].offset, 0, 0);
                      recomp_log("  [DARK]   tex %d: offset 0x%08X %ux%u "
                              "fmt 0x%08X -> %s\n", st,
                              regs->tex[st].offset, regs->tex[st].width,
                              regs->tex[st].height, regs->tex[st].format,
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
    const struct Nv2aRegs *regs = nv2a_regs();
    { const int on = sw_given(SW_RECOMP_GL_OBJMAT); static uint32_t seen[64]; static int nseen;
      if (on && slot >= 0 && nseen < 64 && out_n >= 3
             && regs->xf_mode != NV2A_XF_MODE_FIXED) {
          int i, fresh = 1;
          for (i = 0; i < nseen; i++) if (seen[i] == (uint32_t)slot) { fresh = 0; break; }
          if (fresh) {
              Nv2aVshProgram vp;
              uint32_t pstart = regs->prog_start < NV2A_VSH_MAX_INSNS ? regs->prog_start : 0;
              int len = nv2a_vsh_decode(regs->prog + pstart * 4,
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
                      const float *r3 = regs->u.c[base + 3];
                      for (k = 0; k < 4; k++)
                          recomp_log("           c[%3d] = %10.3f %10.3f "
                                  "%10.3f %10.3f\n", base + k,
                                  regs->u.c[base + k][0], regs->u.c[base + k][1],
                                  regs->u.c[base + k][2], regs->u.c[base + k][3]);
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
    const struct Nv2aRegs *regs = nv2a_regs();
    const struct Nv2aProgSlot *pcache = program_slots();
    { const int mv = sw_int(SW_RECOMP_GL_MOVERS); static int shown; static uint32_t last_frame = ~0u;
      if (regs->frames != last_frame) { last_frame = regs->frames; }
      if (mv > 0 && shown < mv && slot >= 0 && pcache[slot].uses_a0
          && out_n >= 3 && regs->xf_mode != NV2A_XF_MODE_FIXED) {
          Nv2aVshProgram vp;
          uint32_t pstart = regs->prog_start < NV2A_VSH_MAX_INSNS ? regs->prog_start : 0;
          int len = nv2a_vsh_decode(regs->prog + pstart * 4,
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
                  else memcpy(vin[k], regs->const_attr[k], 16);
              }
              if (!nv2a_vsh_interp(&vp, vin, regs->u.c, op)) continue;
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
                    else memcpy(vin2[k], regs->const_attr[k], 16);
                }
                na2 = nv2a_vsh_interp_a0(&vp, vin2, regs->u.c, a0s2, 8);
                if (na2 > 0) {
                    int idx = rel_base + a0s2[0];
                    recomp_log("  [MOVER]   A0=%d base=%d -> c[%d..%d]\n",
                            a0s2[0], rel_base, idx, idx + 3);
                    if (idx >= 0 && idx + 3 < NV2A_VSH_NUM_CONSTS) {
                        int r;
                        for (r = 0; r < 4; r++)
                            recomp_log("  [MOVER]     c[%3d] = %9.3f %9.3f "
                                    "%9.3f %9.3f\n", idx + r,
                                    regs->u.c[idx+r][0], regs->u.c[idx+r][1],
                                    regs->u.c[idx+r][2], regs->u.c[idx+r][3]);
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
            else memcpy(dif, regs->const_attr[3], 16);
            recomp_log("  [MOVER] draw %u slot %d verts %u: v0 ndc "
                  "(%.2f %.2f) w %.1f | diffuse (%.3f %.3f %.3f a=%.3f)%s | "
                  "blend=%d(%04X/%04X) alphatest=%d func=%04X ref=%.3f "
                  "depth=%d/%04X write=%d tex0=%d(fmt 0x%08X)\n",
                  regs->draws, slot, out_n, sx0, sy0, sw0,
                  dif[0], dif[1], dif[2], dif[3],
                  attr_at[3] >= 0 ? "" : " [constant]",
                  regs->blend_enable, regs->blend_src, regs->blend_dst,
                  regs->alpha_test, (unsigned)regs->alpha_func, regs->alpha_ref,
                  regs->depth_test, regs->depth_func, regs->depth_mask,
                  regs->tex[0].enabled, regs->tex[0].format);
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
    const struct Nv2aRegs *regs = nv2a_regs();
    const struct Nv2aProgSlot *pcache = program_slots();
    { const int wy = sw_given(SW_RECOMP_GL_WORLDY); static uint64_t hist[12]; static uint32_t wlast;
      static const float edges[11] = { -100,-20,-5,0,5,20,50,100,200,500,1000 };
      if (wy && slot >= 0 && pcache[slot].uses_a0 && out_n >= 3
             && regs->xf_mode != NV2A_XF_MODE_FIXED && (regs->draws & 1u) == 0) {
          Nv2aVshProgram vp;
          uint32_t pstart = regs->prog_start < NV2A_VSH_MAX_INSNS ? regs->prog_start : 0;
          int len = nv2a_vsh_decode(regs->prog + pstart * 4,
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
                  else memcpy(vin[k], regs->const_attr[k], 16);
              }
              na = nv2a_vsh_interp_a0(&vp, vin, regs->u.c, a0s, 8);
              if (na > 0) {
                  int idx = rel_base + a0s[0];
                  if (idx >= 0 && idx + 3 < NV2A_VSH_NUM_CONSTS) {
                      const float *r3 = regs->u.c[idx + 3];
                      /* only genuine affine world matrices */
                      if (fabsf(r3[0]) < 1e-4f && fabsf(r3[1]) < 1e-4f
                       && fabsf(r3[2]) < 1e-4f && fabsf(r3[3]-1.0f) < 1e-3f) {
                          float wyv = regs->u.c[idx + 1][3];   /* col 3 of row Y */
                          int b; for (b = 0; b < 11 && wyv >= edges[b]; b++) ;
                          hist[b]++;
                      }
                  }
              }
          }
      }
      if (wy && regs->draws - wlast >= 200000u) {
          int b; wlast = regs->draws;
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
    const struct Nv2aRegs *regs = nv2a_regs();
    struct Nv2aDrawDiagnostics *diag = nv2a_draw_diagnostics();
    const struct Nv2aProgSlot *pcache = program_slots();
    { const int wd = sw_given(SW_RECOMP_GL_DUMP_WORLD); static FILE *fp; static uint32_t start_flip; static int shot;
      if (wd && diag->world_dump_pending && !fp) {
          char name[256]; const char *pfx = sw_text(SW_RECOMP_GL_DUMP_FB);
          snprintf(name, sizeof name, "%s_world_%03d.txt", pfx ? pfx : "dump", shot++);
          fp = fopen(name, "w"); start_flip = regs->flips;
          if (fp) { int r;
              fprintf(fp, "# frame at flip %u draws %u\n", regs->flips, regs->draws);
              for (r = 103; r <= 106; r++)
                  fprintf(fp, "# c[%d] %.6g %.6g %.6g %.6g\n", r, regs->u.c[r][0], regs->u.c[r][1], regs->u.c[r][2], regs->u.c[r][3]);
              fprintf(fp, "# c[58] %.6g %.6g %.6g %.6g\n# c[59] %.6g %.6g %.6g %.6g\n",
                      regs->u.c[58][0], regs->u.c[58][1], regs->u.c[58][2], regs->u.c[58][3],
                      regs->u.c[59][0], regs->u.c[59][1], regs->u.c[59][2], regs->u.c[59][3]);
              fprintf(fp, "# columns: draw slot a0 matrix_base tex0 prim nverts | wx wy wz | sx sy sz sw | vx vy vz\n");
          }
      }
      if (fp && regs->flips - start_flip >= 3) { fclose(fp); fp = NULL; diag->world_dump_pending = 0; }
      /* The fixed-function half of the scene: the composite matrix and the
       * homogeneous result for the same vertex sample, so the two pipelines'
       * screen positions can be laid side by side. */
      if (fp && slot >= 0 && out_n >= 3 && regs->xf_mode == NV2A_XF_MODE_FIXED) {
          uint32_t step = out_n / 48, vtx; int r; if (!step) step = 1;
          fprintf(fp, "f %u %d %08X %u %u vpoff %.4g %.4g %.4g vpscl %.4g %.4g %.4g\n", regs->draws, slot,
                  regs->tex[0].offset, regs->prim, out_n, regs->u.vp_off[0], regs->u.vp_off[1], regs->u.vp_off[2],
                  regs->u.vp_scale[0], regs->u.vp_scale[1], regs->u.vp_scale[2]);
          for (r = 0; r < 4; r++)
              fprintf(fp, "m %.6g %.6g %.6g %.6g\n", regs->u.ff_mat[r][0], regs->u.ff_mat[r][1],
                      regs->u.ff_mat[r][2], regs->u.ff_mat[r][3]);
          for (vtx = 0; vtx < out_n; vtx += step) {
              const float *v = &vbuf[(size_t)vtx * stride_floats + (attr_at[0] >= 0 ? attr_at[0] : 0)];
              float p[4];
              for (r = 0; r < 4; r++)
                  p[r] = v[0]*regs->u.ff_mat[r][0] + v[1]*regs->u.ff_mat[r][1]
                       + v[2]*regs->u.ff_mat[r][2] + v[3]*regs->u.ff_mat[r][3];
              fprintf(fp, "w %.5g %.5g %.5g %.5g %.5g %.5g %.5g\n", p[0], p[1], p[2], p[3], v[0], v[1], v[2]);
          }
      }
      if (fp && slot >= 0 && out_n >= 3 && regs->xf_mode != NV2A_XF_MODE_FIXED) {
          Nv2aVshProgram vp;
          uint32_t pstart = regs->prog_start < NV2A_VSH_MAX_INSNS ? regs->prog_start : 0;
          int len = nv2a_vsh_decode(regs->prog + pstart * 4,
                                    (int)(NV2A_VSH_MAX_INSNS - pstart), &vp);
          int q, rel_base = -1, fixed_base = -1;
          for (q = 0; q < len; q++)
              if (vp.insns[q].rel_addr) { rel_base = vp.insns[q].const_index; break; }
          if (rel_base < 0 && pcache[slot].dis && strstr(pcache[slot].dis, "c[107]"))
              fixed_base = 107;
          if (rel_base >= 0 || fixed_base >= 0) {
              uint32_t step = out_n / 48; if (!step) step = 1;
              uint32_t vtx;
              fprintf(fp, "d %u %d %d %d %08X %u %u vpoff %.4g %.4g %.4g c59 %.4g %.4g %.4g c58 %.4g %.4g %.4g\n",
                      regs->draws, slot, rel_base >= 0,
                      rel_base >= 0 ? rel_base : fixed_base, regs->tex[0].offset, regs->prim, out_n,
                      regs->u.vp_off[0], regs->u.vp_off[1], regs->u.vp_off[2],
                      regs->u.c[59][0], regs->u.c[59][1], regs->u.c[59][2],
                      regs->u.c[58][0], regs->u.c[58][1], regs->u.c[58][2]);
              for (vtx = 0; vtx < out_n; vtx += step) {
                  float vin[16][4], op[4]; int k, base = fixed_base;
                  memset(vin, 0, sizeof vin);
                  for (k = 0; k < NUM_ATTRS; k++) {
                      if (attr_at[k] >= 0)
                          memcpy(vin[k], &vbuf[(size_t)vtx * stride_floats + attr_at[k]], 16);
                      else memcpy(vin[k], regs->const_attr[k], 16);
                  }
                  if (rel_base >= 0) {
                      int a0s[8], na = nv2a_vsh_interp_a0(&vp, vin, regs->u.c, a0s, 8);
                      if (na < 1) continue;
                      base = rel_base + a0s[0];
                  }
                  if (base < 0 || base + 3 >= NV2A_VSH_NUM_CONSTS) continue;
                  if (!nv2a_vsh_interp(&vp, vin, regs->u.c, op)) continue;
                  { const float *v = vin[0]; float w[3]; int r;
                    for (r = 0; r < 3; r++)
                        w[r] = regs->u.c[base+r][0]*v[0] + regs->u.c[base+r][1]*v[1]
                             + regs->u.c[base+r][2]*v[2] + regs->u.c[base+r][3]*v[3];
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
    const struct Nv2aRegs *regs = nv2a_regs();
    const struct Nv2aProgSlot *pcache = program_slots();
    { const char *dir = sw_text(SW_RECOMP_GL_CHARLOG); static uint32_t seen[64]; static int nseen;
      static uint32_t seen_prog[64], seen_psh[64]; static int nprog, npsh;
      if (dir && nseen < 40 && slot >= 0 && regs->xf_mode != NV2A_XF_MODE_FIXED
          && pcache[slot].uses_a0 && out_n >= 30 && !vc_vb) {
          uint32_t ph = psh_hash(), key, i;
          int q, found = 0, k;
          key = regs->prog_start * KNUTH_HASH ^ ph;
          for (i = 0; i < 4; i++) key = key * 31u + (regs->psh.tex_bound[i] ? regs->tex[i].offset : 0u);
          for (q = 0; q < nseen; q++) if (seen[q] == key) { found = 1; break; }
          if (!found) {
              Nv2aVshProgram vp;
              uint32_t pstart = regs->prog_start < NV2A_VSH_MAX_INSNS ? regs->prog_start : 0;
              int have_vp = nv2a_vsh_decode(regs->prog + pstart * 4, (int)(NV2A_VSH_MAX_INSNS - pstart), &vp) > 0;
              seen[nseen++] = key;
              recomp_log("[CHAR] #%d draw %u flip %u: prog start %u psh %08X n %u prim %u | blend %d %04X/%04X | alpha test %d func %X ref %.3f"
                              " | depth %d func %X mask %d | cull %d face %X | stages 0x%05X\n",
                      nseen - 1, regs->draws, regs->flips, regs->prog_start, ph, out_n, regs->prim, regs->blend_enable, regs->blend_src, regs->blend_dst,
                      regs->alpha_test, regs->alpha_func, regs->alpha_ref, regs->depth_test, regs->depth_func, regs->depth_mask,
                      regs->cull_enable, regs->cull_face, regs->shader_stage_prog);
              for (i = 0; i < 4; i++) {
                  recomp_log("[CHAR]   tex%u off %08X fmt %08X (colour %02X) %ux%u levels %u addr %08X ctl0 %08X filt %08X en %d bound %d mode %u\n",
                          i, regs->tex[i].offset, regs->tex[i].format, regs->tex[i].color, regs->tex[i].width, regs->tex[i].height, regs->tex[i].levels,
                          regs->tex[i].addr, regs->tex[i].control0, regs->tex[i].filter, regs->tex[i].enabled, regs->psh.tex_bound[i],
                          (unsigned)regs->psh.tex_mode[i]);
                  /* the texture itself, level 0, as the title stored it */
                  if (regs->psh.tex_bound[i] && regs->tex[i].width && regs->tex[i].height
                      && regs->tex[i].width <= 1024 && regs->tex[i].height <= 1024) {
                      uint32_t w = regs->tex[i].width, h = regs->tex[i].height;
                      uint8_t *rgba = (uint8_t *)malloc((size_t)w * h * 4);
                      if (rgba && decode_level(regs->tex[i].color, nv2a_gl_guest(nv2a_gl_resolve(regs->tex[i].offset)), w, h,
                                               regs->tex[i].pitch, rgba)) {
                          char nm[512]; FILE *f;
                          snprintf(nm, sizeof nm, "%s/char%02d_t%u_%08X_f%02X_%ux%u.ppm", dir, nseen - 1, i,
                                   regs->tex[i].offset, regs->tex[i].color, w, h);
                          f = fopen(nm, "wb");
                          if (f) { uint32_t p; fprintf(f, "P6\n%u %u\n255\n", w, h);
                                   for (p = 0; p < w * h; p++) { fwrite(rgba + p * 4, 1, 3, f); } fclose(f); }
                          snprintf(nm, sizeof nm, "%s/char%02d_t%u_%08X_alpha.pgm", dir, nseen - 1, i, regs->tex[i].offset);
                          f = fopen(nm, "wb");
                          if (f) { uint32_t p; fprintf(f, "P5\n%u %u\n255\n", w, h);
                                   for (p = 0; p < w * h; p++) { fputc(rgba[p * 4 + 3], f); } fclose(f); }
                      }
                      free(rgba);
                  }
              }
              recomp_log("[CHAR]   combiners control %08X final %08X %08X c0 %08X c1 %08X\n", regs->psh.control,
                      regs->psh.final_abcd, regs->psh.final_efg, regs->psh.final_c0, regs->psh.final_c1);
              for (k = 0; k < (int)(regs->psh.control & 0xF) && k < NV2A_PSH_STAGES; k++)
                  recomp_log("[CHAR]   stage %d rgb icw %08X ocw %08X | alpha icw %08X ocw %08X | c0 %08X c1 %08X\n",
                          k, regs->psh.rgb_icw[k], regs->psh.rgb_ocw[k], regs->psh.alpha_icw[k], regs->psh.alpha_ocw[k], regs->psh.c0[k], regs->psh.c1[k]);
              if (have_vp) {
                  uint32_t v;
                  for (v = 0; v < out_n && v < 3; v++) {
                      float vin[16][4], op[4]; int a;
                      memset(vin, 0, sizeof vin);
                      for (a = 0; a < NUM_ATTRS; a++) {
                          if (attr_at[a] >= 0) memcpy(vin[a], &vbuf[(size_t)v * stride_floats + attr_at[a]], 16);
                          else memcpy(vin[a], regs->const_attr[a], 16);
                      }
                      if (nv2a_vsh_interp(&vp, vin, regs->u.c, op))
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
              for (q = 0; q < nprog; q++) if (seen_prog[q] == regs->prog_start) break;
              if (q == nprog && nprog < 64 && have_vp) {
                  static char dis[16384];
                  seen_prog[nprog++] = regs->prog_start;
                  if (nv2a_vsh_disasm(&vp, dis, sizeof dis)) recomp_log("[CHAR] ----- program at %u -----\n%s", regs->prog_start, dis);
              }
              for (q = 0; q < npsh; q++) if (seen_psh[q] == ph) break;
              if (q == npsh && npsh < 64) {
                  char *fs = (char *)malloc(96 * 1024);
                  seen_psh[npsh++] = ph;
                  if (fs && nv2a_psh_emit_glsl(&regs->psh, fs, 96 * 1024))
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
    const struct Nv2aRegs *regs = nv2a_regs();
    { const char *v = sw_text(SW_RECOMP_GL_SPY_TEX);
      const uint32_t spy = v ? (uint32_t)strtoul(v, 0, 16) : 0; static int shown;
      if (spy && shown < 4 && slot >= 0 && regs->tex[0].offset == spy
          && regs->xf_mode != NV2A_XF_MODE_FIXED) {
          int i; char *fs;
          /* Only the magnified ones: vertex 0 well outside the screen. */
          { Nv2aVshProgram vq; float vin[16][4], op[4]; int k;
            uint32_t pstart = regs->prog_start < NV2A_VSH_MAX_INSNS ? regs->prog_start : 0;
            if (nv2a_vsh_decode(regs->prog + pstart * 4, (int)(NV2A_VSH_MAX_INSNS - pstart), &vq) <= 0) goto spy_done;
            memset(vin, 0, sizeof vin);
            for (k = 0; k < NUM_ATTRS; k++) {
                if (attr_at[k] >= 0) memcpy(vin[k], &vbuf[attr_at[k]], 16);
                else memcpy(vin[k], regs->const_attr[k], 16);
            }
            if (!nv2a_vsh_interp(&vq, vin, regs->u.c, op)) goto spy_done;
            if (fabsf(op[0] - 320.0f) < 900.0f && fabsf(op[1] - 240.0f) < 700.0f) goto spy_done; }
          fs = (char *)malloc(96 * 1024);
          shown++;
          recomp_log("  [SPY] draw %u flip %u surf %08X xf %u slot %d prim %u n %u | blend %d %04X/%04X | alpha test %d func %X ref %.3f"
                          " | depth %d func %X mask %d | cull %d face %X | colour mask %08X | stages prog 0x%05X | fog en %u mode %u col %08X\n",
                  regs->draws, regs->flips, regs->color_offset, regs->xf_mode, slot, regs->prim, out_n, regs->blend_enable, regs->blend_src, regs->blend_dst,
                  regs->alpha_test, regs->alpha_func, regs->alpha_ref, regs->depth_test, regs->depth_func, regs->depth_mask,
                  regs->cull_enable, regs->cull_face, regs->color_mask, regs->shader_stage_prog, regs->fog_enable, regs->fog_mode, regs->fog_color);
          for (i = 0; i < 4; i++)
              recomp_log("  [SPY]   tex%d off %08X fmt %08X addr %08X ctl0 %08X ctl1 %08X filt %08X rect %08X en %d %ux%u bound %d\n",
                      i, regs->tex[i].offset, regs->tex[i].format, regs->tex[i].addr, regs->tex[i].control0, regs->tex[i].control1,
                      regs->tex[i].filter, regs->tex[i].image_rect, regs->tex[i].enabled, regs->tex[i].width, regs->tex[i].height, regs->psh.tex_bound[i]);
          recomp_log("  [SPY]   combiner control %08X final %08X %08X\n", regs->psh.control, regs->psh.final_abcd, regs->psh.final_efg);
          for (i = 0; i < (int)(regs->psh.control & 0xF) && i < NV2A_PSH_STAGES; i++)
              recomp_log("  [SPY]   stage %d rgb icw %08X ocw %08X | alpha icw %08X ocw %08X | c0 %08X c1 %08X\n",
                      i, regs->psh.rgb_icw[i], regs->psh.rgb_ocw[i], regs->psh.alpha_icw[i], regs->psh.alpha_ocw[i], regs->psh.c0[i], regs->psh.c1[i]);
          if (regs->xf_mode != NV2A_XF_MODE_FIXED) {
              Nv2aVshProgram vp; static char dis[16384];
              uint32_t pstart = regs->prog_start < NV2A_VSH_MAX_INSNS ? regs->prog_start : 0;
              if (nv2a_vsh_decode(regs->prog + pstart * 4, (int)(NV2A_VSH_MAX_INSNS - pstart), &vp) > 0
               && nv2a_vsh_disasm(&vp, dis, sizeof dis))
                  recomp_log("%s", dis);
              recomp_log("  [SPY]   c97 %.3g %.3g %.3g %.3g  c96 %.3g %.3g %.3g %.3g\n",
                      regs->u.c[97][0], regs->u.c[97][1], regs->u.c[97][2], regs->u.c[97][3], regs->u.c[96][0], regs->u.c[96][1], regs->u.c[96][2], regs->u.c[96][3]);
              { int r; for (r = 103; r <= 110; r++)
                    recomp_log("  [SPY]   c%d %.6g %.6g %.6g %.6g\n", r, regs->u.c[r][0], regs->u.c[r][1], regs->u.c[r][2], regs->u.c[r][3]); }
              recomp_log("  [SPY]   zclip %.1f..%.1f  zminmax ctl %08X  vpscale %.1f %.1f %.1f  vpoff %.2f %.2f %.2f\n",
                      regs->u.z_clip[0], regs->u.z_clip[1], regs->zminmax, regs->u.vp_scale[0], regs->u.vp_scale[1], regs->u.vp_scale[2],
                      regs->u.vp_off[0], regs->u.vp_off[1], regs->u.vp_off[2]);
              { uint32_t v; for (v = 0; v < out_n && v < 6; v++) {
                    float vin[16][4], op[4]; int k;
                    memset(vin, 0, sizeof vin);
                    for (k = 0; k < NUM_ATTRS; k++) {
                        if (attr_at[k] >= 0) memcpy(vin[k], &vbuf[(size_t)v * stride_floats + attr_at[k]], 16);
                        else memcpy(vin[k], regs->const_attr[k], 16);
                    }
                    if (nv2a_vsh_interp(&vp, vin, regs->u.c, op))
                        recomp_log("  [SPY]   oPos[%u] = %.4g %.4g %.6g %.4g  (z/2^24 = %.4g)\n", v, op[0], op[1], op[2], op[3], op[2] / 16777215.0f);
              } }
          }
          if (fs && nv2a_psh_emit_glsl(&regs->psh, fs, 96 * 1024)) recomp_log("----- fragment shader -----\n%s\n", fs);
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
    const struct Nv2aRegs *regs = nv2a_regs();
    { const int hg = sw_given(SW_RECOMP_GL_HUGE); static int shown;
      if (hg && shown < 40 && slot >= 0 && out_n >= 3 && out_n <= 96
             && regs->xf_mode != NV2A_XF_MODE_FIXED) {
          Nv2aVshProgram vp;
          uint32_t pstart = regs->prog_start < NV2A_VSH_MAX_INSNS ? regs->prog_start : 0;
          int len = nv2a_vsh_decode(regs->prog + pstart * 4,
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
                      else memcpy(vin[k], regs->const_attr[k], 16);
                  }
                  if (!vtx) memcpy(v0first, vin[0], 16);
                  if (!nv2a_vsh_interp(&vp, vin, regs->u.c, op)) continue;
                  ok++;
                  if (op[0] < lo[0]) { lo[0] = op[0]; } if (op[0] > hi[0]) { hi[0] = op[0]; }
                  if (op[1] < lo[1]) { lo[1] = op[1]; } if (op[1] > hi[1]) { hi[1] = op[1]; }
                  if (op[3] < wlo) { wlo = op[3]; } if (op[3] > whi) { whi = op[3]; }
              }
              if (ok && regs->draws > 30000 && (hi[0] - lo[0] > 2700.0f || hi[1] - lo[1] > 2000.0f
                         || lo[0] < -2000.0f || hi[0] > 3000.0f || lo[1] < -2000.0f || hi[1] > 3000.0f)) {
                  shown++;
                  recomp_log("  [HUGE] draw %u flip %u surf %08X slot %d prim %u n %u: x %.0f..%.0f y %.0f..%.0f w %.3g..%.3g"
                                  " | v0 %.4g %.4g %.4g %.4g | tex0 %08X %ux%u en%d | vpoff %.1f %.1f c59 %.1f %.1f c58 %.1f %.1f"
                                  " | blend %d alpha %d ztest %d prog %d insns\n",
                          regs->draws, regs->flips, regs->color_offset, slot, regs->prim, out_n, lo[0], hi[0], lo[1], hi[1], wlo, whi,
                          v0first[0], v0first[1], v0first[2], v0first[3],
                          regs->tex[0].offset, regs->tex[0].width, regs->tex[0].height, regs->tex[0].enabled,
                          regs->u.vp_off[0], regs->u.vp_off[1], regs->u.c[59][0], regs->u.c[59][1], regs->u.c[58][0], regs->u.c[58][1],
                          regs->blend_enable, regs->alpha_test, regs->depth_test, len);
                  recomp_log("  [HUGE]   c97 %.3g %.3g %.3g %.3g | blend %04X/%04X | alpha func %X ref %.2f | depth func %X mask %d | stages 0x%05X | cull %d | tex0 fmt %02X\n",
                          regs->u.c[97][0], regs->u.c[97][1], regs->u.c[97][2], regs->u.c[97][3],
                          regs->blend_src, regs->blend_dst, regs->alpha_func, regs->alpha_ref, regs->depth_func, regs->depth_mask,
                          regs->shader_stage_prog, regs->cull_enable, regs->tex[0].format & 0xFF);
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
    const struct Nv2aRegs *regs = nv2a_regs();
    const struct Nv2aProgSlot *pcache = program_slots();
    { const int dcen = sw_given(SW_RECOMP_GL_DISTCENSUS);
      static uint64_t dw[2][8], dn[2][8]; static uint32_t dlast;
      static const float edges[7] = { 50, 100, 200, 400, 800, 1600, 3200 };
      if (dcen && slot >= 0 && out_n >= 3 && (regs->draws & 3u) == 0
             && regs->xf_mode != NV2A_XF_MODE_FIXED) {
          Nv2aVshProgram vp;
          uint32_t pstart = regs->prog_start < NV2A_VSH_MAX_INSNS ? regs->prog_start : 0;
          int len = nv2a_vsh_decode(regs->prog + pstart * 4,
                                    (int)(NV2A_VSH_MAX_INSNS - pstart), &vp);
          if (len > 0) {
              float vin[16][4], op[4]; int k2, cls, b;
              memset(vin, 0, sizeof vin);
              for (k2 = 0; k2 < NUM_ATTRS; k2++) {
                  if (attr_at[k2] >= 0)
                      memcpy(vin[k2], &vbuf[(size_t)(out_n / 2) * stride_floats
                                            + attr_at[k2]], 16);
                  else
                      memcpy(vin[k2], regs->const_attr[k2], 16);
              }
              if (nv2a_vsh_interp(&vp, vin, regs->u.c, op)) {
                  float w = op[3] < 0 ? -op[3] : op[3];
                  cls = pcache[slot].uses_a0 ? 1 : 0;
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
                    if (regs->draws - dlast >= 200000u - 4u) {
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
                                    pcache[ps[best].slot].uses_a0 ? "A0" : "  ");
                            for (i = 0; i < 8; i++)
                                recomp_log(" %7llu", (unsigned long long)ps[best].tri[i]);
                            recomp_log(" | %5u verts | w %.0f\n",
                                    ps[best].maxn, ps[best].maxw);
                        }
                    } }
              }
          }
      }
      if (dcen && regs->draws - dlast >= 200000u) {
          int c, b;
          dlast = regs->draws;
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
    const struct Nv2aRegs *regs = nv2a_regs();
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
             && regs->xf_mode != NV2A_XF_MODE_FIXED) {
          if (pr_nseen < 12) pr_seen[pr_nseen++] = (uint32_t)slot;
          Nv2aVshProgram vp;
          uint32_t pstart = regs->prog_start < NV2A_VSH_MAX_INSNS ? regs->prog_start : 0;
          int len = nv2a_vsh_decode(regs->prog + pstart * 4,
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
                          memcpy(vin[k2], regs->const_attr[k2], 4 * sizeof(float));
                  }
                  if (!nv2a_vsh_interp(&vp, vin, regs->u.c, op)) continue;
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
    const struct Nv2aRegs *regs = nv2a_regs();
    const struct Nv2aProgSlot *pcache = program_slots();
    { const int on = sw_given(SW_RECOMP_GL_SKINDBG); static int shown;
      static uint64_t a0_draws, a0_bad; static uint32_t last_report;
      static uint64_t g_a0_hist[9];
      if (on && slot >= 0 && pcache[slot].uses_a0) a0_draws++;
      if (on && regs->draws - last_report >= 200000u) {
          int hb;
          last_report = regs->draws;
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
      if (on && slot >= 0 && pcache[slot].uses_a0 && out_n >= 8
             && regs->xf_mode != NV2A_XF_MODE_FIXED) {
          Nv2aVshProgram vp;
          uint32_t pstart = regs->prog_start < NV2A_VSH_MAX_INSNS ? regs->prog_start : 0;
          int len = nv2a_vsh_decode(regs->prog + pstart * 4,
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
                          memcpy(vin[k], regs->const_attr[k], 4 * sizeof(float));
                  }
                  na = nv2a_vsh_interp_a0(&vp, vin, regs->u.c, a0s, 8);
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
                      r = regs->u.c[idx + 3];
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
                                  memcpy(vin2[kq], regs->const_attr[kq], 16);
                          }
                          na2 = nv2a_vsh_interp_a0(&vp, vin2, regs->u.c, a2, 8);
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
                          "is c[%d] -- %s\n", regs->draws, out_n, slot, rel_base,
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
                            si = regs->idx[(d / 6) * 4 + qq[d % 6]];
                        } else if (fan_expand == 2) {
                            static const uint32_t qq[6] = { 0, 1, 3, 3, 2, 0 };
                            si = regs->idx[(d / 6) * 2 + qq[d % 6]];
                        } else {
                            si = regs->idx[d];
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
                      uint32_t ii = (regs->prim == 8 && regs->idx_count >= 2)
                                  ? (uint32_t)((dd / 6) * 2) + qq2[dd % 6]
                                  : (uint32_t)dd;
                      bad_si = (dd >= 0 && ii < regs->idx_count) ? regs->idx[ii] : 0u; }
                    for (q2 = 0; q2 < regs->idx_count; q2++)
                        if (regs->idx[q2] > max_si) max_si = regs->idx[q2];
                    recomp_log("         batch uses source indices up to "
                            "%u across %u of them; the failing one is %u\n",
                            max_si, regs->idx_count, bad_si);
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
                              q = nv2a_gl_guest(nv2a_gl_resolve(regs->attr[live[k4].idx].offset))
                                + (size_t)bad_si * st;
                              recomp_log("  %u:(%u %u %u %u)%s",
                                      st, q[0], q[1], q[2], q[3],
                                      dstride == 0 ? "<-declared" : "");
                          }
                          recomp_log("\n");
                      } }
                    for (k3 = 0; k3 < nlive; k3++) {
                        uint32_t off = regs->attr[live[k3].idx].offset;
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
                                  "%9.3f %9.3f)\n", c, regs->u.c[c][0],
                                  regs->u.c[c][1], regs->u.c[c][2], regs->u.c[c][3]);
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
    const struct Nv2aRegs *regs = nv2a_regs();
    const struct Nv2aProgSlot *pcache = program_slots();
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
          if (atov >= 0 && shown < 6 && (long)regs->flips >= atov
           && regs->u.vp_off[0] < 100.0f && out_n >= 40
           && regs->blend_enable && regs->blend_src == 0x0302
           && regs->tex[0].enabled)
              at = (long)regs->draws; }
        { const char *s = sw_text(SW_RECOMP_GL_STATE_AT_SINCE);
          const long atsince = s ? atol(s) : -1;
          /* RECOMP_GL_STATE_AT_SEC=<s>: only from s seconds after the
           * renderer started -- a gate by time, for a phase whose draw
           * counts are not known in advance. */
          static double atsec = -2.0, t0;
          if (atsec == -2.0) { const char *v = sw_text(SW_RECOMP_GL_STATE_AT_SEC);
                               atsec = v ? atof(v) : -1.0; t0 = mono_now(); }
          if (atsince >= 0) {
              if ((long)regs->since_present == atsince && shown < 6
               && (at3d < 0 || (long)regs->draws_3d >= at3d)
               && (atsec < 0 || mono_now() - t0 >= atsec))
                  at = (long)regs->draws;
          } else if (at3d >= 0 && (long)regs->draws_3d >= at3d && shown < 6) {
              at = (long)regs->draws;
          } }
        /* By presented frame, for the parts of a title that are a handful of
         * draws each -- a logo screen never reaches a draw or scene-draw count
         * worth naming, but it always has a frame number. */
        if (atflip >= 0 && (long)regs->flips >= atflip && shown < 6) at = (long)regs->draws;
        /* By batch size: the geometry that covers the screen is the geometry
         * with the most vertices in it, whatever phase the title is in. */
        if (atverts >= 0 && (long)out_n >= atverts && shown < 6) at = (long)regs->draws;
        /* By which inputs the program reads: the family that renders flat is
         * identified by its input mask, and nothing else about the draw
         * distinguishes it from the family beside it that renders correctly. */
        { const char *v = sw_text(SW_RECOMP_GL_STATE_AT_INPUTS);
          const long atin = v ? strtol(v, 0, 16) : -1;
          if (atin >= 0 && (long)pcache[slot].inputs == atin && shown < 6)
              at = (long)regs->draws; }
        if (at >= 0 && (long)regs->draws >= at && shown < 6) {
            shown++;
            recomp_log(
                "  [GL] draw#%u prim=%u verts=%u prog=%d tex(off=%08X %ux%u "
                "fmt=%02X en=%d ctl0=%08X) alpha(t=%d f=%04X ref=%.2f) "
                "blend(%d %04X %04X) depth(t=%d f=%04X m=%d) surf=%08X "
                "clear=%08X z=%08X\n",
                regs->draws, regs->prim, out_n, slot, regs->tex[0].offset, regs->tex[0].width,
                regs->tex[0].height, regs->tex[0].color, regs->tex[0].enabled,
                regs->tex[0].control0, regs->alpha_test, regs->alpha_func, regs->alpha_ref,
                regs->blend_enable, regs->blend_src, regs->blend_dst, regs->depth_test,
                regs->depth_func, regs->depth_mask, regs->color_offset, regs->clear_color,
                regs->clear_zstencil);
            { uint32_t st;
              for (st = 0; st < 4; st++)
                  if (regs->tex[st].enabled || regs->tex[st].offset)
                      recomp_log("        tex%u off=%08X %ux%u fmt=%02X "
                              "en=%d pitch=%u ctl0=%08X ctl1=%08X filt=%08X "
                              "src=%s\n",
                              st, regs->tex[st].offset, regs->tex[st].width,
                              regs->tex[st].height, regs->tex[st].color,
                              regs->tex[st].enabled, regs->tex[st].pitch,
                              regs->tex[st].control0, regs->tex[st].control1,
                              regs->tex[st].filter,
                              /* Which of the two ways this stage gets its
                               * pixels. A stage reading a surface the title
                               * rendered into is render-to-texture, and an
                               * empty one there looks exactly like a texture
                               * that decoded to black. */
                              surface_texture(regs->tex[st].offset, 0, 0)
                                  ? "surface" : "memory"); }
            /* The combiner wiring for this draw, at the draw rather than at
             * shader-compile time: a program compiles once and is cached, so
             * by the time the phase under investigation arrives there is no
             * compile left to hook. */
            { uint32_t k;
              recomp_log("        combiners: %u stage(s) ctl %08X "
                      "final %08X/%08X\n",
                      (unsigned)(regs->psh.control & 0xF), regs->psh.control,
                      regs->psh.final_abcd, regs->psh.final_efg);
              for (k = 0; k < (regs->psh.control & 0xF) && k < NV2A_PSH_STAGES; k++)
                  recomp_log("          stage %u: rgb %08X -> %08X | "
                          "a %08X -> %08X | c0 %08X c1 %08X\n",
                          k, regs->psh.rgb_icw[k], regs->psh.rgb_ocw[k],
                          regs->psh.alpha_icw[k], regs->psh.alpha_ocw[k],
                          regs->psh.c0[k], regs->psh.c1[k]); }
            recomp_log("        viewport scale=(%.2f %.2f %.2f %.2f) "
                    "offset=(%.2f %.2f %.2f %.2f)\n",
                    regs->u.vp_scale[0], regs->u.vp_scale[1], regs->u.vp_scale[2], regs->u.vp_scale[3],
                    regs->u.vp_off[0], regs->u.vp_off[1], regs->u.vp_off[2], regs->u.vp_off[3]);
            {
                uint32_t j;
                recomp_log("        program inputs=%04X, arrays:",
                        pcache[slot].inputs);
                for (j = 0; j < NUM_ATTRS; j++)
                    if (regs->attr[j].size)
                        recomp_log(" v%u(t%u s%u st%u)", j, regs->attr[j].type,
                                regs->attr[j].size, regs->attr[j].stride);
                recomp_log("\n");
                /* Every attribute the program reads, as the title described
                 * it -- including the ones it described as absent. "Never
                 * mentioned" and "mentioned, size zero" are different bugs. */
                for (j = 0; j < NUM_ATTRS; j++)
                    if (pcache[slot].inputs & (1u << j))
                        recomp_log("        v%-2u fmt=%08X %s off=%08X\n",
                                j, regs->attr[j].raw,
                                regs->attr[j].seen ? "set" : "NEVER SET",
                                regs->attr[j].offset);
                /* The vertex buffer as bytes.
                 *
                 * An attribute that reads zero while its neighbour in the
                 * same vertex reads correctly is either absent from memory or
                 * being read from the wrong place, and those need different
                 * fixes. Printing the bytes the title actually put there
                 * settles which, and interpreting them as floats shows
                 * whether the coordinates are present at some other offset. */
                for (j = 0; j < NUM_ATTRS; j++) {
                    if (!(pcache[slot].inputs & (1u << j))) continue;
                    if (!regs->attr[j].size || !regs->attr[j].stride) continue;
                    { const uint8_t *base = nv2a_gl_guest(nv2a_gl_resolve(regs->attr[j].offset));
                      uint32_t v, k;
                      if (!base) { recomp_log("        v%-2u -> unmapped\n", j);
                                   continue; }
                      recomp_log("        v%-2u bytes:", j);
                      for (v = 0; v < 2; v++) {
                          const uint8_t *q = base + (size_t)v * regs->attr[j].stride;
                          for (k = 0; k < 8 && k < regs->attr[j].size * 4u; k++)
                              recomp_log(" %02X", q[k]);
                          recomp_log(" |");
                      }
                      recomp_log("\n"); }
                }
                /* And the whole first vertex, so a coordinate sitting at an
                 * offset we did not expect is visible rather than inferred. */
                if (regs->attr[0].stride) {
                    const uint8_t *base = nv2a_gl_guest(nv2a_gl_resolve(regs->attr[0].offset));
                    if (base) {
                        uint32_t k;
                        recomp_log("        vertex 0 as floats:");
                        for (k = 0; k + 4 <= regs->attr[0].stride && k < 64; k += 4) {
                            float f; memcpy(&f, base + k, 4);
                            recomp_log(" %+.3f", f);
                        }
                        recomp_log("\n");
                    }
                }
                for (j = 0; j < NUM_ATTRS; j++)
                    if ((pcache[slot].inputs & (1u << j)) || regs->attr[j].size)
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
    const struct Nv2aRegs *regs = nv2a_regs();
    const struct Nv2aSurfaces *targets = nv2a_surfaces();
    const struct Nv2aProgSlot *pcache = program_slots();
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
            && (cat3d >= 0 ? ((long)regs->draws_3d >= cat3d && out_n >= 300)
                           : (long)regs->draws >= cat)) {
            char nm[128];
            FILE *f;
            snprintf(nm, sizeof nm, "%s%d.bin", cpfx, caps++);
            f = fopen(nm, "wb");
            if (f) {
                uint32_t hdr[8];
                hdr[0] = 0x42544143u;          /* "CATB" */
                hdr[1] = out_n;
                hdr[2] = stride_floats;
                hdr[3] = pcache[slot].inputs;
                hdr[4] = regs->prim;
                hdr[5] = targets->fbo_w;
                hdr[6] = targets->fbo_h;
                hdr[7] = NV2A_VSH_MAX_INSNS;
                fwrite(hdr, sizeof hdr, 1, f);
                fwrite(regs->u.vp_scale, sizeof regs->u.vp_scale, 1, f);
                fwrite(regs->u.vp_off, sizeof regs->u.vp_off, 1, f);
                fwrite(regs->prog, sizeof regs->prog, 1, f);
                fwrite(regs->u.c, sizeof regs->u.c, 1, f);
                fwrite(vbuf, sizeof(float) * out_n * stride_floats, 1, f);
                fclose(f);
                recomp_log("  [GL] captured %s (%u verts, prim %u)\n",
                        nm, out_n, regs->prim);
            }
        }
    }
}

/* RECOMP_GL_DUMP_DRAW=<prefix>: the surface as it stands after a draw,
 * which is the only way to tell geometry that never rasterised from
 * geometry that was overwritten before the frame ended. */
static void probe_dump_draw(void)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    const struct Nv2aSurfaces *targets = nv2a_surfaces();
    {
        static int shots;
        const char *pfx = sw_text(SW_RECOMP_GL_DUMP_DRAW);
        if (pfx && (regs->draws % 4000) == 3999) dump_fbo(targets->rt, pfx, &shots, 12);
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
    const struct Nv2aRegs *regs = nv2a_regs();
    const struct Nv2aWideFrame *wide = nv2a_wide_frame();
    const struct Nv2aProgSlot *pcache = program_slots();
    if (draw_log_active(regs->flips, 6)) {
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
                (long)regs->flips, regs->since_present, out_n, regs->prim, slot,
                regs->u.vp_off[0] > 100.0f ? "3D" : "2D",
                regs->tex[0].offset, regs->tex[0].width, regs->tex[0].height,
                regs->tex[0].color, regs->tex[0].enabled, regs->tex[1].enabled,
                regs->blend_enable, regs->blend_src, regs->blend_dst,
                regs->depth_test, regs->depth_mask,
                regs->psh.control, regs->psh.final_abcd, regs->psh.final_efg,
                regs->xf_mode,
                regs->attr[9].offset, regs->attr[9].type, regs->attr[9].size,
                regs->attr[9].stride, t0lo[0], t0hi[0], t0lo[1], t0hi[1],
                pcache[slot].inputs,
                regs->stencil_en, regs->stencil_func, regs->stencil_ref, regs->stencil_fmask,
                regs->stencil_wmask, regs->stencil_op[0], regs->stencil_op[1], regs->stencil_op[2],
                (unsigned)regs->depth_func, regs->color_mask,
                regs->cull_enable, (unsigned)regs->cull_face, (unsigned)regs->front_face, regs->zminmax,
                regs->attr[0].offset, regs->attr[0].stride, p0[0], p0[1], p0[2],
                plo[0], phi[0], plo[1], phi[1], plo[2], phi[2],
                imm_drawing() ? " | IMMEDIATE" : "",
                wide->squeeze ? " | WIDE-SQUEEZED" : "",
                wide->hud < 0 ? " | HUD-LEFT" : wide->hud > 0 ? " | HUD-RIGHT" : "",
                wide->slab ? " | SLAB-HALVES" : wide->lines ? " | LINES" : wide->map ? " | MAP"
                : wide->hud_side == NV2A_WIDE_HUD_ACROSS ? " | ACROSS"
                : wide->hud_side == NV2A_WIDE_HUD_OVER ? " | OVER"
                : wide->bar ? " | BAR"
                : wide->copy ? " | FILL-COPIES"
                : wide->whole ? " | WHOLE" : wide->half == NV2A_WIDE_HUD_LEFT_HALF ? " | HALF-LEFT"
                : wide->half == NV2A_WIDE_HUD_RIGHT_HALF ? " | HALF-RIGHT" : "");
        if (nv2a_wide_scene() && pcache[slot].inputs == NV2A_WIDE_SCREEN_SPACE_INPUTS)
            recomp_log("[DRAW] f%ld %4u   2D ndc x[%.2f..%.2f] y[%.2f..%.2f]%s\n",
                    (long)regs->flips, regs->since_present, draw_extent()[0], draw_extent()[1],
                    draw_extent()[2], draw_extent()[3], wide->squeeze ? " squeezed" : "");
        /* And, for a fixed-function batch, how it is lit. */
        if (regs->xf_mode == NV2A_XF_MODE_FIXED)
            recomp_log("[DRAW] f%ld %4u   lit %d mask %X colmat %02X ctl %X spec %u | sceneAmb %.3f %.3f %.3f matEm %.3f %.3f %.3f"
                    " | l0 amb %.3f %.3f %.3f dif %.3f %.3f %.3f dir %.3f %.3f %.3f | normal %u(t%u) diffuse %u specular %u"
                    " | const normal %.3f %.3f %.3f %.3f | imv %.2f %.2f %.2f / %.2f %.2f %.2f / %.2f %.2f %.2f\n",
                    (long)regs->flips, regs->since_present, regs->ff_lighting, regs->light_enable_mask, regs->color_material,
                    regs->light_control, regs->specular_enable,
                    regs->scene_ambient[0], regs->scene_ambient[1], regs->scene_ambient[2],
                    regs->material_emission[0], regs->material_emission[1], regs->material_emission[2],
                    regs->light_amb[0][0], regs->light_amb[0][1], regs->light_amb[0][2],
                    regs->light_dif[0][0], regs->light_dif[0][1], regs->light_dif[0][2],
                    regs->light_dir[0][0], regs->light_dir[0][1], regs->light_dir[0][2],
                    regs->attr[2].size, regs->attr[2].type, regs->attr[3].size, regs->attr[4].size,
                    regs->const_attr[2][0], regs->const_attr[2][1], regs->const_attr[2][2], regs->const_attr[2][3],
                    regs->ff_imv[0][0], regs->ff_imv[0][1], regs->ff_imv[0][2], regs->ff_imv[1][0], regs->ff_imv[1][1], regs->ff_imv[1][2],
                    regs->ff_imv[2][0], regs->ff_imv[2][1], regs->ff_imv[2][2]);
        /* RECOMP_GL_VOLDUMP=1: a fixed-function shadow volume (stencil
         * incremented or decremented, colour untouched) of the first logged
         * frame, every vertex: as sent, then through the composite matrix
         * (clip x y z w, and z/w). */
        { const int vd = sw_given(SW_RECOMP_GL_VOLDUMP);
          if (vd && draw_log_active(regs->flips, 2) && regs->xf_mode == NV2A_XF_MODE_FIXED
              && regs->stencil_en && (regs->stencil_op[2] == 0x1E02 || regs->stencil_op[2] == 0x1E03)
              && attr_at[0] >= 0) {
              const float (*m)[4] = regs->u.ff_mat;
              uint32_t q;
              recomp_log("[VOLM] f%ld %u mat %g %g %g %g | %g %g %g %g | %g %g %g %g | %g %g %g %g | vpoff %g %g clip %g %g\n",
                      (long)regs->flips, regs->since_present,
                      m[0][0], m[0][1], m[0][2], m[0][3], m[1][0], m[1][1], m[1][2], m[1][3],
                      m[2][0], m[2][1], m[2][2], m[2][3], m[3][0], m[3][1], m[3][2], m[3][3],
                      regs->vp_off_reg[0], regs->vp_off_reg[1], regs->u.z_clip[0], regs->u.z_clip[1]);
              for (q = 0; q < out_n && q < 1200; q++) {
                  const float *vv = &vbuf[(size_t)q * stride_floats + (size_t)attr_at[0]];
                  float c4[4]; int r;
                  for (r = 0; r < 4; r++)
                      c4[r] = vv[0] * m[r][0] + vv[1] * m[r][1] + vv[2] * m[r][2] + vv[3] * m[r][3];
                  recomp_log("[VOLV] f%ld %u %u %.3f %.3f %.3f %.3f | %.3f %.3f %.1f %.4f | %.2f %.2f %.1f\n",
                          (long)regs->flips, regs->since_present, q, vv[0], vv[1], vv[2], vv[3],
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
    const struct Nv2aRegs *regs = nv2a_regs();
    struct Nv2aDrawDiagnostics *diag = nv2a_draw_diagnostics();
    {
        uint32_t k = diag->ring_n % DRAW_RING, v;
        float mnx = 1e30f, mxx = -1e30f, mny = 1e30f, mxy = -1e30f;
        const int want = sw_given(SW_RECOMP_GL_DUMP_FB);
        if (want && !vc_vb)
        for (v = 0; v < out_n; v++) {
            float x = vbuf[(size_t)v * stride_floats + 0];
            float y = vbuf[(size_t)v * stride_floats + 1];
            if (x < mnx) { mnx = x; } if (x > mxx) { mxx = x; }
            if (y < mny) { mny = y; } if (y > mxy) { mxy = y; }
        }
        diag->ring[k].draw = regs->draws;   diag->ring[k].verts = out_n;
        diag->ring[k].prim = regs->prim;
        diag->ring[k].tex0_off = regs->tex[0].offset;
        diag->ring[k].tex0_w = regs->tex[0].width; diag->ring[k].tex0_h = regs->tex[0].height;
        diag->ring[k].blend = regs->blend_enable;  diag->ring[k].src = regs->blend_src;
        diag->ring[k].dst = regs->blend_dst;       diag->ring[k].depth_test = regs->depth_test;
        diag->ring[k].depth_mask = regs->depth_mask;
        diag->ring[k].alpha_test = regs->alpha_test;
        diag->ring[k].stages = regs->psh.control & 0xF;
        diag->ring[k].minx = mnx; diag->ring[k].maxx = mxx;
        diag->ring[k].miny = mny; diag->ring[k].maxy = mxy;
        diag->ring_n++;
    }
}

/* RECOMP_GL_LITLOG=<s>: from s seconds after the renderer started, the
 * lighting state of each lit fixed-function draw whenever it changes
 * (first 80 changes; directions and matrices are shown, not compared). */
static void probe_lights(uint32_t out_n)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    { static int on = -1, n; static float last[64]; static double from, t0;
      if (on < 0) { const char *v = sw_text(SW_RECOMP_GL_LITLOG);
                    on = v ? 1 : 0; from = v ? atof(v) : 0.0; t0 = mono_now(); }
      if (on && n < 80 && regs->xf_mode == NV2A_XF_MODE_FIXED && regs->ff_lighting
          && mono_now() - t0 >= from) {
          float cur[64]; int k = 0, li;
          memset(cur, 0, sizeof cur);
          cur[k++] = (float)regs->light_enable_mask; cur[k++] = (float)regs->color_material;
          cur[k++] = (float)regs->light_control; cur[k++] = (float)regs->specular_enable;
          cur[k++] = (float)regs->normalization;
          memcpy(&cur[k], regs->scene_ambient, 12); k += 3;
          memcpy(&cur[k], regs->material_emission, 12); k += 3;
          cur[k++] = regs->material_alpha;
          for (li = 0; li < 2; li++) {
              memcpy(&cur[k], regs->light_amb[li], 12); k += 3;
              memcpy(&cur[k], regs->light_dif[li], 12); k += 3;
              memcpy(&cur[k], regs->light_spc[li], 12); k += 3;
          }
          cur[k++] = (float)out_n; cur[k++] = (float)regs->tex[0].enabled;
          cur[k++] = (float)regs->attr[2].size; cur[k++] = (float)regs->attr[3].size;
          if (memcmp(cur, last, sizeof cur)) {
              memcpy(last, cur, sizeof cur); n++;
              recomp_log("[LIT] draw %u flip %u verts %u: mask %08X colmat %08X ctl %08X spec %u norm %u | "
                      "sceneAmb %.3f %.3f %.3f matEm %.3f %.3f %.3f matA %.3f | normal %s diffuse %s tex0 %d\n",
                      regs->draws, regs->flips, out_n, regs->light_enable_mask, regs->color_material, regs->light_control,
                      regs->specular_enable, regs->normalization,
                      regs->scene_ambient[0], regs->scene_ambient[1], regs->scene_ambient[2],
                      regs->material_emission[0], regs->material_emission[1], regs->material_emission[2], regs->material_alpha,
                      regs->attr[2].size ? "yes" : "no", regs->attr[3].size ? "yes" : "no", regs->tex[0].enabled);
              for (li = 0; li < 8; li++) {
                  uint32_t mode = (regs->light_enable_mask >> (2 * li)) & 3;
                  if (!mode) continue;
                  recomp_log("[LIT]   light%d mode %u amb %.3f %.3f %.3f dif %.3f %.3f %.3f spc %.3f %.3f %.3f"
                          " dir %.3f %.3f %.3f half %.3f %.3f %.3f pos %.1f %.1f %.1f att %.3f %.3f %.3f range %g\n",
                          li, mode, regs->light_amb[li][0], regs->light_amb[li][1], regs->light_amb[li][2],
                          regs->light_dif[li][0], regs->light_dif[li][1], regs->light_dif[li][2],
                          regs->light_spc[li][0], regs->light_spc[li][1], regs->light_spc[li][2],
                          regs->light_dir[li][0], regs->light_dir[li][1], regs->light_dir[li][2],
                          regs->light_half[li][0], regs->light_half[li][1], regs->light_half[li][2],
                          regs->light_pos[li][0], regs->light_pos[li][1], regs->light_pos[li][2],
                          regs->light_att[li][0], regs->light_att[li][1], regs->light_att[li][2], regs->light_range[li]);
              }
              recomp_log("[LIT]   mv0 %.3f %.3f %.3f %.3f | imv0 %.3f %.3f %.3f %.3f | specpar %.3f %.3f %.3f %.3f %.3f %.3f\n",
                      regs->ff_mv[0][0], regs->ff_mv[0][1], regs->ff_mv[0][2], regs->ff_mv[0][3],
                      regs->ff_imv[0][0], regs->ff_imv[0][1], regs->ff_imv[0][2], regs->ff_imv[0][3],
                      regs->specular_params[0], regs->specular_params[1], regs->specular_params[2],
                      regs->specular_params[3], regs->specular_params[4], regs->specular_params[5]);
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
    const struct Nv2aRegs *regs = nv2a_regs();
    { static int n; static uint32_t seen[256][12];
      if (sw_given(SW_RECOMP_GL_FOGLOG) && n < 256) {
          uint32_t cur[12]; int k;
          cur[0] = regs->fog_enable; cur[1] = regs->fog_mode; cur[2] = regs->fog_gen_mode; cur[3] = regs->fog_color;
          memcpy(&cur[4], regs->fog_params, 12); memcpy(&cur[7], regs->fog_plane, 16);
          cur[11] = regs->xf_mode == NV2A_XF_MODE_FIXED;
          for (k = 0; k < n; k++) if (!memcmp(cur, seen[k], sizeof cur)) break;
          if (k == n) {
              memcpy(seen[n++], cur, sizeof cur);
              recomp_log("[FOG] draw %u flip %u: enable %u mode %04X gen %u colour %08X params %g %g %g"
                      " plane %g %g %g %g | %s\n",
                      regs->draws, regs->flips, regs->fog_enable, regs->fog_mode, regs->fog_gen_mode, regs->fog_color,
                      regs->fog_params[0], regs->fog_params[1], regs->fog_params[2],
                      regs->fog_plane[0], regs->fog_plane[1], regs->fog_plane[2], regs->fog_plane[3],
                      regs->xf_mode == NV2A_XF_MODE_FIXED ? "fixed-function" : "program");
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
    const struct Nv2aRegs *regs = nv2a_regs();
    { static int shown;
      if (sw_given(SW_RECOMP_GL_INTERP) && shown < 6 && out_n >= 3 && regs->xf_mode != NV2A_XF_MODE_FIXED) {
          Nv2aVshProgram vp;
          uint32_t start = regs->prog_start < NV2A_VSH_MAX_INSNS ? regs->prog_start : 0;
          int len = nv2a_vsh_decode(regs->prog + start * 4,
                                    (int)(NV2A_VSH_MAX_INSNS - start), &vp);
          if (len > 0 && (vp.outputs_written & 1u)) {
              float vin[16][4], pos[4];
              int a, cmp;
              memset(vin, 0, sizeof vin);
              for (a = 0; a < NUM_ATTRS; a++) {
                  if (attr_at[a] >= 0)
                      memcpy(vin[a], &vbuf[attr_at[a]], 4 * sizeof(float));
                  else
                      memcpy(vin[a], regs->const_attr[a], 4 * sizeof(float));
              }
              cmp = nv2a_vsh_interp(&vp, vin, regs->u.c, pos);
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
                          if (regs->u.c[q][0] || regs->u.c[q][1]
                           || regs->u.c[q][2] || regs->u.c[q][3]) nz++;
                      recomp_log("  [INTERP] %d non-zero constants; "
                              "c[0]=(%.3f %.3f %.3f %.3f)\n", nz,
                              regs->u.c[0][0], regs->u.c[0][1],
                              regs->u.c[0][2], regs->u.c[0][3]);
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
    const struct Nv2aRegs *regs = nv2a_regs();
    { const int on = sw_given(SW_RECOMP_GL_ATTRFMT);
      static uint32_t seen[2][8];
      static uint32_t n;
      if (on) {
          int pipe = (regs->xf_mode == NV2A_XF_MODE_FIXED) ? 0 : 1, j;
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
void draw_probes_fetched(const Nv2aDraw *d)
{
    probe_sticky_unset(d->n);
}

/* Once the layout of what the program reads is known. */
void draw_probes_layout(const Nv2aDraw *d)
{
    probe_sticky_inherited(d->n, d->slot, d->const_mask);
    probe_dma_census(d->out_n, d->inl);
}

/* Once the vertices are gathered. */
void draw_probes_gathered(const Nv2aDraw *d)
{
    probe_program_dump(d->vbuf, d->out_n, d->slot);
    probe_first_draws(d->vbuf, d->out_n, d->slot, d->inl, d->stride_floats);
}

/* Once the viewport is known. */
void draw_probes_viewport(void)
{
    probe_depth_ranges();
    probe_viewports();
}

/* Just before the draw is drawn. 1 when the x-ray drew it (probe_movers). */
int draw_probes_before(const Nv2aDraw *d)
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
void draw_probes_drawn(const Nv2aDraw *d)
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
void draw_probes_counted(const Nv2aDraw *d)
{
    probe_state_at(d->vbuf, d->out_n, d->slot);
    probe_capture(d->vbuf, d->out_n, d->slot, d->stride_floats);
    probe_dump_draw();
    probe_draw_log(d->vbuf, d->out_n, d->slot, d->stride_floats, d->attr_at);
    probe_ring(d->vbuf, d->out_n, d->stride_floats, d->vc_vb);
}

/* Once it has its number (regs->draws). */
void draw_probes_numbered(const Nv2aDraw *d)
{
    probe_lights(d->out_n);
    probe_fog();
}

/* Once its triangles are counted. */
void draw_probes_last(const Nv2aDraw *d)
{
    probe_interp(d->vbuf, d->out_n, d->attr_at);
    probe_attr_formats(d->live, d->nlive);
}
