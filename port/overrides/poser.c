/* The skeleton poser, measured and replayed: where a skater is posed, and the
 * pose sampler and the motion blender. Moved from port/recomp_manual.c as it
 * was. */

#include "overrides.h"
#include "platform/host_clock.h"

#if defined(_WIN32)
/* No pwrite on Windows: a seek and a write do the same for the one writer here. */
#include <io.h>
static long long jsrf_pwrite(int fd, const void *buf, size_t n, long long off)
{
    if (_lseeki64(fd, off, SEEK_SET) < 0) return -1;
    return _write(fd, buf, (unsigned)n);
}
#define pwrite jsrf_pwrite
#endif

/* ==========================================================================
 * The skeleton poser, measured and replayed.
 *
 * sub_0005F0F0(obj, model, motion, frame[, mode]) poses a character: it
 * evaluates `motion` at `frame` over the node tree and stores one 4x4 matrix
 * per bone at obj+0x20 (the count is at obj+0x1c). Every rudie drawn in a
 * dialogue close-up goes through here -- sub_00048DB0 calls it via
 * sub_00047970 just before it builds the skinning palette.
 *
 * JSRF_SNAP=<flip>[:<k>]   On the k-th call (default 1) during the first frame
 * JSRF_SNAP_DIR=<dir>      at or after <flip>, write guest RAM and the CPU
 *     state to <dir>/snap_in.bin as the call begins and <dir>/snap_out.bin as
 *     it returns. tools/snap_replay.py runs the ORIGINAL x86 from snap_in in
 *     an emulator and compares with snap_out: any byte the two disagree on is
 *     something the recompiled code computed that the Xbox would not have.
 * ========================================================================== */
#include <math.h>
#include <string.h>
extern size_t g_xbox_total_ram;

#define SNAP_HEADER      512           /* a snapshot's header (tools/snap_replay.py reads it): */
#define SNAP_REGS        8             /*   after "JSRFSNAP", 16 words: the registers and the call, */
#define SNAP_FP          72            /*   the x87 stack, */
#define SNAP_XMM         136           /*   and the XMM registers */
#define SNAP_PAGE        4096          /* the RAM after it, a page at a time, */
#define SNAP_RAM_MOST    (256u << 20)  /*   and a bitmap of the pages read, for as much RAM as this */
void jsrf_snap_write(const char *dir, const char *name, uint32_t va,
                            uint32_t phase, uint32_t flip, uint32_t idx)
{
    char path[1024];
    uint8_t hdr[SNAP_HEADER];
    uint32_t w[16];
    size_t ram = g_xbox_total_ram ? g_xbox_total_ram : (size_t)XBOX_TOTAL_RAM;
    const RecompXmm *x[8] = { &g_xmm0, &g_xmm1, &g_xmm2, &g_xmm3,
                              &g_xmm4, &g_xmm5, &g_xmm6, &g_xmm7 };
    FILE *f;
    int i;
    snprintf(path, sizeof path, "%s/%s", dir, name);
    f = fopen(path, "wb");
    if (!f) { recomp_log(RL_ERROR, SNAP, " cannot write %s\n", path); return; }
    memset(hdr, 0, sizeof hdr);
    memcpy(hdr, "JSRFSNAP", 8);
    w[0] = 1; w[1] = va; w[2] = phase; w[3] = (uint32_t)ram;
    w[4] = g_eax; w[5] = g_ecx; w[6] = g_edx; w[7] = g_ebx;
    w[8] = g_esp; w[9] = g_ebp; w[10] = g_esi; w[11] = g_edi;
    w[12] = g_fs_base; w[13] = (uint32_t)g_fp_top; w[14] = flip; w[15] = idx;
    memcpy(hdr + SNAP_REGS, w, sizeof w);
    /* Snapshot v1 reserves eight binary64 values before the XMM block. */
    for (i = 0; i < 8; i++) {
        double value = recomp_fp_to_double(g_fp_stack[i], RECOMP_FP_NEAREST);
        memcpy(hdr + SNAP_FP + sizeof value * i, &value, sizeof value);
    }
    for (i = 0; i < 8; i++) memcpy(hdr + SNAP_XMM + sizeof(RecompXmm) * i, x[i], sizeof(RecompXmm));
    fwrite(hdr, 1, sizeof hdr, f);
    fflush(f);
    /* Page by page with pwrite: a page the runtime has decommitted cannot be
     * read, and one fwrite of the whole span stops dead at the first such
     * page (the first rudie snapshot came out 37 MB of 64). Unreadable pages
     * are written as zeros and flagged in a bitmap after the RAM image, so
     * the replay can leave them unmapped instead of trusting zeros. */
    {
        int fd = fileno(f);
        static uint8_t zero[SNAP_PAGE];
        static uint8_t bitmap[SNAP_RAM_MOST / SNAP_PAGE / 8];
        size_t npages = ram / SNAP_PAGE, pg, bad = 0;
        memset(bitmap, 0, sizeof bitmap);
        for (pg = 0; pg < npages; pg++) {
            const uint8_t *src = (const uint8_t *)g_xbox_mem_offset + pg * SNAP_PAGE;
            off_t off = (off_t)sizeof hdr + (off_t)pg * SNAP_PAGE;
            if (pwrite(fd, src, SNAP_PAGE, off) != SNAP_PAGE) {
                (void)pwrite(fd, zero, SNAP_PAGE, off);
                bad++;
            } else if (pg / 8 < sizeof bitmap) {
                bitmap[pg / 8] |= (uint8_t)(1u << (pg & 7));
            }
        }
        (void)pwrite(fd, bitmap, npages / 8, (off_t)sizeof hdr + (off_t)ram);
        if (bad) recomp_log(RL_INFO, SNAP, " %s: %zu unreadable page(s) written as zeros\n", name, bad);
    }
    fclose(f);
}

