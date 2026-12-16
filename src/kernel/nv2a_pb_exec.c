/**
 * Execute the parts of the title's pushbuffer that produce visible pixels.
 *
 * The title builds NV2A commands in guest RAM and advances DMA_PUT; without
 * something consuming them the framebuffer stays whatever it was, which is how
 * a fully booted title renders a black screen. This walks the same command
 * stream nv2a_pb_scan.c surveys and carries out the subset that decides what is
 * on screen: which surface is being drawn into, and clearing it.
 *
 * It also rasterises geometry, but only the part that can be drawn honestly:
 * batches whose attribute 0 is already in screen space, flat-shaded, straight
 * into the same guest framebuffer the clear writes. Titles draw their UI, HUD
 * and 2D overlays that way, so it is the first geometry to appear. Batches that
 * need a vertex program executed are counted and skipped rather than drawn
 * somewhere wrong -- see raster_batch(). Texturing, depth and vertex programs
 * are still a renderer, not a command decoder: src/nv2a_gl is that renderer.
 *
 * Everything this does not handle is counted and ranked by
 * nv2a_pb_exec_report(), so what remains is a list rather than a guess.
 *
 * On unless RECOMP_PB_EXEC=0. RECOMP_RASTER_TEST draws one known triangle
 * after every clear, which separates "the pixel path is broken" from "the title
 * has not given us any vertices". RECOMP_FB_DUMP=<prefix> writes the surface to
 * <prefix>NNN.bmp, so the result can be looked at without a display.
 */
#include <math.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "kernel.h"   /* XBOX_CONTIG_BASE / XBOX_CONTIG_SIZE */
#include "xbox_memory_layout.h"
#include "platform/switches.h"
#include "nv2a_gl.h"
#include "platform/host_info.h"
#include "platform/recomp_log.h"
#include "../xemu/nv2a_regs.h"
#include "nv2a_pb_exec.h"
#include "nv2a_pb_fence.h"
#include "nv2a_pb_raster.h"

/* Would writing this surface land on the title's own image?
 *
 * NV097_SET_SURFACE_COLOR_OFFSET is an offset within the colour DMA object,
 * not a guest virtual address, and this executor has always used it as one.
 * That is harmless while the two happen to agree and catastrophic when they do
 * not: the Xbox Dashboard names surface 0x00088000 at 1280x960x4, so clearing
 * it wrote 4.9 MB of opaque black from 0x00088000 to 0x00538000 -- straight
 * over its own code, its D3D context at 0x000BBFC0 and the register-block
 * pointer at 0x000BE2C4. The symptom was a title that submitted one perfect
 * frame and then spun forever in a pushbuffer-full loop, three layers away,
 * with every D3D global reading 0xFF000000: the clear colour.
 *
 * So refuse, and say so. Getting the address right needs the DMA object base
 * this ignores (NV097_SET_CONTEXT_DMA_COLOR); until that exists, writing
 * nothing is strictly better than writing over the guest, and a title that
 * cannot draw is easier to debug than one that has been overwritten.
 */
int nv2a_pb_surface_hits_image(uint32_t base, uint32_t bytes)
{
    if (!g_xbox_image_hi || !bytes)
        return 0;
    return base < g_xbox_image_hi && base + bytes > g_xbox_image_lo;
}

/* Where a DMA-object offset actually lives.
 *
 * NV097_SET_SURFACE_COLOR_OFFSET is an offset inside the colour DMA object,
 * and for a framebuffer that object covers physical memory -- so the offset
 * is a physical address, not a guest VA. Those are the same number in this
 * runtime, which is why treating it as a VA works until it does not: on
 * hardware the image is mapped at VA 0x00010000 from arbitrary physical
 * pages, so a framebuffer at physical 0x84000 does not overlap it. Here it
 * would.
 *
 * The title tells us which it is by where it allocated. Half-Life 2's
 * framebuffer comes from MmAllocateContiguousMemory, which this runtime
 * serves from the window at XBOX_CONTIG_BASE, so physical P is visible at
 * XBOX_CONTIG_BASE + P -- clear of the image, and the same bytes the title's
 * own writes and the framebuffer window reach.
 *
 * So: use the offset as a VA when that is credible, and fall back to the
 * physical mirror exactly when it is not. Titles whose surfaces already sit
 * in ordinary RAM (Wreckless renders to the tiled alias of physical
 * 0x01954000) keep the first path and are unaffected.
 *
 * The renderer asks the same question. nv2a_gl.c had its own copy of this
 * and the copy was wrong -- it sent every offset under sixty-four megabytes
 * into the window, which made the contiguous test dead code and read every
 * ordinary vertex buffer out of the wrong memory. One implementation,
 * exported, so the next divergence cannot happen quietly.
 */
