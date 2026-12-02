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
#include "nv2a_pb_units.h"

extern ptrdiff_t xbox_GetMemoryOffset(void);
extern uint32_t g_xbox_image_lo, g_xbox_image_hi;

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
int surface_hits_image(uint32_t base, uint32_t bytes)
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
 */
/* The same question, asked from the renderer.
 *
 * nv2a_gl.c had its own copy of this and the copy was wrong -- it sent every
 * offset under sixty-four megabytes into the window, which made the
 * contiguous test dead code and read every ordinary vertex buffer out of the
 * wrong memory. One implementation, exported, so the next divergence cannot
 * happen quietly. */
uint32_t nv2a_dma_resolve(uint32_t offset);

uint32_t dma_resolve(uint32_t offset)
{
    extern uint32_t xbox_ContiguousAllocatedBytes(void);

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
    if (!surface_hits_image(offset, 1))
        return offset;
    if ((uint64_t)offset < XBOX_CONTIG_SIZE)
        return XBOX_CONTIG_BASE + offset;
    return offset;                         /* nothing better to offer */
}

uint32_t nv2a_dma_resolve(uint32_t offset) { return dma_resolve(offset); }

int surface_write_refused(uint32_t base, uint32_t bytes, const char *what)
{
    static int said;

    if (!surface_hits_image(base, bytes))
        return 0;
    if (!said) {
        said = 1;
        recomp_log(
                "  [GPU] REFUSING to %s surface 0x%08X..0x%08X: that overlaps "
                "the loaded image (0x%08X..0x%08X).\n"
                "  [GPU]   SET_SURFACE_COLOR_OFFSET is a DMA-object offset, not "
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

/* The GPU's semaphores: where the next release goes, and the release
 * itself, written as the walk reaches it (nv2a_pb_fence.c's model). */
void nv2a_pb_fence_method(uint32_t subch, uint32_t method, uint32_t param)
{
    if (subch == 0 && (method == 0x1D6C || method == 0x1D70 || method == 0x01A4)) {
        static int shown;
        const int lg = sw_given(SW_RECOMP_PB_SEMLOG);
        if (method == 0x1D6C) pb_sem_offset = param;
        if (method == 0x01A4) { pb_sem_handle = param; pb_sem_base_known = 0; }
        if (lg && shown < 60) { shown++;
            recomp_log("  [SEM] %s = 0x%08X\n",
                    method == 0x1D6C ? "SET_SEMAPHORE_OFFSET"
                  : method == 0x1D70 ? "BACK_END_WRITE_SEMAPHORE_RELEASE"
                  : "SET_CONTEXT_DMA_SEMAPHORE", param); }
        if (method == 0x1D70) {
            /* Execute the fence: the GPU has reached this point in the
             * stream -- every draw before it has been issued -- so the value
             * goes into the semaphore now and not a tick earlier. */
            if (!sw_given(SW_RECOMP_PB_NOSEM)) {
                uint32_t va;
                if (!pb_sem_base_known) { int ok; uint32_t b = dma_object_base(pb_sem_handle, &ok);
                    pb_sem_base = ok ? b : 0; pb_sem_base_known = 1;
                    recomp_log("  [SEM] semaphore DMA handle 0x%08X -> physical base 0x%08X%s\n",
                            pb_sem_handle, pb_sem_base, ok ? "" : " (RAMHT lookup failed, assuming 0)"); }
                va = dma_resolve(pb_sem_base + pb_sem_offset);
                if (va >= 0x1000u && va + 4 <= 0xFFFFFFFCu) {
                    *(volatile uint32_t *)((uint8_t *)xbox_GetMemoryOffset() + va) = param;
                    fence_written(param);
                }
            }
        }
    }
}

void nv2a_pb_exec_method(uint32_t subch, uint32_t method, uint32_t param)
{
    if (method == 0x0100 && param) {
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

/* The software rasteriser's state machine: each method of the 3D class
 * that it draws from, kept for raster_batch (nv2a_pb_raster.c). */
void nv2a_pb_raster_method(uint32_t subch, uint32_t method, uint32_t param)
{
    static int inited;
    if (!inited) {
        inited = 1;
        pb_gpu.min_x = pb_gpu.min_y = 1e30f;
        pb_gpu.max_x = pb_gpu.max_y = -1e30f;
    }
    /* Bring-up: the first parameters each surface method carries. A wrong
     * pitch or clip is indistinguishable from a method never arriving unless
     * the values are visible. */
    if (pb_verbose()) {
        static int shown[8];
        int slot = -1;
        switch (method) {
        case NV097_SET_SURFACE_CLIP_HORIZONTAL: slot = 0; break;
        case NV097_SET_SURFACE_CLIP_VERTICAL:   slot = 1; break;
        case NV097_SET_SURFACE_FORMAT:          slot = 2; break;
        case NV097_SET_SURFACE_PITCH:           slot = 3; break;
        case NV097_SET_SURFACE_COLOR_OFFSET:    slot = 4; break;
        case NV097_SET_COLOR_CLEAR_VALUE:       slot = 5; break;
        case NV097_CLEAR_SURFACE:               slot = 6; break;
        default: break;
        }
        if (slot >= 0 && shown[slot]++ < 4)
            recomp_log("  [GPU] subch %u method 0x%04X param 0x%08X\n",
                    subch, method, param);
    }

    if (subch != 0) {                      /* 3D class lives on subchannel 0 */
        note_unhandled(method);
        return;
    }
    switch (method) {
    case NV097_SET_SURFACE_CLIP_HORIZONTAL:
        pb_gpu.clip_x = param & 0xFFFF;
        pb_gpu.clip_w = (param >> 16) & 0xFFFF;
        break;
    case NV097_SET_SURFACE_CLIP_VERTICAL:
        pb_gpu.clip_y = param & 0xFFFF;
        pb_gpu.clip_h = (param >> 16) & 0xFFFF;
        break;
    case NV097_SET_SURFACE_FORMAT:
        pb_gpu.format = param;
        break;
    case NV097_SET_SURFACE_PITCH:
        pb_gpu.pitch = param & 0xFFFF;      /* colour pitch; zeta is the top half */
        break;
    case NV097_SET_SURFACE_COLOR_OFFSET:
        pb_gpu.color_offset = param;
        break;
    case NV097_SET_COLOR_CLEAR_VALUE:
        pb_gpu.clear_color = param;
        break;
    case NV097_CLEAR_SURFACE:
        clear_surface(param);
        break;

    case NV097_SET_BEGIN_END:
        if (param) {
            pb_gpu.prim = param;
            pb_gpu.idx_count = 0;
            pb_gpu.inline_count = 0;
        } else {
            if (pb_gpu.inline_count)
                draw_inline_array();
            else
                draw_primitive();
            pb_gpu.prim = 0;
            pb_gpu.inline_count = 0;
        }
        break;

    case NV097_INLINE_ARRAY:
        /* Vertex data, not a pointer to it. Buffered rather than decoded here
         * because the format is only fully known at END. */
        if (pb_gpu.prim && pb_gpu.inline_count < NV_MAX_INLINE)
            pb_gpu.inline_buf[pb_gpu.inline_count++] = param;
        break;

    case NV097_ARRAY_ELEMENT16:
        /* Two 16-bit indices per parameter word. */
        if (pb_gpu.prim && pb_gpu.idx_count + 2 <= NV_MAX_INDICES) {
            pb_gpu.idx[pb_gpu.idx_count++] = (uint16_t)(param & 0xFFFF);
            pb_gpu.idx[pb_gpu.idx_count++] = (uint16_t)(param >> 16);
        }
        break;
    case NV097_SET_TEXTURE_OFFSET:
        /* A texture offset is a DMA-object offset, exactly like a surface or a
         * vertex array offset -- physical, and reachable only through the
         * contiguous window when it names contiguous memory. */
        pb_gpu.tex.offset = dma_resolve(param);
        record_tex_reg(method, param);
        break;

    case NV097_SET_FLIP_READ:
        pb_gpu.flip_read = param;
        return;

    case NV097_SET_FLIP_WRITE:
        pb_gpu.flip_write = param;
        return;

    case NV097_SET_FLIP_MODULO:
        pb_gpu.flip_modulo = param;
        return;

    case NV097_FLIP_INCREMENT_WRITE:
        pb_gpu.flip_write = pb_gpu.flip_modulo
                         ? (pb_gpu.flip_write + 1) % pb_gpu.flip_modulo
                         : pb_gpu.flip_write + 1;
        pb_gpu.flips++;
        return;

    case NV097_FLIP_STALL:
        /* The stall ends when the buffer being read is the one just finished.
         * There is no scanout here to wait for, so that is now. */
        pb_gpu.flip_read = pb_gpu.flip_write;
        if (pb_verbose()) {
            static unsigned n;
            if (n++ < 8) {
                recomp_log("  [GPU] flip %u: read=%u write=%u\n",
                        pb_gpu.flips, pb_gpu.flip_read, pb_gpu.flip_write);
            }
        }
        return;

    case NV097_SET_TEXTURE_FORMAT:
        pb_gpu.tex.color = (param >> 8) & 0xFF;
        /* A swizzled texture carries its own dimensions here, as log2 in
         * BASE_SIZE_U/V (xemu's nv2a_regs.h: 0x00F00000 / 0x0F000000). It has to:
         * SET_TEXTURE_IMAGE_RECT describes a linear image, and a title that
         * only uses swizzled textures never sends one -- this title sends it
         * once and sets a format 3,176 times. Without this the width and
         * height stayed zero and nothing was ever sampled. */
        if (tex_size_from_format((param >> 8) & 0xFF)) {
            pb_gpu.tex.width  = 1u << ((param >> 20) & 0xF);
            pb_gpu.tex.height = 1u << ((param >> 24) & 0xF);
        }
        record_tex_reg(method, param);
        break;

    case NV097_SET_TEXTURE_ADDRESS:
        /* Four bits per axis. 1 is wrap, 3 is clamp-to-edge; the rest (mirror,
         * border) fall back to clamp, which is wrong at an edge rather than
         * wrong everywhere. */
        pb_gpu.tex.addr_u =  param        & 0xF;
        pb_gpu.tex.addr_v = (param >>  8) & 0xF;
        record_tex_reg(method, param);
        break;

    case NV097_SET_TEXTURE_CONTROL1:
        /* Pitch lives in the top half. Only meaningful for a linear format; a
         * swizzled texture has no pitch because it has no rows. */
        pb_gpu.tex.pitch = param >> 16;
        record_tex_reg(method, param);
        break;

    case NV097_SET_TEXTURE_IMAGE_RECT:
        pb_gpu.tex.width  = param >> 16;
        pb_gpu.tex.height = param & 0xFFFF;
        record_tex_reg(method, param);
        break;

    default:
        if (method >= NV_TEX_FIRST && method <= NV_TEX_LAST)
            record_tex_reg(method, param);
        if (method >= NV097_SET_VERTEX_DATA_ARRAY_OFFSET
                && method < NV097_SET_VERTEX_DATA_ARRAY_OFFSET + NV_VERTEX_ATTRS * 4) {
            /* Resolved here, once, so every consumer -- the rasteriser's
             * attribute reads and the diagnostics alike -- sees the same
             * address. A vertex array offset is a DMA-object offset exactly
             * like a surface offset: physical, and addressable only through
             * the window when it names contiguous memory. */
            pb_gpu.attr[(method - NV097_SET_VERTEX_DATA_ARRAY_OFFSET) / 4].offset =
                dma_resolve(param);
        } else if (method >= NV097_SET_VERTEX_DATA_ARRAY_FORMAT
                && method < NV097_SET_VERTEX_DATA_ARRAY_FORMAT + NV_VERTEX_ATTRS * 4) {
            VertexAttr *a = &pb_gpu.attr[(method - NV097_SET_VERTEX_DATA_ARRAY_FORMAT) / 4];
            a->type   =  param        & 0x0F;
            a->size   = (param >> 4)  & 0x0F;
            a->stride = (param >> 8)  & 0xFF;
        } else {
            note_unhandled(method);
        }
        break;
    }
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

    recomp_log("[GPU] searching guest RAM for 640.0f/480.0f pairs...\n");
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
        recomp_log("  [GPU]   0x%08X:", i * 4);
        {
            uint32_t k;
            for (k = 0; k < 8; k++)
                recomp_log(" %08X", ram[i + k]);
        }
        recomp_log("\n");
        i += 8;
    }
    if (!hits)
        recomp_log("  [GPU]   none found -- the quad is not in RAM in"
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

    recomp_log("[GPU] searching guest RAM for NaN matrices...\n");
    for (i = 0x1000 / 4; i < (0x04000000u / 4) - 20 && hits < 10; i++) {
        if (ram[i] != NAN_NEG || ram[i + 1] != NAN_NEG || ram[i + 2] != NAN_NEG)
            continue;
        hits++;
        recomp_log("  [GPU]   0x%08X:", i * 4);
        {
            uint32_t k;
            for (k = 0; k < 16; k++)
                recomp_log(" %08X", ram[i + k]);
        }
        recomp_log("\n");
        i += 16;
    }
    if (!hits)
        recomp_log("  [GPU]   none in RAM -- the NaNs are computed into"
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
        recomp_log("  [PEEK] 0x%08X = %08X  (%g)\n", va, v, f);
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
            recomp_log("  [CHAIN] start 0x%08X\n", cur);
        } else {
            if (cur < 0x1000u || cur + 4 >= 0x04000000u) {
                recomp_log("  [CHAIN] step %d: 0x%08X is not a guest"
                                " pointer -- chain ends\n", step, cur);
                return;
            }
            cur = *(const uint32_t *)(mem + cur) + off;
            recomp_log("  [CHAIN] step %d: deref +0x%X -> 0x%08X\n",
                    step, off, cur);
        }
        step++;
    }
    if (cur >= 0x1000u && cur + 4 < 0x04000000u)
        recomp_log("  [CHAIN] final value at 0x%08X = 0x%08X\n",
                cur, *(const uint32_t *)(mem + cur));
}

void nv2a_pb_exec_report(void)
{
    /* The report's head: the seconds since the start, and the power state
     * (src/platform/host_info.h). */
    host_info_report("  [HOST] ");
    nv2a_gl_report();
    {
        int k, any = 0;
        char line[512];
        int len = snprintf(line, sizeof line, "  [NV2A] software methods (NOP with a parameter):");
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
            recomp_log("%s; delivered %lu, dropped %lu\n", line, raised, dropped);
        }
    }
    nv2a_pb_fence_wait_report();
    {   /* PFIFO's CACHE1_STATUS, read through the MMIO path (kernel_mmio.c). */
        extern unsigned long kernel_mmio_cache1_status_reads(void);
        unsigned long reads = kernel_mmio_cache1_status_reads();
        if (reads)
            recomp_log("  [NV2A] PFIFO's CACHE1_STATUS read %lu times since the last "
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

/* The short waits for a fence since the last report (nv2a_pb_wait_fence). */
void nv2a_pb_fence_wait_report(void)
{
    unsigned long slept = __atomic_exchange_n(&pb_fw.slept, 0, __ATOMIC_RELAXED);
    unsigned long spun = __atomic_exchange_n(&pb_fw.spun, 0, __ATOMIC_RELAXED);
    unsigned long long us = __atomic_exchange_n(&pb_fw.us, 0, __ATOMIC_RELAXED);
    unsigned long long most = __atomic_exchange_n(&pb_fw.longest_us, 0, __ATOMIC_RELAXED);
    if (slept || spun)
        recomp_log("  [NV2A] waits for a fence: %lu asleep, %.0f ms in all, the longest "
                "%.1f ms; %lu spun\n", slept, us / 1000.0, most / 1000.0, spun);
}

/* D3D's long waits, beside the short ones (nv2a_pb_long_wait). */
void nv2a_pb_long_wait_report(void)
{
    unsigned long n = __atomic_exchange_n(&pb_lw.n, 0, __ATOMIC_RELAXED);
    unsigned long early = __atomic_exchange_n(&pb_lw.early, 0, __ATOMIC_RELAXED);
    unsigned long unseen = __atomic_exchange_n(&pb_lw.unseen, 0, __ATOMIC_RELAXED);
    unsigned long long us = __atomic_exchange_n(&pb_lw.us, 0, __ATOMIC_RELAXED);
    unsigned long long most = __atomic_exchange_n(&pb_lw.longest_us, 0, __ATOMIC_RELAXED);
    unsigned long long ahead = __atomic_exchange_n(&pb_lw.ahead, 0, __ATOMIC_RELAXED);
    unsigned long long bytes = __atomic_exchange_n(&pb_lw.bytes, 0, __ATOMIC_RELAXED);
    unsigned long long before = __atomic_exchange_n(&pb_lw.early_us, 0, __ATOMIC_RELAXED);
    unsigned long long before_most = __atomic_exchange_n(&pb_lw.early_most_us, 0, __ATOMIC_RELAXED);
    if (n)
        recomp_log("  [NV2A] D3D's long waits, to NOP(5): %lu, %.0f ms in all, the longest "
                "%.1f ms; each for a number %.1f ahead of the walk's and %.0f KB of the push "
                "buffer, on average; that number written %.1f ms before the wait ended, on "
                "average (the most %.1f ms, %lu of them over 1 ms), %lu not seen\n",
                n, us / 1000.0, most / 1000.0, (double)ahead / n, bytes / 1024.0 / n,
                n > unseen ? before / 1000.0 / (double)(n - unseen) : 0.0,
                before_most / 1000.0, early, unseen);
}

/* The software rasteriser's lines: the surface, the draws and the textures,
 * and the methods it does not handle. */
void nv2a_pb_raster_report(void)
{
    int i, j;

    recomp_log("[GPU] surface 0x%08X pitch %u clip %ux%u+%u+%u"
                    " clears %u | %u unhandled methods (%d distinct)\n",
            pb_gpu.color_offset, pb_gpu.pitch, pb_gpu.clip_w, pb_gpu.clip_h,
            pb_gpu.clip_x, pb_gpu.clip_y, pb_gpu.clears,
            pb_gpu.unhandled_total, pb_unhandled_count);
    recomp_log("[GPU] draws %u (%u with coordinates), %u indices;"
                    " x %.1f..%.1f  y %.1f..%.1f\n",
            pb_gpu.draws, pb_gpu.nonzero_draws, pb_gpu.verts,
            pb_gpu.min_x, pb_gpu.max_x, pb_gpu.min_y, pb_gpu.max_y);
    /* One picture per report rather than per clear: a title clears hundreds of
     * times a second and nobody wants that many files. */
    dump_surface_bmp();

    /* Drawn and skipped separately: "nothing appeared" and "every batch needed
     * a vertex program we do not run" look identical on screen, and only one
     * of them means the rasteriser is broken. */
    recomp_log("[GPU] rasterised %u triangles; %u batches skipped as not"
                    " screen-space, %u triangles fully off-surface\n",
            pb_gpu.tris_drawn, pb_gpu.batches_untransformed,
            pb_gpu.tris_skipped_offscreen);

    /* And of the batches that did rasterise, how many sampled anything. A menu
     * that draws its background from one texture and its text from another
     * shows both as flat colour if either half is missing, so the split is
     * what says which half. */
    recomp_log("[GPU] batches: %u textured, %u with no texcoords,"
                    " %u with texcoords but no usable stage\n",
            pb_gpu.batches_textured, pb_gpu.batches_no_uv, pb_gpu.batches_no_tex);
    for (i = 0; i < pb_tex_use_count; i++)
        recomp_log("  [TEXUSE] 0x%08X %ux%u fmt 0x%02X%s: %u batches\n",
                pb_tex_use[i].offset, pb_tex_use[i].width, pb_tex_use[i].height,
                pb_tex_use[i].color,
                d3d8_format_dxt_block_bytes(pb_tex_use[i].color) ? " dxt"
                    : d3d8_format_is_swizzled(pb_tex_use[i].color) ? " swz" : " lin",
                pb_tex_use[i].batches);

    if (sw_given(SW_RECOMP_TEX_STATE)) {
        uint32_t k;
        for (k = 0; k < sizeof pb_tex_set / sizeof pb_tex_set[0]; k++)
            if (pb_tex_set[k])
                recomp_log("  [TEX] 0x%04X = 0x%08X\n",
                        (unsigned)(NV_TEX_FIRST + k * 4), pb_tex_reg[k]);
    }

    /* Top ten by frequency: selection sort over a small table, once every few
     * seconds, is not worth a better algorithm.
     *
     * RECOMP_PB_UNHANDLED_ALL lists every one instead. Ten is the right
     * default -- the tail is a long list of state registers nobody needs to
     * read -- but when a title stops and the question is which method it
     * stopped on, the answer is as likely to be the one seen twice as the
     * one seen a thousand times, and ten hides it. */
    {
        int shown = sw_text(SW_RECOMP_PB_UNHANDLED_ALL) ? pb_unhandled_count : 10;
    for (i = 0; i < shown && i < pb_unhandled_count; i++) {
        int best = i;
        for (j = i + 1; j < pb_unhandled_count; j++)
            if (pb_unhandled[j].count > pb_unhandled[best].count)
                best = j;
        if (best != i) {
            PbUnhandled t = pb_unhandled[i];
            pb_unhandled[i] = pb_unhandled[best];
            pb_unhandled[best] = t;
        }
        recomp_log("  [GPU]   0x%04X x%u\n",
                pb_unhandled[i].method, pb_unhandled[i].count);
    }
    }
}
