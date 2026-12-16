#include <stddef.h>
/*
 * Read-only survey of the pushbuffer a title submits.
 *
 * The title builds NV2A commands in guest RAM and advances DMA_PUT; nothing
 * here executes them, so the framebuffer stays black however far the game
 * gets. Before any of that can be made to draw, the question is what it
 * actually asks for -- which methods, on which object classes, how many of
 * them -- because that is the difference between "the existing PGRAPH
 * translator nearly covers this" and "this needs a real one".
 *
 * Purely a reader: it walks the buffer and counts, and never writes to guest
 * memory or to the GPU state. Enabled with RECOMP_PB_SCAN.
 *
 * Pushbuffer encoding (NV20/NV2A), one dword per command header:
 *   (w & 0xE0030003) == 0x00000000  increasing methods
 *   (w & 0xE0030003) == 0x40000000  non-increasing (same method, count params)
 *   (w & 0x00000003) == 0x00000001  jump
 *   (w & 0x00000003) == 0x00000002  call
 *   (w & 0xFFFF0003) == 0x00020000  return
 * For a method header: count = (w >> 18) & 0x7FF, subchannel = (w >> 13) & 7,
 * method = w & 0x1FFC.
 */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "platform/switches.h"
#include "platform/recomp_log.h"
#include "xbox_memory_layout.h"
#include "../xemu/nv2a_regs.h"
#include "nv2a_pb_exec.h"

#define PB_MAX_METHODS 4096

static struct { uint32_t method, subch, count; } s_seen[PB_MAX_METHODS];
static int s_seen_count;

/* Parse health. An inventory is only worth reading if the walk stayed in step
 * with the command stream: a decoder that desynchronises produces plausible
 * looking method numbers out of parameter data, and the counts then describe
 * nothing. Unrecognised words are the tell. */
static uint32_t s_tot_words, s_tot_unknown, s_tot_jumps, s_tot_segments;

/* Executing is opt-in separately from surveying: a survey is read-only, while
 * the executor writes to guest memory. */
/* RECOMP_PB_EXEC, on unless =0, and RECOMP_PB_SCAN. */
static int exec_on(void) { return sw_int(SW_RECOMP_PB_EXEC) != 0; }
static int scan_on(void) { return sw_given(SW_RECOMP_PB_SCAN); }
static int s_scanned;                   /* a segment has come: the report says what ran */

/* DMA_GET, when the walk keeps it (RECOMP_NV2A_QUEUE, nv2a_device.c):
 * set to each command's address as the walk reaches it, the way the GPU's
 * read pointer moves. D3D's wait for the GPU (JSRF's sub_00191440) turns a
 * NOP it reserved ahead of GET into NOP(5) and sleeps until the GPU raises
 * it; GET set only once a walk had ended let D3D patch a NOP the walk had
 * already read, and the game slept for good. Not inside a call: there the
 * console's GET leaves the ring, and D3D reads the return address instead,
 * so GET stays at the call.
 *
 * GET is published before the command is read, with a full barrier between
 * the two. D3D's side is the mirror image: it patches the NOP, flushes (which
 * is a full barrier too, xbox_Nv2aRegisterWritten), and only then reads GET.
 * x86 lets a load overtake an earlier store to another address, so without
 * both barriers each side can read the other's old value -- D3D a GET still
 * short of the NOP, the walk the NOP before the patch -- and the wake-up is
 * lost. With them, a GET short of the NOP means the walk reads the patch. */
static volatile uint32_t *s_get;
void nv2a_pb_scan_keep_get(volatile uint32_t *get) { s_get = get; }

/* The address of the command being run, physical as DMA_PUT, kept while the
 * input latency log asks (nv2a_latency.h, which places each flip by it): as
 * GET is, each command's as the walk reaches it, and inside a call the
 * call's. Read on the walk's own thread, by the method it runs. */
static int      s_keep_at;
static uint32_t s_at;
void nv2a_pb_scan_keep_at(int on) { s_keep_at = on; }
uint32_t nv2a_pb_scan_at(void) { return s_at; }

/* An index from (subchannel, method) straight to the inventory slot.
 *
 * This function used to walk the inventory looking for the pair, and it runs
 * on every word of the pushbuffer -- two million a second on this title, times
 * up to two hundred entries scanned. Measured on an M2 Pro, the pushbuffer
 * walk was 84% of the frame and this was most of it: an inventory kept for
 * diagnostics was costing more than the emulated GPU.
 *
 * A method is 13 bits and always 4-aligned, a subchannel is 3, so the pair
 * fits in a 14-bit index and the lookup is one load. Thirty-two kilobytes.
 */
