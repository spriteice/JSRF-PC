/* Run with: python tests/draw_steps/run.py
 *
 * src/nv2a_gl/nv2a_draw.c whole, the draw's steps (do_draw_body's), linked
 * with nv2a_gl.c and the renderer's other units (run.py), with no surface,
 * so the renderer never starts and no GL call is made, and a device of the
 * test's own, which logs what it is handed. Each step is called as
 * do_draw_body calls it, on the state the title's methods would leave:
 * - draw_indices: an inline batch's indices, 0 to n-1 from its words and its
 *   attributes' sizes, each attribute's offset and stride set; an array
 *   batch's as the methods left them; none, and nothing to draw.
 * - draw_sticky: array attributes keep the last vertex, constants stay put.
 * - draw_out_count: a quad list's and a quad strip's vertices as triangles.
 * - draw_layout: the arrays the program reads, in order, and an attribute
 *   it reads with no array as a constant.
 * - draw_gather: the vertices converted in the quad list's order (0 1 2,
 *   2 3 0) and the quad strip's (0 1 3, 3 2 0), each quad on from the last.
 * - draw_clip: the title's window clip in raster pixels, its far corner
 *   inclusive; none for a window that is the whole surface.
 * - draw_wide_framed and draw_wide_squeeze: widescreen's move of a 3D view
 *   in a window toward the centre, and its squeeze of an overlay but not
 *   of a backdrop; neither with widescreen off.
 * - draw_issue: the draw call, from the vertices or from the kept buffer's
 *   indices; none on a lost surface; a see-through draw that writes depth
 *   drawn twice, its opaque pixels first, as the see-through fix says.
 * - draw_consts: two programs see the same changes to the constant file.
 * - draw_probes_arm: the probes' gate shut with none of the renderer's
 *   switches given, and with RECOMP_GL_PROFILE alone; open with a probe's.
 * - draw_probes_layout: count DMA routes without looking up guest memory.
 * - draw_probes_viewport and draw_probes_before: first-sight reports,
 *   frame counters and the optional x-ray draw.
 */
#include "xemu/nv2a_regs.h"
#include "nv2a_gl.h"
#include "nv2a_draw.c"

static int s_fails;

static void expect(int ok, const char *what)
{
    if (!ok) { printf("FAIL %s\n", what); s_fails++; }
}

/* ---- the device: what it is handed, as a line of the log ------------------ */

static char s_log[2048];

static void say(const char *fmt, ...)
{
    va_list ap;
    size_t at = strlen(s_log);
    if (at && at < sizeof s_log - 1) s_log[at++] = ';';
    va_start(ap, fmt);
    vsnprintf(s_log + at, sizeof s_log - at, fmt, ap);
    va_end(ap);
}

static int s_reads_alpha;          /* the program reads the alpha test's uniform */

static int dev_prog_uses(uint32_t prog, int id)
{
    (void)prog;
    return id == NV2A_U_C || (s_reads_alpha && id == NV2A_U_ALPHAFUNC);
}
static void dev_uniform_i(int id, int v) { say("uniform_i %d %d", id, v); }
static void dev_uniform_f(int id, const float *v, int n) { (void)v; say("uniform_f %d %d", id, n); }
static void dev_state(const Nv2aRenderState *rs) { say("state depth_write %d", rs->depth_write); }
static void dev_draw(int prim, uint32_t count) { say("draw %d %u", prim, count); }
static void dev_draw_indexed(int prim, uint32_t count, int idx32) { say("draw_indexed %d %u %d", prim, count, idx32); }

static Nv2aGfx s_dev;

/* ---- the cases -------------------------------------------------------------- */

/* An inline batch of 4-byte words: positions (three floats) and a
 * D3DCOLOR, as the title's vertices are laid out in it. */
static void inline_batch(uint32_t verts)
{
    struct Nv2aRegs *regs = nv2a_regs_mut();
    uint32_t v;
    memset(regs->attr, 0, sizeof regs->attr);
    regs->attr[0].type = 2; regs->attr[0].size = 3;    /* float x, y, z */
    regs->attr[3].type = 0; regs->attr[3].size = 4;    /* D3DCOLOR */
    for (v = 0; v < verts; v++) {
        float p[3] = { (float)v, 10.0f * (float)v, 0.5f };
        memcpy(&regs->inline_buf[v * 4], p, sizeof p);
        regs->inline_buf[v * 4 + 3] = 0xFF000000u | v;
    }
    regs->inline_count = verts * 4;
}