double jsrf_t0;
__attribute__((constructor)) static void jsrf_t0_init(void)
{
    jsrf_t0 = host_clock_seconds();
}

/* ---- where a skater is posed: JSRF_EVT_LOG=<seconds> ------------------------
 *
 * The character select's preview skaters were drawn into the floor and under
 * the rails they grind. Every that many seconds, for each skeleton posed
 * through sub_00047970 (the usual "pose this skeleton with this motion"):
 * who called sub_00047970 (the return address above its saved ebx), the
 * matrix the skeleton was posed under (the matrix stack's top: translation and
 * up axis -- up exactly vertical means a world-space pass), and the posed
 * bones: bone 0, bone 1, the lowest and the highest bone, in that space. Plus,
 * from sub_00080BD0, each character's own position (CHR_POSITION). Enough to tell a
 * skater posed low (bones under the matrix origin) from one placed low.
 * Developer > Logging's row sets it to 0.2. */
static double evt_period(void)
{
    const char *e = sw_text(SW_JSRF_EVT_LOG);
    return e ? atof(e) : 0;
}
int evt_on(void)
{
    return evt_period() > 0;
}
#define POSE_CALL_RA     0x0004798Du  /* after sub_00047970's call of the poser */
#define SKEL_BONES       0x1Cu        /* a skeleton: its bones, */
#define SKEL_MATRICES    0x20u        /*   -> their matrices */
#define SKATER_BONES     20u          /* a skater's skeleton's bones */
#define MOTION_FLAGS     0x08u        /* a motion: its root's flags */
#define MOTION_READ      0x10u
#define POSE_UPRIGHT     1e-3f        /* up this near vertical is a world-space pass */
#define POSE_Y_NONE      1e30f        /* higher (and lower) than any bone */
#define EVT_SEEN         256          /* the objects and pass kinds each logged in turn */
#define EVTCHAR_SEEN     64           /* the characters, the same */
static void jsrf_evt_pose(uint32_t caller, uint32_t obj, uint32_t motion)
{
    static struct { uint32_t obj, caller; double next; } seen[EVT_SEEN];
    const uint8_t *m = (const uint8_t *)g_xbox_mem_offset;
    uint32_t nb, mats, top, i, lo = 0, hi = 0;
    const float *mt, *b;
    float ylo = POSE_Y_NONE, yhi = -POSE_Y_NONE;
    int k, slot = -1;
    double now = jsrf_now();
    if (!xbox_guest_span(obj, SKEL_MATRICES + 4u)) return;
    top = *(const uint32_t *)(m + MATRIX_STACK);
    top = xbox_guest_span(top, 4) ? *(const uint32_t *)(m + top) : 0;
    mt = xbox_guest_span(top, MATRIX_SIZE) ? (const float *)(m + top) : NULL;
    /* One line per object and pass kind (world: up exactly vertical). */
    {
        uint32_t kind = (mt && fabsf(mt[5] - 1.0f) < POSE_UPRIGHT && fabsf(mt[4]) < POSE_UPRIGHT
                         && fabsf(mt[6]) < POSE_UPRIGHT) ? 1u : 0u;
        uint32_t key = caller ^ kind;
        for (k = 0; k < EVT_SEEN; k++) {
            if (seen[k].obj == obj && seen[k].caller == key) { slot = k; break; }
            if (!seen[k].obj) { seen[k].obj = obj; seen[k].caller = key; slot = k; break; }
        }
        if (slot < 0) {                    /* full: a new scene's objects -- start over */
            memset(seen, 0, sizeof seen);
            seen[0].obj = obj; seen[0].caller = key; slot = 0;
        }
        if (now < seen[slot].next) return;
        seen[slot].next = now + evt_period();
        nb = *(const uint32_t *)(m + obj + SKEL_BONES);
        mats = *(const uint32_t *)(m + obj + SKEL_MATRICES);
        recomp_log(RL_INFO, EVT, " t=%.2f flip %u obj %08X from %08X %s", now, nv2a_gl_flips(), obj, caller,
                kind ? "world" : "other");
        if (mt) recomp_log_more(" | matrix at (%.2f %.2f %.2f) up (%.3f %.3f %.3f)",
                        mt[12], mt[13], mt[14], mt[4], mt[5], mt[6]);
        if (xbox_guest_span(motion, MOTION_READ))
            recomp_log_more(" | motion %08X root flags %08X", *(const uint32_t *)(m + motion),
                    *(const uint32_t *)(m + motion + MOTION_FLAGS));
        if (nb == SKATER_BONES && xbox_guest_span(mats, MATRIX_SIZE * SKATER_BONES)) {
            for (i = 0; i < SKATER_BONES; i++) {
                b = (const float *)(m + mats + MATRIX_SIZE * i);
                if (b[13] < ylo) { ylo = b[13]; lo = i; }
                if (b[13] > yhi) { yhi = b[13]; hi = i; }
            }
            b = (const float *)(m + mats);
            recomp_log_more(" | bone0 (%.2f %.2f %.2f) bone1 (%.2f %.2f %.2f) lowest %u y %.2f highest %u y %.2f",
                    b[12], b[13], b[14], b[16 + 12], b[16 + 13], b[16 + 14], lo, ylo, hi, yhi);
        }
        recomp_log_more("\n");
    }
}
void jsrf_evt_char(uint32_t self)
{
    static struct { uint32_t obj; double next; } seen[EVTCHAR_SEEN];
    const uint8_t *m = (const uint8_t *)g_xbox_mem_offset;
    const float *p;
    int k, slot = -1;
    double now = jsrf_now();
    if (!xbox_guest_span(self, CHR_POSITION + 3 * sizeof(float))) return;
    for (k = 0; k < EVTCHAR_SEEN; k++) {
        if (seen[k].obj == self) { slot = k; break; }
        if (!seen[k].obj) { seen[k].obj = self; slot = k; break; }
    }
    if (slot < 0) { memset(seen, 0, sizeof seen); seen[0].obj = self; slot = 0; }
    if (now < seen[slot].next) return;
    seen[slot].next = now + evt_period();
    p = (const float *)(m + self + CHR_POSITION);
    recomp_log(RL_INFO, EVTCHAR, " t=%.2f flip %u char %08X at (%.2f %.2f %.2f)\n", now, nv2a_gl_flips(),
            self, p[0], p[1], p[2]);
}