uint32_t nv2a_dma_resolve(uint32_t offset)
{
    /* Did this runtime hand the offset out as contiguous memory? Then the
     * bytes live in the window, and that is not a guess: the arena is a bump
     * allocator from XBOX_CONTIG_BASE, so everything below its high-water
     * mark is memory some MmAllocateContiguousMemory call returned. The
     * title's own writes go through the window, so the executor's must too.
     *
     * Checking this BEFORE the image test is the whole point. The image test
     * only catches an offset that would land on the title's code, and whether
     * it does is an accident of where the image happens to end: Half-Life 2's
     * colour surface is physical 0x00A6C000, which clears the image by 700 KB.
     * So it looked like an ordinary VA, and the executor cleared 1.2 MB of
     * black straight through the guest heap -- which faulted the title three
     * frames later on a pointer that had been overwritten, while the real
     * framebuffer at 0x80A6C000 stayed untouched and the screen stayed black. */
    if (offset < xbox_ContiguousAllocatedBytes())
        return XBOX_CONTIG_BASE + offset;
    if (!nv2a_pb_surface_hits_image(offset, 1))
        return offset;
    if ((uint64_t)offset < XBOX_CONTIG_SIZE)
        return XBOX_CONTIG_BASE + offset;
    return offset;                         /* nothing better to offer */
}

int nv2a_pb_surface_write_refused(uint32_t base, uint32_t bytes, const char *what)
{
    static int said;

    if (!nv2a_pb_surface_hits_image(base, bytes))
        return 0;
    if (!said) {
        said = 1;
        recomp_log_i(RL_ERROR, GPU,
                " REFUSING to %s surface 0x%08X..0x%08X: that overlaps "
                "the loaded image (0x%08X..0x%08X).\n"
                "  [" RL_TAG_GPU "]   SET_SURFACE_COLOR_OFFSET is a DMA-object offset, not "
                "a guest VA, and this executor treats it as one. Writing here "
                "would destroy the title's own code and globals.\n",
                what, base, base + bytes, g_xbox_image_lo, g_xbox_image_hi);
    }
    return 1;
}

/* NV097_NO_OPERATION with a parameter: on the console, a software method --
 * the GPU stops and raises a PGRAPH interrupt, and D3D's handler acts on the
 * parameter (sub_00193F70 in JSRF: 5 sets the push-buffer "busy block"
 * event a make-space wait sleeps on). Counted here, by parameter, so the
 * report says whether and how often the title relies on them. */
static unsigned long g_swm_count[17];

void nv2a_pb_exec_method(uint32_t subch, uint32_t method, uint32_t param)
{
    if (method == NV097_NO_OPERATION && param) {
        extern void xbox_nv2a_software_method(uint32_t subch, uint32_t param);
        g_swm_count[param < 16 ? param : 16]++;
        xbox_nv2a_software_method(subch, param);
    }
    nv2a_pb_fence_method(subch, method, param);
    /* The OpenGL backend keeps its own state machine and sees every method,
     * including the ones this executor has no use for (vertex programs,
     * viewport, depth). Deliberately before the subchannel check: it needs the
     * stream as the title wrote it, not the subset that can be rasterised in
     * software. Returns immediately with RECOMP_GL=0. */
    if (nv2a_gl_enabled() && subch == 0) {
        nv2a_gl_method(method, param);
        /*
         * With GL rendering, nv2a_pb_raster_method is dead weight.
         *
         * It is the software rasteriser's state machine: it tracks
         * surfaces, vertex attributes, indices and textures so that
         * raster_batch() can draw triangles into guest memory. raster_batch()
         * already returns immediately when GL is on, so all of that state is
         * being maintained for a rasteriser that will never run -- on every
         * one of two and a half million pushbuffer methods a second.
         *
         * RECOMP_PB_SOFT=1 keeps it, for comparing the two rasterisers or for
         * debugging the software one.
         */
        if (!sw_given(SW_RECOMP_PB_SOFT)) return;
    }
    nv2a_pb_raster_method(subch, method, param);
}