#define PB_INDEX_BITS 14
static int16_t s_seen_index[1 << PB_INDEX_BITS];
static int     s_seen_index_ready;

static void note(uint32_t subch, uint32_t method)
{
    uint32_t key;

    if (!s_seen_index_ready) {
        memset(s_seen_index, 0xFF, sizeof s_seen_index);   /* -1 everywhere */
        s_seen_index_ready = 1;
    }
    key = ((subch & 7u) << 11) | ((method >> 2) & 0x7FFu);
    if (s_seen_index[key] >= 0) {
        s_seen[s_seen_index[key]].count++;
        return;
    }
    if (s_seen_count >= PB_MAX_METHODS) {
        /* Silently dropping past the cap is how a truncated inventory reads as
         * "the title never does that" -- exactly the wrong conclusion when the
         * inventory is being used to decide what to implement. */
        static int warned;
        if (!warned) {
            warned = 1;
            recomp_log(RL_INFO, PB, " method table full at %d -- inventory is"
                            " truncated\n", PB_MAX_METHODS);
        }
    }
    if (s_seen_count < PB_MAX_METHODS) {
        s_seen[s_seen_count].method = method;
        s_seen[s_seen_count].subch  = subch;
        s_seen[s_seen_count].count  = 1;
        s_seen_index[key] = (int16_t)s_seen_count;
        s_seen_count++;
    }
}

/* NV097 (Kelvin 3D class) methods worth naming. The point of the survey is to
 * decide what a translator has to implement, and a bare method number does not
 * answer that. Keep the historical report labels for log comparisons.
 * Some differ from the hardware names. Only the first column identifies
 * the method. xemu has no method names for 0x0104 and 0x0FD8. */
static const struct { uint32_t m; const char *name; } NV097_NAMES[] = {
    { NV097_SET_OBJECT,                    "SET_OBJECT" },
    { NV097_NO_OPERATION,                  "NO_OPERATION" },
    { 0x0104,                              "SET_WARNING_ENABLE" },
    { NV097_FLIP_STALL,                    "SET_FLIP_READ" },
    { NV097_SET_SURFACE_CLIP_HORIZONTAL,   "SET_SURFACE_CLIP_HORIZONTAL" },
    { NV097_SET_SURFACE_CLIP_VERTICAL,     "SET_SURFACE_CLIP_VERTICAL" },
    { NV097_SET_SURFACE_FORMAT,            "SET_SURFACE_FORMAT" },
    { NV097_SET_SURFACE_PITCH,             "SET_SURFACE_PITCH" },
    { NV097_SET_SURFACE_COLOR_OFFSET,      "SET_SURFACE_COLOR_OFFSET" },
    { NV097_SET_SURFACE_ZETA_OFFSET,       "SET_SURFACE_ZETA_OFFSET" },
    { NV097_SET_ALPHA_TEST_ENABLE,         "SET_ALPHA_TEST_ENABLE" },
    { NV097_SET_BLEND_ENABLE,              "SET_BLEND_ENABLE" },
    { NV097_SET_DEPTH_TEST_ENABLE,         "SET_DEPTH_TEST_ENABLE" },
    { NV097_SET_DITHER_ENABLE,             "SET_DITHER_ENABLE" },
    { NV097_SET_LIGHTING_ENABLE,           "SET_LIGHTING_ENABLE" },
    { NV097_SET_ALPHA_FUNC,                "SET_CULL_FACE_ENABLE" },
    { NV097_SET_ALPHA_REF,                 "SET_DEPTH_MASK" },
    { NV097_SET_BLEND_EQUATION,            "SET_CLEAR_DEPTH_VALUE" },
    { NV097_SET_ZSTENCIL_CLEAR_VALUE,      "SET_CLEAR_DEPTH" },
    { NV097_SET_COLOR_CLEAR_VALUE,         "SET_COLOR_CLEAR_VALUE" },
    { NV097_CLEAR_SURFACE,                 "CLEAR_SURFACE" },
    { NV097_SET_SEMAPHORE_OFFSET,          "SET_ZSTENCIL_CLEAR" },
    { NV097_SET_TRANSFORM_CONSTANT,        "SET_TRANSFORM_PROGRAM" },
    { NV097_SET_TRANSFORM_PROGRAM,         "SET_TRANSFORM_CONSTANT" },
    { NV097_SET_VERTEX_DATA_ARRAY_OFFSET,  "SET_VERTEX_DATA_ARRAY_OFFSET" },
    { NV097_SET_VERTEX_DATA_ARRAY_FORMAT,  "SET_VERTEX_DATA_ARRAY_FORMAT" },
    { NV097_SET_BEGIN_END,                 "SET_BEGIN_END" },
    { NV097_ARRAY_ELEMENT16,               "ARRAY_ELEMENT16" },
    { NV097_ARRAY_ELEMENT32,               "INLINE_ARRAY" },
    { NV097_DRAW_ARRAYS,                   "DRAW_ARRAYS" },
    { NV097_SET_TEXTURE_OFFSET,            "SET_TEXTURE_OFFSET" },
    { NV097_SET_TEXTURE_FORMAT,            "SET_TEXTURE_FORMAT" },
    { NV097_SET_TEXTURE_ADDRESS,           "SET_TEXTURE_ADDRESS" },
    { NV097_SET_TEXTURE_CONTROL0,          "SET_TEXTURE_CONTROL0" },
    { NV097_SET_TEXTURE_FILTER,            "SET_TEXTURE_IMAGE_RECT" },
    { 0x0FD8,                              "SET_COMBINER_*" },
    { 0x0000, NULL },
};

