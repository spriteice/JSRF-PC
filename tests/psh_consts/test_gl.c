/* Run with: python tests/psh_consts/run.py
 *
 * src/nv2a_gl/nv2a_gl.c and nv2a_program.c whole, which has the program key
 * and the shader cache's state, linked with the other units beside them
 * (run.py), with no surface, so the renderer never starts and no GL call is
 * made: the combiner constants as uniforms (nv2a_psh_consts.h), from the
 * front half's side.
 * - The program key (psh_hash) stays the same while the title writes new
 *   constants and a new alpha reference, and changes with a combiner word.
 * - The shader cache is handed one state for both (sc_state_note), the
 *   combiner part of it the key.
 * - The constants go to the program (psh_consts_send) when they changed
 *   since it last had them, and after a program switch, as pshC[] holds
 *   them; not when nothing changed, nor to a program that doesn't read them.
 * - CLIPPLANE compare bits reach the fragment shader independently of writes
 *   to the shadow comparison register.
 * The shader cache and the device are stand-ins here, which keep what they
 * are handed.
 */
#include "nv2a_gl.c"
#include "nv2a_program.c"

#define STATE_MAX (NV2A_VSH_MAX_INSNS * 16 + sizeof(Nv2aPshState))

static unsigned char s_state[2][STATE_MAX];
static uint32_t s_state_len[2];
static int s_states;

int nv2a_sc_is_open(void) { return 1; }

void nv2a_sc_state_add(uint32_t layout, uint32_t kind, const void *data, uint32_t len)
{
    (void)layout; (void)kind;
    if (s_states < 2 && len <= STATE_MAX) {
        memcpy(s_state[s_states], data, len);
        s_state_len[s_states] = len;
    }
    s_states++;
}

static int s_reads = 1, s_sent, s_sent_n;
static float s_sent_v[NV2A_PSH_NCONSTS * 4];

static int dev_prog_uses(uint32_t prog, int id) { (void)prog; return s_reads && id == NV2A_U_PSHC; }

static void dev_uniform_f(int id, const float *v, int n)
{
    if (id != NV2A_U_PSHC) return;
    s_sent++;
    s_sent_n = n;
    memcpy(s_sent_v, v, sizeof s_sent_v);
}

static Nv2aGfx s_dev;
static int s_fails;

static void expect(int ok, const char *what)
{
    if (!ok) { printf("FAIL %s\n", what); s_fails++; }
}

/* Whether the constants last sent are pshC[] as these words make it. */
static int sent_as(void)
{
    uint32_t w[NV2A_PSH_NCONSTS];
    float v[NV2A_PSH_NCONSTS * 4];
    nv2a_psh_const_words(w, &nv2a_regs()->psh);
    nv2a_psh_const_values(v, w);
    return s_sent_n == NV2A_PSH_NCONSTS && !memcmp(v, s_sent_v, sizeof v);
}

static void check_clip_planes(void)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    static char glsl[96 * 1024];
    static const uint8_t compare[4] = { 1, 2, 4, 8 };
    uint32_t key;
    int stage, component;

    /* Use the wire addresses independently of the header under test.
     * Mode 5 in each five-bit field selects CLIPPLANE on all four stages. */
    nv2a_gl_method(NV097_SET_SHADER_STAGE_PROGRAM, 5u | (5u << 5) | (5u << 10) | (5u << 15));
    nv2a_gl_method(0x1E6C, 3);
    expect(regs->shadow_depth_func == 3 && regs->shader_clip_mode == 0,
           "shadow depth write leaves the initial clip mode alone");
    nv2a_gl_method(0x17F8, 0x8421);
    expect(regs->shadow_depth_func == 3 && regs->shader_clip_mode == 0x8421,
           "clip mode write leaves shadow depth alone");
    psh_sync_textures();
    key = psh_hash();

    nv2a_gl_method(0x1E6C, 6);
    psh_sync_textures();
    expect(regs->shadow_depth_func == 6 && regs->shader_clip_mode == 0x8421,
           "later shadow depth write preserves the clip mode");
    expect(psh_hash() == key, "shadow depth does not select a new shader");
    expect(nv2a_psh_emit_glsl(&regs->psh, glsl, sizeof glsl) > 0, "emit CLIPPLANE shader");
    for (stage = 0; stage < 4; stage++) {
        expect(regs->psh.tex_mode[stage] == 5 && regs->psh.clip_cmp[stage] == compare[stage],
               "CLIPPLANE stage gets its own nibble");
        /* 0x8421 selects >= for x on stage 0, y on 1, z on 2 and w on 3. */
        for (component = 0; component < 4; component++) {
            char clause[64];
            snprintf(clause, sizeof clause, "if (oT%d.%c %s 0.0) NV2A_DISCARD;",
                     stage, "xyzw"[component], component == stage ? ">=" : "<");
            expect(strstr(glsl, clause) != NULL, clause);
        }
    }
    nv2a_gl_method(0x17F8, 0);
    psh_sync_textures();
    expect(regs->shadow_depth_func == 6 && psh_hash() != key,
           "clearing clip mode changes the shader independently of shadow depth");
}