static void test_indices(void)
{
    struct Nv2aRegs *regs = nv2a_regs_mut();
    Nv2aDraw d = { 0 };
    uint32_t i;
    int ok;

    inline_batch(6);
    d.inl = 1;
    expect(draw_indices(&d) == 1, "draw_indices: an inline batch is drawn");
    expect(d.n == 6 && regs->idx_count == 6, "draw_indices: 6 vertices in 24 words of 16 bytes each");
    for (ok = 1, i = 0; i < 6; i++) ok &= regs->idx[i] == i;
    expect(ok, "draw_indices: an inline batch's indices run 0 to n-1");
    expect(regs->attr[0].offset == 0 && regs->attr[3].offset == 12, "draw_indices: each attribute's offset in the vertex");
    expect(regs->attr[0].stride == 16 && regs->attr[3].stride == 16, "draw_indices: each attribute's stride, the vertex's size");

    regs->const_attr[1][0] = 42.0f;
    if (d.n) draw_sticky(&d);
    expect(regs->const_attr[0][0] == 5.0f && regs->const_attr[0][1] == 50.0f,
           "draw_sticky: the last inline position becomes the current position");
    expect(regs->const_attr[1][0] == 42.0f, "draw_sticky: an attribute without an array stays put");

    memset(regs->attr, 0, sizeof regs->attr);
    regs->inline_count = 24;
    expect(draw_indices(&d) == 0, "draw_indices: an inline batch with no attributes draws nothing");

    memset(&d, 0, sizeof d);
    regs->idx[0] = 7; regs->idx[1] = 3; regs->idx[2] = 9;
    regs->idx_count = 3;
    expect(draw_indices(&d) == 1 && d.n == 3 && regs->idx[0] == 7 && regs->idx[2] == 9,
           "draw_indices: an array batch's indices as the methods left them");
    regs->idx_count = 0;
    expect(draw_indices(&d) == 0, "draw_indices: no indices, nothing to draw");
}

static void test_out_count(void)
{
    expect(draw_out_count(7, 0) == 7, "draw_out_count: a list or strip draws its own");
    expect(draw_out_count(8, 1) == 12, "draw_out_count: two quads, four triangles");
    expect(draw_out_count(9, 1) == 12, "draw_out_count: a quad list's odd vertex left out");
    expect(draw_out_count(6, 2) == 12, "draw_out_count: a quad strip of six, two quads");
    expect(draw_out_count(3, 2) == 0, "draw_out_count: a quad strip of three, nothing");
}

static void test_layout(void)
{
    struct Nv2aRegs *regs = nv2a_regs_mut();
    struct Nv2aProgSlot *pcache = program_slots();
    Nv2aDraw d = { 0 };

    /* An inline batch's, whose arrays are in the batch: an array batch's
     * would be in guest memory, which isn't here. */
    memset(regs->attr, 0, sizeof regs->attr);
    regs->attr[0].type = 2; regs->attr[0].size = 3; regs->attr[0].stride = 24; regs->attr[0].offset = 0;
    regs->attr[9].type = 2; regs->attr[9].size = 2; regs->attr[9].stride = 24; regs->attr[9].offset = 12;
    regs->attr[12].type = 2; regs->attr[12].size = 1; regs->attr[12].stride = 24; regs->attr[12].offset = 20;
    /* attribute 3 has no array, and the program doesn't read 12 */
    pcache[1].inputs = (1u << 0) | (1u << 3) | (1u << 9);
    d.inl = 1; d.slot = 1;
    draw_layout(&d);
    expect(d.nlive == 2 && d.live[0].idx == 0 && d.live[1].idx == 9,
           "draw_layout: the arrays the program reads, in order");
    expect(d.live[0].size == 3 && d.live[1].size == 2 && d.live[1].stride == 24,
           "draw_layout: each array's size and stride");
    expect(d.live[1].base == (const uint8_t *)regs->inline_buf + 12,
           "draw_layout: an inline batch's array where it is in the batch");
    expect(d.attr_at[0] == 0 && d.attr_at[9] == 4 && d.attr_at[3] == -1 && d.attr_at[1] == -1,
           "draw_layout: where each attribute is in a converted vertex, or -1");
    expect(d.const_mask == (1u << 3), "draw_layout: an attribute read with no array is a constant");
    expect(d.stride_floats == 8, "draw_layout: four floats an array");

    memset(&d, 0, sizeof d);
    pcache[1].inputs = 1u << 3;
    d.inl = 1; d.slot = 1;
    draw_layout(&d);
    expect(d.nlive == 0 && d.stride_floats == 4, "draw_layout: no arrays, a vertex of four floats still");
}