/* ---- the poser: where a skater is posed, the snapshot, the camera's counts */
extern void sub_0005F0F0_gen(void);
OVERRIDE(0005F0F0)
{
    int snap;
    /* Called through sub_00047970: its caller's return address sits above
     * sub_00047970's saved ebx, at GARG(7). */
    if (evt_on() && GARG(0) == POSE_CALL_RA) {
        uint32_t caller = GARG(7), o = GARG(1), mo = GARG(3);
        sub_0005F0F0_gen();
        jsrf_evt_pose(caller, o, mo);
        return;
    }
    snap = jsrf_snap_begin(POSER);
    sub_0005F0F0_gen();
    if (snap) jsrf_snap_end(POSER);
    jsrf_cam_counts();
}

/* ---- the pose sampler (sub_0005E7B0) and the motion blender (sub_0005EC20),
 * which write the poses the rudies are drawn with: wrapped for the snapshot
 * (JSRF_SNAP_VA=0x5E7B0 or 0x5EC20). */
extern void sub_0005E7B0_gen(void);
OVERRIDE(0005E7B0)
{
    int snap = jsrf_snap_begin(POSE_SAMPLER);
    sub_0005E7B0_gen();
    if (snap) jsrf_snap_end(POSE_SAMPLER);
}
extern void sub_0005EC20_gen(void);
OVERRIDE(0005EC20)
{
    int snap = jsrf_snap_begin(MOTION_BLENDER);
    sub_0005EC20_gen();
    if (snap) jsrf_snap_end(MOTION_BLENDER);
}