/* A run of index words, ARRAY_ELEMENT16 or 32 written non-incrementing,
 * handed over whole by the walk (nv2a_pb_scan): n words at p, n at least 1.
 * The same as n calls of nv2a_pb_exec_method, which acts on the index
 * methods itself only for the software rasteriser: with GL rendering the
 * run goes to the renderer in one call (nv2a_gl_indices). */
void nv2a_pb_exec_indices(uint32_t subch, uint32_t method, const uint32_t *p, uint32_t n)
{
    /* RECOMP_PB_SOFT, as nv2a_pb_exec_method reads it */
    if (subch == 0 && nv2a_gl_enabled() && !sw_given(SW_RECOMP_PB_SOFT)) {
        nv2a_gl_indices(method, p, n);
        return;
    }
    while (n--)
        nv2a_pb_exec_method(subch, method, *p++);
}

/* Find where the title actually wrote its quad.
 *
 * The GPU is pointed at a buffer that stays zero, which says the data went
 * somewhere else -- and the only way to find somewhere else is to look for the
 * data. A screen-space quad for a 640x480 target contains 640.0f and 480.0f as
 * floats, which is a distinctive enough pair to search guest RAM for. Whatever
 * address that turns up is where the title's writes are landing, and the
 * difference from the programmed offset is the bug. */
static void find_quad_vertices(void)
{
    const uint32_t W = 0x44200000u;   /* 640.0f */
    const uint32_t H = 0x43F00000u;   /* 480.0f */
    const uint32_t *ram = (const uint32_t *)xbox_GetMemoryOffset();
    uint32_t i, hits = 0;

    recomp_log(RL_INFO, GPU, " searching guest RAM for 640.0f/480.0f pairs...\n");
    for (i = 0x1000 / 4; i < (0x04000000u / 4) - 8 && hits < 12; i++) {
        if (ram[i] != W && ram[i] != H)
            continue;
        /* Both values within a few words of each other: a lone 640.0f is
         * common, the pair much less so. */
        {
            int has_w = 0, has_h = 0;
            uint32_t k;
            for (k = 0; k < 8; k++) {
                if (ram[i + k] == W) has_w = 1;
                if (ram[i + k] == H) has_h = 1;
            }
            if (!has_w || !has_h)
                continue;
        }
        hits++;
        recomp_log_i(RL_INFO, GPU, "   0x%08X:", i * 4);
        {
            uint32_t k;
            for (k = 0; k < 8; k++)
                recomp_log_more(" %08X", ram[i + k]);
        }
        recomp_log_more("\n");
        i += 8;
    }
    if (!hits)
        recomp_log_i(RL_INFO, GPU, "   none found -- the quad is not in RAM in"
                        " that form\n");
}

/* Locate NaN-filled transform matrices in guest RAM.
 *
 * A matrix arriving as NaN says the maths went wrong somewhere upstream, and
 * the only way to find where is to find the matrix and watch who writes it.
 * Three consecutive real-indefinite values is a distinctive enough signature:
 * ordinary data does not contain runs of 0xFFC00000. */
static void find_nan_matrices(void)
{
    const uint32_t NAN_NEG = 0xFFC00000u;
    const uint32_t *ram = (const uint32_t *)xbox_GetMemoryOffset();
    uint32_t i, hits = 0;

    recomp_log(RL_INFO, GPU, " searching guest RAM for NaN matrices...\n");
    for (i = 0x1000 / 4; i < (0x04000000u / 4) - 20 && hits < 10; i++) {
        if (ram[i] != NAN_NEG || ram[i + 1] != NAN_NEG || ram[i + 2] != NAN_NEG)
            continue;
        hits++;
        recomp_log_i(RL_INFO, GPU, "   0x%08X:", i * 4);
        {
            uint32_t k;
            for (k = 0; k < 16; k++)
                recomp_log_more(" %08X", ram[i + k]);
        }
        recomp_log_more("\n");
        i += 16;
    }
    if (!hits)
        recomp_log_i(RL_INFO, GPU, "   none in RAM -- the NaNs are computed into"
                        " registers, not stored\n");
}

/* Print guest dwords named by RECOMP_PEEK, as hex and as float.
 *
 * Chasing a value backwards means reading it, and a value that is only wrong
 * for one frame in a thousand cannot be caught by stopping. Both
 * interpretations are printed because the question is usually "is this a
 * pointer or a number", and guessing wrong costs a run. */