/* The vertex each converted one came from: its x, the vertex's number. */
static int gathered_in(const Nv2aDraw *d, const uint32_t *order, uint32_t n)
{
    uint32_t k;
    if (d->out_n != n) return 0;
    for (k = 0; k < n; k++)
        if (d->vbuf[k * d->stride_floats + (uint32_t)d->attr_at[0]] != (float)order[k]) return 0;
    return 1;
}

static void test_gather(void)
{
    struct Nv2aProgSlot *pcache = program_slots();
    static const uint32_t quads[12] = { 0, 1, 2, 2, 3, 0, 4, 5, 6, 6, 7, 4 };
    static const uint32_t strip[12] = { 0, 1, 3, 3, 2, 0, 2, 3, 5, 5, 4, 2 };
    Nv2aDraw d = { 0 };

    inline_batch(8);
    pcache[2].inputs = 1u << 0;
    d.inl = 1; d.slot = 2;
    d.mode = nv2a_prim(PRIM_QUADS, &d.fan_expand);
    expect(d.mode == NV2A_PRIM_TRIANGLES && d.fan_expand == 1, "nv2a_prim: a quad list, as triangles");
    expect(draw_indices(&d), "draw_gather: the quad list's indices");
    d.out_n = draw_out_count(d.n, d.fan_expand);
    draw_layout(&d);
    expect(draw_gather(&d) == 1 && d.vc_vb == 0, "draw_gather: an inline batch converted, not kept");
    expect(gathered_in(&d, quads, 12), "draw_gather: the quad list as 0 1 2, 2 3 0, each quad on");
    expect(d.vbuf[1 * d.stride_floats + 1] == 10.0f, "draw_gather: the attribute's other floats with it");

    memset(&d, 0, sizeof d);
    inline_batch(6);
    d.inl = 1; d.slot = 2;
    d.mode = nv2a_prim(PRIM_QUAD_STRIP, &d.fan_expand);
    expect(d.mode == NV2A_PRIM_TRIANGLES && d.fan_expand == 2, "nv2a_prim: a quad strip, as triangles");
    expect(draw_indices(&d), "draw_gather: the quad strip's indices");
    d.out_n = draw_out_count(d.n, d.fan_expand);
    draw_layout(&d);
    expect(draw_gather(&d) == 1, "draw_gather: the quad strip converted");
    expect(gathered_in(&d, strip, 12), "draw_gather: the quad strip as 0 1 3, 3 2 0, each quad two on");
}

static void test_clip(void)
{
    struct Nv2aRegs *regs = nv2a_regs_mut();
    struct Nv2aSurfaces *targets = nv2a_surfaces();
    Nv2aRenderState rs;

    targets->fbo_w = 640; targets->fbo_h = 480; targets->fbo_pw = 1280; targets->fbo_ph = 960;   /* drawn at twice */
    regs->wclip_valid = 1; regs->wclip_type = 0;
    regs->wclip_h[0] = 100u | (299u << 16);
    regs->wclip_v[0] = 50u | (149u << 16);
    memset(&rs, 0, sizeof rs);
    draw_clip(&rs);
    expect(rs.scissor_enable == 1, "draw_clip: a window smaller than the surface clips");
    expect(rs.scissor[0] == 200 && rs.scissor[1] == 100 && rs.scissor[2] == 600 && rs.scissor[3] == 300,
           "draw_clip: in raster pixels, the far corner inclusive (100..299 x 50..149 at twice)");

    regs->wclip_h[0] = 0u | (639u << 16);
    regs->wclip_v[0] = 0u | (479u << 16);
    memset(&rs, 0, sizeof rs);
    draw_clip(&rs);
    expect(rs.scissor_enable == 0, "draw_clip: a window that is the whole surface doesn't");
    regs->wclip_valid = 0;
}