static const char *nv097_name(uint32_t m)
{
    int i;
    for (i = 0; NV097_NAMES[i].name; i++)
        if (NV097_NAMES[i].m == m)
            return NV097_NAMES[i].name;
    return "";
}

void nv2a_pb_scan_report(void)
{
    int i;

    if (__atomic_load_n(&s_scanned, __ATOMIC_RELAXED) && exec_on())
        nv2a_pb_exec_report();
    if (!s_seen_count || !scan_on())
        return;
    recomp_log(RL_INFO, PB, " %u segments, %u words, %u jumps, %u unrecognised"
                    " -- %d distinct (subchannel, method) pairs\n",
            s_tot_segments, s_tot_words, s_tot_jumps, s_tot_unknown,
            s_seen_count);
    for (i = 0; i < s_seen_count; i++)
        recomp_log_i(RL_INFO, PB, "   subch %u  method 0x%04X  x%-6u %s\n",
                s_seen[i].subch, s_seen[i].method, s_seen[i].count,
                nv097_name(s_seen[i].method));
}

/*
 * CALL and RETURN.
 *
 * A call word ((w & 3) == 2) runs the commands at its target until a RETURN
 * (0x00020000), then carries on after the call -- one level deep, as the
 * NV2A's single subroutine register allows. Xbox D3D uses it for
 * RunPushBuffer: a recorded command stream replayed by reference. This walk
 * used to step over the call word, so everything a title drew through a
 * recorded pushbuffer was never drawn. RECOMP_PB_NOCALL=1: the old behaviour.
 */
static uint32_t s_tot_calls, s_tot_returns;
static int s_in_sub;
static uint32_t pb_walk_sub(uint32_t target_va);