int main(void)
{
    static const unsigned char head[16] = { 1, 2, 3, 4 };   /* a vertex program's words */
    uint32_t h;
    int i, sent;

    switches_put(SW_RECOMP_GL, "1");   /* the renderer on, as RECOMP_GL=1 */
    prof_enable(0);

    /* Two stages and a final combiner, as a title sets them up. */
    nv2a_gl_method(NV097_SET_COMBINER_CONTROL, 2u | (1u << 12) | (1u << 16));
    nv2a_gl_method(NV097_SET_COMBINER_COLOR_ICW, 0x01200000u);
    nv2a_gl_method(NV097_SET_COMBINER_COLOR_OCW, 0x0C0u);
    nv2a_gl_method(NV097_SET_COMBINER_COLOR_ICW + 4, 0x0C200220u);
    nv2a_gl_method(NV097_SET_COMBINER_COLOR_OCW + 4, 0xC00u);
    nv2a_gl_method(NV097_SET_COMBINER_SPECULAR_FOG_CW0, 0x00000C0Fu);
    nv2a_gl_method(NV097_SET_COMBINER_SPECULAR_FOG_CW1, 0x01201200u);
    for (i = 0; i < NV2A_PSH_STAGES; i++) {
        nv2a_gl_method(NV097_SET_COMBINER_FACTOR0 + 4 * i, 0x10203040u + (uint32_t)i);
        nv2a_gl_method(NV097_SET_COMBINER_FACTOR1 + 4 * i, 0x50607080u + (uint32_t)i);
    }
    nv2a_gl_method(0x1E20, 0x11223344u);   /* NV097_SET_SPECULAR_FOG_FACTOR */
    nv2a_gl_method(0x1E24, 0x55667788u);
    nv2a_regs_mut()->psh.alpha_ref = 0.25f;

    /* The key, through a fade: each constant and the reference changed. */
    h = psh_hash();
    sc_state_note(SC_PROGRAM, head, sizeof head);
    for (i = 0; i < NV2A_PSH_STAGES; i++) {
        nv2a_gl_method(NV097_SET_COMBINER_FACTOR0 + 4 * i, 0x01010101u * (uint32_t)i);
        nv2a_gl_method(NV097_SET_COMBINER_FACTOR1 + 4 * i, 0xFF000000u - (uint32_t)i);
        expect(psh_hash() == h, "the key, with a stage's constants changed");
    }
    nv2a_gl_method(0x1E20, 0xA0B0C0D0u);
    expect(psh_hash() == h, "the key, with the final combiner's C0 changed");
    nv2a_gl_method(0x1E24, 0x0A0B0C0Du);
    expect(psh_hash() == h, "the key, with the final combiner's C1 changed");
    nv2a_regs_mut()->psh.alpha_ref = 0.75f;
    expect(psh_hash() == h, "the key, with the alpha reference changed");
    sc_state_note(SC_PROGRAM, head, sizeof head);

    /* The shader cache: one state for both, its combiner part the key. */
    expect(s_states == 2 && s_state_len[0] == sizeof head + sizeof(Nv2aPshState)
           && s_state_len[1] == s_state_len[0], "two states handed over, each the whole state");
    expect(!memcmp(s_state[0], s_state[1], s_state_len[0]), "the same state for both");
    { Nv2aPshState key;
      nv2a_psh_key(&key, &nv2a_regs()->psh);
      expect(!memcmp(s_state[1] + sizeof head, &key, sizeof key), "the combiner part is the key"); }

    /* ... and a different program when a combiner changes. */
    nv2a_gl_method(NV097_SET_COMBINER_COLOR_ICW + 4, 0x0C200120u);
    expect(psh_hash() != h, "the key, with a combiner word changed");
    nv2a_gl_method(NV097_SET_COMBINER_COLOR_ICW + 4, 0x0C200220u);
    expect(psh_hash() == h, "the key, with the combiner word back");

    /* The constants sent: the first time, not again until one changes, again
     * after a program switch, and never to a program that doesn't read them. */
    s_dev.prog_uses = dev_prog_uses;
    s_dev.uniform_f = dev_uniform_f;
    nv2a_gl_set_device(&s_dev);
    program_slots()[0].prog = 1;
    psh_consts_send(0);
    expect(s_sent == 1 && sent_as(), "sent the first time, as pshC[] holds them");
    psh_consts_send(0);
    expect(s_sent == 1, "not sent again unchanged");
    nv2a_gl_method(NV097_SET_COMBINER_FACTOR1 + 4 * 2, 0x00FF8000u);
    psh_consts_send(0);
    expect(s_sent == 2 && sent_as(), "sent when a stage's C1 changed");
    expect(s_sent_v[4 * NV2A_PSH_C1(2) + 1] > 0.5f && s_sent_v[4 * NV2A_PSH_C1(2) + 1] < 0.51f,
           "stage 2's C1 at its place, its green half way");
    nv2a_gl_method(0x1E24, 0x40000000u);
    psh_consts_send(0);
    expect(s_sent == 3 && sent_as(), "sent when the final combiner's C1 changed");
    program_last()->psh_ok = 0;                   /* as a program switch leaves it */
    psh_consts_send(0);
    expect(s_sent == 4 && sent_as(), "sent after a program switch");
    sent = s_sent;
    s_reads = 0;
    nv2a_gl_method(NV097_SET_COMBINER_FACTOR0, 0x12345678u);
    psh_consts_send(0);
    expect(s_sent == sent, "not sent to a program that doesn't read them");

    check_clip_planes();
    if (s_fails) { printf("psh_consts: %d case(s) FAIL\n", s_fails); return 1; }
    printf("psh_consts: program key, shader cache, constants and clip planes pass\n");
    return 0;
}