static void test_wide(void)
{
    struct Nv2aRegs *regs = nv2a_regs_mut();
    struct Nv2aWideFrame *wide = nv2a_wide_frame();
    struct Nv2aProgSlot *pcache = program_slots();
    Nv2aDraw d = { 0 };
    float v[6 * 4];
    int k;

    regs->clip_w = NV2A_SCALE_FRAME_W; regs->clip_h = NV2A_SCALE_FRAME_H;
    regs->xf_mode = 2;                         /* a program, not fixed-function */
    pcache[3].inputs = 1u << 0;                            /* a 3D program */
    pcache[4].inputs = NV2A_WIDE_SCREEN_SPACE_INPUTS;      /* D3D's 2D pass-through */

    /* A 3D view in a window, x 40..279, on the left of a 16:9 frame. */
    nv2a_set_widescreen(1);
    nv2a_set_wide_scene(1);
    regs->wclip_valid = 1; regs->wclip_type = 0;
    regs->wclip_h[0] = 40u | (279u << 16);
    regs->wclip_v[0] = 100u | (299u << 16);
    wide->squeeze = 0;
    expect(draw_wide_framed(3) == -40.0f && wide->shift == -40.0f,
           "draw_wide_framed: a view in a window moved toward the centre by a quarter");
    expect(draw_wide_framed(4) == 0.0f, "draw_wide_framed: 2D isn't a framed view");
    nv2a_set_widescreen(0);
    expect(draw_wide_framed(3) == 0.0f && wide->shift == 0.0f, "draw_wide_framed: widescreen off, no move");
    regs->wclip_valid = 0;

    /* A 2D quad of the title's pixels, through its 640x480 viewport. */
    nv2a_set_widescreen(1);
    regs->u.vp_off[0] = 320.0f; regs->u.vp_off[1] = 240.0f;
    regs->u.vp_scale[0] = 320.0f; regs->u.vp_scale[1] = -240.0f;
    d.slot = 4; d.out_n = 6; d.stride_floats = 4; d.vbuf = v;
    for (k = 0; k < NUM_ATTRS; k++) d.attr_at[k] = -1;
    d.attr_at[0] = 0;
    for (k = 0; k < 6; k++) {                      /* x 100..200, y 50..90: an overlay */
        v[k * 4 + 0] = (k == 1 || k == 2 || k == 3) ? 200.0f : 100.0f;
        v[k * 4 + 1] = (k == 2 || k == 3 || k == 4) ? 90.0f : 50.0f;
        v[k * 4 + 2] = 0.0f; v[k * 4 + 3] = 1.0f;
    }
    draw_wide_squeeze(&d);
    expect(wide->squeeze == 1, "draw_wide_squeeze: an overlay is squeezed into the 4:3 screen");
    for (k = 0; k < 6; k++) {                      /* x 0..640, y 0..480: a backdrop */
        v[k * 4 + 0] = (k == 1 || k == 2 || k == 3) ? 640.0f : 0.0f;
        v[k * 4 + 1] = (k == 2 || k == 3 || k == 4) ? 480.0f : 0.0f;
    }
    draw_wide_squeeze(&d);
    expect(wide->squeeze == 0, "draw_wide_squeeze: a backdrop fills the wide screen");
    d.slot = 3;
    for (k = 0; k < 6; k++) {
        v[k * 4 + 0] = (k == 1 || k == 2 || k == 3) ? 200.0f : 100.0f;
        v[k * 4 + 1] = (k == 2 || k == 3 || k == 4) ? 90.0f : 50.0f;
    }
    draw_wide_squeeze(&d);
    expect(wide->squeeze == 0, "draw_wide_squeeze: 3D isn't squeezed");
    d.slot = 4;
    nv2a_set_widescreen(0);
    draw_wide_squeeze(&d);
    expect(wide->squeeze == 0, "draw_wide_squeeze: widescreen off, nothing squeezed");
}