uint32_t nv2a_pb_scan(uint32_t start_va, uint32_t end_va)
{
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    uint32_t va = start_va;
    uint32_t words = 0, jumps = 0, unknown = 0, jump_to = 0;

    /* Both from the registry (switches.h), an array's read each. This runs
     * on every pushbuffer segment the title submits -- thousands a second --
     * and getenv walks the environment doing a string compare per entry
     * every time it is called. */
    const int scan = scan_on(), exec = exec_on();
    if (!__atomic_load_n(&s_scanned, __ATOMIC_RELAXED))
        __atomic_store_n(&s_scanned, 1, __ATOMIC_RELAXED);
    if (!(scan || exec) || end_va <= start_va)
        return 0;

    /*
     * How much of the frame this walk costs.
     *
     * The GL profile accounts for the GL calls and the vertex decode and finds
     * 94% of the frame somewhere else. The two remaining candidates are this
     * -- walking the pushbuffer and running every method through the backend's
     * state machine -- and the recompiled guest code itself, and they are
     * indistinguishable from the frame rate. One clock pair per segment
     * measures it without the measurement becoming the cost: a segment is
     * hundreds of methods.
     */
    { extern void nv2a_pb_time_begin(void); nv2a_pb_time_begin(); }
    if (end_va - start_va > 0x400000u)        /* a sane single-frame bound */
        end_va = start_va + 0x400000u;

    while (va < end_va && words < 0x100000u) {
        uint32_t w;
        if (s_get && !s_in_sub)
            __atomic_store_n(s_get, va & 0x0FFFFFFFu, __ATOMIC_SEQ_CST);
        if (s_keep_at && !s_in_sub)
            s_at = va & 0x0FFFFFFFu;
        w = *(const uint32_t *)(mem + va);
        va += 4;
        words++;

        if ((w & 3u) == 1u || (w & 0xE0000003u) == 0x20000000u) {
            /* A jump ends this segment. Its target is handed back so the
             * caller can carry on from there: the ring wraps with a jump
             * to its start, and the commands the title wrote after it --
             * including the fence the title then waits for -- are at the
             * target, not here. */
            jumps++;
            jump_to = ((w & 3u) == 1u) ? (w & ~3u) : (w & 0x1FFFFFFCu);
            break;
        }
        if ((w & 3u) == 2u) {
            static int nocall = -1;
            uint32_t tgt = 0x80000000u | ((w & ~3u) & 0x0FFFFFFFu);
            if (nocall < 0) nocall = sw_given(SW_RECOMP_PB_NOCALL);
            s_tot_calls++;
            if (s_tot_calls <= 12 || (s_tot_calls & (s_tot_calls - 1)) == 0)
                recomp_log(RL_INFO, PB, " call #%u at %08X -> %08X%s\n", s_tot_calls,
                        va - 4, tgt, s_in_sub ? " (inside a call: ignored)"
                                               : nocall ? " (RECOMP_PB_NOCALL: skipped)" : "");
            if (!s_in_sub && !nocall && exec) {
                uint32_t n;
                s_in_sub = 1;
                n = pb_walk_sub(tgt);
                s_in_sub = 0;
                words += n;
            }
            continue;
        }
        if ((w & 0xFFFF0003u) == 0x00020000u) {
            s_tot_returns++;
            if (s_in_sub) break;          /* back to the caller */
            continue;
        }
        if ((w & 0x00030003u) == 0u) {
            uint32_t count  = (w >> 18) & 0x7FFu;
            uint32_t subch  = (w >> 13) & 7u;
            uint32_t method =  w & 0x1FFCu;
            int noninc = (w & 0xE0000000u) == 0x40000000u;

            /* A run of index words goes to the executor whole: more than half
             * the words the title sends are indices, and word by word each
             * one took three calls to land in a list. Not under the survey,
             * which counts word by word. */
            if (noninc && exec && !scan
                && (method == NV097_ARRAY_ELEMENT16 || method == NV097_ARRAY_ELEMENT32)) {
                /* The words the loop below would take: those that start
                 * before end_va, which the header may have passed by up to
                 * three bytes. */
                uint32_t n = (end_va - va + 3) / 4;
                if (n > count) n = count;
                if (n)
                    nv2a_pb_exec_indices(subch, method, (const uint32_t *)(mem + va), n);
                va += n * 4;
                words += n;
                continue;
            }
            for (uint32_t i = 0; i < count && va < end_va; i++) {
                uint32_t m = noninc ? method : method + i * 4;
                /* The inventory is only ever printed under RECOMP_PB_SCAN, so
                 * when nobody is going to read it, do not build it. */
                if (scan) note(subch, m);
                /* Same walk, two consumers: the survey counts, the executor
                 * acts. Keeping them on one decode means they can never
                 * disagree about what the stream said. */
                if (exec)
                    nv2a_pb_exec_method(subch, m,
                                        *(const uint32_t *)(mem + va));
                va += 4;
                words++;
            }
            continue;
        }
        unknown++;
    }

    s_tot_words += words;
    s_tot_unknown += unknown;
    s_tot_jumps += jumps;
    s_tot_segments++;
    { extern void nv2a_pb_time_end(unsigned methods); nv2a_pb_time_end(words); }
    return jump_to;
}

/* The body of a call: from its target up to the RETURN, through the same
 * decoder (nv2a_pb_scan with s_in_sub set stops at the RETURN). A jump inside
 * a subroutine is followed once, which is how a recorded buffer longer than
 * one segment continues. Returns the words walked. */
static uint32_t pb_walk_sub(uint32_t target_va)
{
    uint32_t before = s_tot_words, j, hops = 0;
    j = nv2a_pb_scan(target_va, target_va + 0x400000u);
    while (j && hops++ < 64) {
        uint32_t t = 0x80000000u | (j & 0x0FFFFFFFu);
        j = nv2a_pb_scan(t, t + 0x400000u);
    }
    return s_tot_words - before;
}