static void peek_addresses(void)
{
    const char *spec = sw_text(SW_RECOMP_PEEK);
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    char buf[256];
    char *tok, *ctx = NULL;

    if (!spec)
        return;
    strncpy(buf, spec, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;
    for (tok = strtok_s(buf, ",", &ctx); tok; tok = strtok_s(NULL, ",", &ctx)) {
        uint32_t va = (uint32_t)strtoul(tok, NULL, 0);
        uint32_t v;
        float f;
        if (va < 0x1000u || va >= 0x04000000u)
            continue;
        v = *(const uint32_t *)(mem + va);
        memcpy(&f, &v, 4);
        recomp_log_i(RL_INFO, PEEK, " 0x%08X = %08X  (%g)\n", va, v, f);
    }
}

/* Walk a pointer chain and print every step.
 *
 * RECOMP_PEEK_CHAIN="0x1315A8,8,0x10,0" starts at that address, and for each
 * offset dereferences the current pointer and adds it. Following a chain by
 * hand costs one run per level; this costs one run for the whole chain, and
 * prints where it goes wrong when a level is null.
 */
static void peek_chain(void)
{
    const char *spec = sw_text(SW_RECOMP_PEEK_CHAIN);
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    char buf[256], *tok, *ctx = NULL;
    uint32_t cur = 0;
    int step = 0;

    if (!spec)
        return;
    strncpy(buf, spec, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;

    for (tok = strtok_s(buf, ",", &ctx); tok; tok = strtok_s(NULL, ",", &ctx)) {
        uint32_t off = (uint32_t)strtoul(tok, NULL, 0);
        if (step == 0) {
            cur = off;
            recomp_log_i(RL_INFO, CHAIN, " start 0x%08X\n", cur);
        } else {
            if (cur < 0x1000u || cur + 4 >= 0x04000000u) {
                recomp_log_i(RL_INFO, CHAIN, " step %d: 0x%08X is not a guest"
                                " pointer -- chain ends\n", step, cur);
                return;
            }
            cur = *(const uint32_t *)(mem + cur) + off;
            recomp_log_i(RL_INFO, CHAIN, " step %d: deref +0x%X -> 0x%08X\n",
                    step, off, cur);
        }
        step++;
    }
    if (cur >= 0x1000u && cur + 4 < 0x04000000u)
        recomp_log_i(RL_INFO, CHAIN, " final value at 0x%08X = 0x%08X\n",
                cur, *(const uint32_t *)(mem + cur));
}

void nv2a_pb_exec_report(void)
{
    /* The report's head: the seconds since the start, and the power state
     * (src/platform/host_info.h). */
    host_info_report("  [" RL_TAG_HOST "] ");
    nv2a_gl_report();
    {
        int k, any = 0;
        char line[512];
        int len = snprintf(line, sizeof line, "  [" RL_TAG_NV2A "] software methods (NOP with a parameter):");
        for (k = 1; k <= 16; k++)
            if (g_swm_count[k]) {
                any = 1;
                len += snprintf(line + len, sizeof line - len, " %s%d x%lu",
                                k == 16 ? ">=" : "", k, g_swm_count[k]);
            }
        if (any) {
            extern void xbox_nv2a_swm_stats(unsigned long *, unsigned long *);
            unsigned long raised = 0, dropped = 0;
            xbox_nv2a_swm_stats(&raised, &dropped);
            recomp_report_text(RC_FIELDS(methods, RC(raised, raised), RC(dropped, dropped)),
                               NV2A, "%s; delivered %lu, dropped %lu\n", line, raised, dropped);
        }
    }
    nv2a_pb_fence_wait_report();
    {   /* PFIFO's CACHE1_STATUS, read through the MMIO path (kernel_mmio.c). */
        extern unsigned long kernel_mmio_cache1_status_reads(void);
        unsigned long reads = kernel_mmio_cache1_status_reads();
        if (reads)
            recomp_report_i(RC_FIELDS(pfifo, RC(status_reads, reads)), NV2A, " PFIFO's CACHE1_STATUS read %lu times since the last "
                    "report (it reads empty here, always)\n", reads);
    }
    nv2a_pb_long_wait_report();

    peek_addresses();
    peek_chain();
    if (sw_given(SW_RECOMP_FIND_NAN)) {
        /* Every report, not once: the matrix is fine early on and only turns
         * to NaN later, so a single scan at startup finds nothing and says
         * nothing. */
        find_nan_matrices();
    }
    if (sw_given(SW_RECOMP_FIND_QUAD)) {
        static int done;
        if (!done) { done = 1; find_quad_vertices(); }
    }
    nv2a_pb_raster_report();
}