static void issue(const char *what, Nv2aDraw *d, const char *want)
{
    s_log[0] = 0;
    draw_issue(d);
    if (strcmp(s_log, want)) {
        printf("FAIL draw_issue: %s\n  handed: %s\n  wanted: %s\n", what, s_log, want);
        s_fails++;
    }
}

static void test_issue(void)
{
    struct Nv2aSurfaces *targets = nv2a_surfaces();
    struct Nv2aLastSet *last_set = program_last();
    Nv2aDraw d = { 0 };
    char want[256];

    d.mode = NV2A_PRIM_TRIANGLES; d.out_n = 6; d.slot = 5; d.inl = 1;
    memset(&g_draw_rs, 0, sizeof g_draw_rs);
    g_draw_rs.depth_test = 1; g_draw_rs.depth_write = 1; g_draw_rs.depth_func = 0x203;
    snprintf(want, sizeof want, "draw %d 6", NV2A_PRIM_TRIANGLES);
    issue("an opaque draw, from its vertices", &d, want);
    d.vc_vb = 7; d.vc_i32 = 1;
    snprintf(want, sizeof want, "draw_indexed %d 6 1", NV2A_PRIM_TRIANGLES);
    issue("from the kept buffer, by its indices", &d, want);
    d.vc_seq = 1;
    snprintf(want, sizeof want, "draw %d 6", NV2A_PRIM_TRIANGLES);
    issue("from the kept buffer, its vertices in order", &d, want);
    d.vc_vb = 0; d.vc_seq = 0;
    targets->lost = 1;
    issue("on a lost surface, nothing", &d, "");
    targets->lost = 0;

    /* See-through, writing depth, with the alpha test, which the program
     * reads: its opaque pixels first, then its see-through ones with no
     * depth writes, then the state and the alpha test the title set. */
    g_draw_rs.blend_enable = 1; g_draw_rs.blend_src = 0x302; g_draw_rs.blend_dst = 0x303;
    g_draw_rs.alpha_test = 1;
    s_reads_alpha = 1;
    last_set->alpha_func = 3;
    snprintf(want, sizeof want, "uniform_i %d %d;draw %d 6;state depth_write 0;uniform_i %d %d;draw %d 6;"
             "uniform_i %d %d;state depth_write 1",
             NV2A_U_ALPHAFUNC, 3 | NV2A_PSH_ALPHA_OPAQUE, NV2A_PRIM_TRIANGLES,
             NV2A_U_ALPHAFUNC, 3 | NV2A_PSH_ALPHA_SEE, NV2A_PRIM_TRIANGLES, NV2A_U_ALPHAFUNC, 3);
    issue("a see-through draw that writes depth, split", &d, want);
    expect(g_draw_rs.depth_write == 1, "draw_issue: the state as the title set it after a split");
}

/* The decoder stamps the written constant. Each program tracks which
 * writes it has seen, even when another program uploaded them first. */
static int dev_const_part(int id, int first, const float *v, int n)
{
    expect(id == NV2A_U_C && first == 96 && n == 1 && v[0] == 2.0f,
           "partial upload contains only the changed constant");
    say("part");
    return 1;
}

static void test_constants(void)
{
    char want[128];
    s_dev.uniform_f_part = dev_const_part;
    s_log[0] = 0;
    nv2a_gl_method(NV097_SET_TRANSFORM_CONSTANT_LOAD, 96);
    nv2a_gl_method(NV097_SET_TRANSFORM_CONSTANT, 0x3F800000u); /* 1.0f */
    draw_consts(6);
    draw_consts(7);
    snprintf(want, sizeof want, "uniform_f %d %d;uniform_f %d %d",
             NV2A_U_C, NV2A_VSH_NUM_CONSTS, NV2A_U_C, NV2A_VSH_NUM_CONSTS);
    expect(!strcmp(s_log, want), "both programs start with the full constant file");

    s_log[0] = 0;
    nv2a_gl_method(NV097_SET_TRANSFORM_CONSTANT_LOAD, 96);
    nv2a_gl_method(NV097_SET_TRANSFORM_CONSTANT, 0x3F800000u);
    draw_consts(6);
    expect(!s_log[0], "writing the same value does not trigger an upload");

    nv2a_gl_method(NV097_SET_TRANSFORM_CONSTANT_LOAD, 96);
    nv2a_gl_method(NV097_SET_TRANSFORM_CONSTANT, 0x40000000u); /* 2.0f */
    draw_consts(6);
    expect(!strcmp(s_log, "part"), "first program gets the changed constant");
    draw_consts(6);
    expect(!strcmp(s_log, "part"), "first program is already current");
    draw_consts(7);
    expect(!strcmp(s_log, "part;part"), "second program still needs the changed constant");
    s_dev.uniform_f_part = NULL;
}

/* The probes' gate, as the run's switches leave it. */
static void test_probes_gate(void)
{
    int s;
    for (s = 0; s < SW_COUNT; s++)        /* none of the renderer's from outside */
        if (strncmp(switch_name((RecompSwitch)s), "RECOMP_GL_", 10) == 0)
            switches_put((RecompSwitch)s, NULL);
    draw_probes_arm();
    expect(!g_draw_probes_on, "draw_probes_arm: shut with none of the renderer's switches");
    switches_put(SW_RECOMP_GL_PROFILE, "1");
    draw_probes_arm();
    expect(!g_draw_probes_on, "draw_probes_arm: shut with RECOMP_GL_PROFILE alone");
    switches_put(SW_RECOMP_GL_STICKYLOG, "1");
    draw_probes_arm();
    expect(g_draw_probes_on, "draw_probes_arm: open with a probe's switch");
    switches_put(SW_RECOMP_GL_STICKYLOG, NULL);
    switches_put(SW_RECOMP_GL_PROFILE, NULL);
    draw_probes_arm();
    expect(!g_draw_probes_on, "draw_probes_arm: shut again once it is gone");
}

/* Both candidate mappings are inaccessible in this test. The census only
 * needs the arena mark. Any attempt to translate a guest address fails. */
static uint32_t s_mark;
uint32_t xbox_ContiguousAllocatedBytes(void) { return s_mark; }
ptrdiff_t xbox_GetMemoryOffset(void)
{
    fprintf(stderr, "draw_steps: unexpected guest memory access\n");
    exit(1);
}

static void test_dma_census(void)
{
    struct Nv2aRegs *regs = nv2a_regs_mut();
    Nv2aDraw d = { 0 };
    switches_put(SW_RECOMP_GL_DMACENSUS, "1");
    draw_probes_arm();
    expect(g_draw_probes_on, "DMA census opens the gate");
    regs->draws = 1;
    s_mark = 0x1000;
    regs->attr[0].offset = s_mark;
    d.out_n = 15;
    draw_probes_layout(&d);  /* low VA at the mark */
    s_mark = 0x02000000;
    regs->attr[0].offset = XBOX_CONTIG_BASE;
    d.out_n = 3;
    draw_probes_layout(&d);
    regs->attr[0].offset = GL_HEAP_BASE - 1;
    d.out_n = 6;
    draw_probes_layout(&d);
    regs->attr[0].offset = GL_HEAP_BASE;  /* first ambiguous address */
    d.out_n = 9;
    d.inl = 1;
    draw_probes_layout(&d);  /* no array to count */
    d.inl = 0;
    draw_probes_layout(&d);
    regs->attr[0].offset = s_mark;
    d.out_n = 12;
    regs->draws = 200000;  /* trigger the report checked by run.py */
    draw_probes_layout(&d);
    switches_put(SW_RECOMP_GL_DMACENSUS, NULL);
    draw_probes_arm();
}

static void dev_invalidate(void) { say("invalidate"); }
static void dev_xray_state(const Nv2aRenderState *rs)
{
    expect(!rs->blend_enable && !rs->cull_enable && rs->depth_func == 0x207,
           "x-ray bypasses blending, culling and the depth comparison");
    say("xray");
}

static void test_before_draw(void)
{
    struct Nv2aDrawDiagnostics *diag = nv2a_draw_diagnostics();
    struct Nv2aRegs *regs = nv2a_regs_mut();
    Nv2aDraw d = { .slot = 5, .n = 150, .out_n = 150, .mode = NV2A_PRIM_TRIANGLES };
    char want[128];
    regs->xf_mode = 2;
    program_slots()[d.slot].uses_a0 = 1;
    draw_probes_viewport();
    draw_probes_viewport();  /* same state, no second report */
    s_dev.state = dev_xray_state;
    s_dev.state_invalidate = dev_invalidate;
    s_reads_alpha = 1;
    program_last()->alpha_func = 3;
    g_draw_rs.blend_enable = g_draw_rs.cull_enable = 1;
    g_draw_rs.depth_func = 0x203;
    s_log[0] = 0;
    expect(!draw_probes_before(&d), "ordinary palette draw proceeds");
    expect(diag->slot_draws[d.slot] == 1 && diag->frame_chars == 1,
           "frame dump counters run with the gate shut");

    switches_put(SW_RECOMP_GL_XRAY, "1");
    draw_probes_arm();
    program_slots()[d.slot].uses_a0 = 0;
    expect(!draw_probes_before(&d), "x-ray skips ordinary geometry");
    program_slots()[d.slot].uses_a0 = 1;
    regs->xf_mode = NV2A_XF_MODE_FIXED;
    expect(!draw_probes_before(&d), "x-ray skips fixed-function draws");
    regs->xf_mode = 2;
    nv2a_surfaces()->lost = 1;
    expect(!draw_probes_before(&d), "x-ray skips a lost surface");
    nv2a_surfaces()->lost = 0;
    expect(!s_log[0], "no device calls until an eligible x-ray draw");
    expect(draw_probes_before(&d), "x-ray replaces the ordinary draw");
    snprintf(want, sizeof want, "xray;uniform_i %d 0;draw %d 150;invalidate",
             NV2A_U_ALPHAFUNC, NV2A_PRIM_TRIANGLES);
    expect(!strcmp(s_log, want), "x-ray draws once and invalidates device state");
    expect(program_last()->alpha_func == -1 && g_draw_rs.depth_func == 0x203
           && g_draw_rs.blend_enable && g_draw_rs.cull_enable,
           "x-ray invalidates the alpha uniform and preserves the draw state");
    switches_put(SW_RECOMP_GL_XRAY, NULL);
    draw_probes_arm();
}

int main(void)
{
    switches_put(SW_RECOMP_GL, "1");   /* the renderer on, as RECOMP_GL=1 */
    prof_enable(0);
    /* Widescreen off until a case turns it on, at its default shape, 16:9:
     * set, it isn't asked of the window's settings, which aren't here. */
    nv2a_set_widescreen(0);
    s_dev.prog_uses = dev_prog_uses;
    s_dev.uniform_i = dev_uniform_i;
    s_dev.uniform_f = dev_uniform_f;
    s_dev.state = dev_state;
    s_dev.draw = dev_draw;
    s_dev.draw_indexed = dev_draw_indexed;
    nv2a_gl_set_device(&s_dev);
    expect(nv2a_gl_device() == &s_dev, "draw uses the installed device");
    expect(nv2a_regs() == nv2a_regs_mut(), "draw reads the register file used by the method decoder");

    expect(nv2a_surfaces()->current == -1, "no surface bound before the first draw");
    expect(nv2a_wide_frame()->hud_side == NV2A_WIDE_HUD_NONE, "no HUD mark before the first draw");
    expect(program_const_stamps()->clock == 1 && program_const_stamps()->last == 0,
           "the first constant change gets stamp one");

    test_indices();
    test_out_count();
    test_layout();
    test_gather();
    test_clip();
    test_wide();
    test_issue();
    test_constants();
    test_probes_gate();
    test_dma_census();
    test_before_draw();
    if (s_fails) {
        printf("draw_steps: %d failed\n", s_fails);
        return 1;
    }
    printf("draw_steps: the indices, the vertex count, the layout, the gather's order, the clip, "
           "widescreen's decisions, the draw call, constant uploads, the probes' gate, DMA routes and x-ray\n");
    return 0;
}
