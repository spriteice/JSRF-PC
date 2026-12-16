/* The programs: the vertex and combiner programs built for a draw, their
 * constants, and the fixed-function ones. Moved from nv2a_gl.c as it was. */

#include "nv2a_program.h"
#include "nv2a_backend.h"
#include "nv2a_gl_internal.h"
#include "nv2a_gl_platform.h"
#include "nv2a_pace.h"
#include "nv2a_psh.h"
#include "nv2a_psh_consts.h"
#include "nv2a_regs.h"
#include "nv2a_shader_cache.h"
#include "nv2a_surface.h"
#include "nv2a_tex_decode.h"
#include "nv2a_vsh.h"
#include "platform/hash.h"

static struct Nv2aProgSlot nv2a_gl_pcache[PROG_CACHE];
static struct Nv2aLastSet nv2a_gl_last;

static struct Nv2aConstStamps s_const_stamps = { .clock = 1 };

const struct Nv2aConstStamps *program_const_stamps(void) { return &s_const_stamps; }

void program_const_changed(uint32_t i)
{
    s_const_stamps.stamp[i] = s_const_stamps.clock;
    s_const_stamps.last = s_const_stamps.clock;
}

void program_consts_sent(int slot)
{
    /* Up to date now. A change since the clock last ticked moves it on,
     * so that the next change is told apart from what was just sent. */
    if (s_const_stamps.last == s_const_stamps.clock) {
        if (++s_const_stamps.clock == 0xFFFFFFF0u) {
            /* Four billion uploads in: start the clock again, and every
             * program from nothing. */
            int k;
            memset(s_const_stamps.stamp, 0, sizeof s_const_stamps.stamp);
            for (k = 0; k < PROG_CACHE; k++) nv2a_gl_pcache[k].csync = 0;
            s_const_stamps.clock = 1; s_const_stamps.last = 0;
        }
    }
    nv2a_gl_pcache[slot].csync = s_const_stamps.clock;
}

/* Uniforms, by name (nv2a_backend.h), for the program in use.
 * `nv2a_gl_uses` is whether the program at a cache slot reads one at all:
 * work for one it does not is skipped, as it always was when a GL location
 * came back -1. */
int nv2a_gl_uses(int slot, int id)
{
    return nv2a_gl_device()->prog_uses(nv2a_gl_pcache[slot].prog, id);
}

/* Find a compiled program by hash, or -1. Open addressing: a run of used slots
 * with different hashes is a collision chain, and an empty slot ends it. */
static int pcache_find(uint32_t hash)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    uint32_t i;
    for (i = 0; i < PROG_CACHE; i++) {
        uint32_t k = (hash + i) & (PROG_CACHE - 1);
        if (!nv2a_gl_pcache[k].used) return -1;
        if (nv2a_gl_pcache[k].hash == hash) {
            nv2a_gl_pcache[k].last_draw = regs->draws;
            return (int)k;
        }
    }
    return -1;
}

/* A slot to compile into. The first free one on the probe chain, or -- only if
 * the table is genuinely full -- the least recently drawn. */
static int pcache_alloc(uint32_t hash)
{
    uint32_t i, oldest = 0xFFFFFFFFu;
    int victim = (int)(hash & (PROG_CACHE - 1));
    for (i = 0; i < PROG_CACHE; i++) {
        uint32_t k = (hash + i) & (PROG_CACHE - 1);
        if (!nv2a_gl_pcache[k].used) return (int)k;
        if (nv2a_gl_pcache[k].last_draw < oldest) {
            oldest = nv2a_gl_pcache[k].last_draw; victim = (int)k;
        }
    }
    return victim;
}

/* ---- shaders ------------------------------------------------------------ */

/* RECOMP_GL_SOLID: paint every fragment opaque magenta and ignore depth.
 * When a frame comes back empty this says, in one run, whether the geometry
 * is reaching the surface at all -- which is a different bug from it being
 * shaded to black or hidden behind the depth test. The shader is
 * nv2a_psh_emit_solid(); this is its buffer. */
static char *frag_solid(void)
{
    static char *src;
    if (!src) {
        src = (char *)malloc(16 * 1024);
        if (src && !nv2a_psh_emit_solid(src, 16 * 1024)) {
            free(src); src = NULL;
        }
    }
    return src;
}

/* A #define spliced into generated source: after the #version line, which
 * GLSL requires to come first. Returns a new string, or NULL to keep the
 * original. */
static char *splice_define(const char *src, const char *def)
{
    size_t head = 0, len, dl = strlen(def);
    char *out;
    if (!src) return NULL;
    if (strncmp(src, "#version", 8) == 0) {
        const char *nl = strchr(src, '\n');
        if (!nl) return NULL;
        head = (size_t)(nl - src) + 1;
    }
    len = strlen(src);
    out = (char *)malloc(len + dl + 1);
    if (!out) return NULL;
    memcpy(out, src, head);
    memcpy(out + head, def, dl);
    memcpy(out + head + dl, src + head, len - head + 1);
    return out;
}

/* Build a program from generated source, with the bring-up switches that
 * work by editing it.
 *
 * RECOMP_GL_ZVIEW turns every fragment shader into a depth view (the
 * emitter carries the epilogue behind an #ifdef; this is only the switch).
 * RECOMP_GL_Z01 takes the program's depth as the 0..1 it already is, rather
 * than dividing it by a clip range it never used. */
int gl_z01(void)
{
    return sw_given(SW_RECOMP_GL_Z01);
}
static uint32_t build_program(const char *vsrc, const char *fsrc, const char *what)
{
    const Nv2aGfx *gfx = nv2a_gl_device();
    const int zview = sw_given(SW_RECOMP_GL_ZVIEW);
    char *v2 = NULL, *f2 = NULL;
    uint32_t prog;
    if (zview) f2 = splice_define(fsrc, "#define NV2A_ZVIEW_ON 1\n");
    if (gl_z01()) v2 = splice_define(vsrc, "#define NV2A_Z01 1\n");
    { double t0 = mono_now(), dt;
      prog = gfx->prog_new(v2 ? v2 : vsrc, f2 ? f2 : fsrc, what);
      dt = mono_now() - t0;
      pace_note_compile(dt); }
    free(v2); free(f2);
    return prog;
}

/* Translate the current vertex program and link it against the fragment
 * shader, caching on the microcode's hash: a title re-uploads the same
 * program constantly, and compiling per draw would dominate the frame. */
/* Which texture stages this draw actually has bound, and whether each one's
 * alpha is all it carries. The combiner shader is generated against that, so
 * a stage coming and going produces a different shader rather than a sampler
 * reading from nothing. */
/* Why a stage was judged not to have a texture. A surface that renders flat
 * and untextured looks the same whatever the reason, and the reasons are
 * different bugs: the title disabling the stage, an offset that never
 * arrived, or a size we failed to derive from the format register. */
static uint32_t g_tex_dead[4][3];   /* [stage][0=disabled 1=no offset 2=no size] */

static void psh_sync_textures(void)
{
    struct Nv2aRegs *regs = nv2a_regs_mut();
    int i;
    for (i = 0; i < 4; i++) {
        const TexStage *t = &regs->tex[i];
        int live = (t->enabled || (i == 0 && !t->control0))
                && t->offset && t->width && t->height;
        if (!live) {
            if (!(t->enabled || (i == 0 && !t->control0))) g_tex_dead[i][0]++;
            else if (!t->offset)                          g_tex_dead[i][1]++;
            else                                          g_tex_dead[i][2]++;
        }
        /* The stage's texture shader mode decides whether it is sampled at
         * all: NONE means the sampler is never touched, whatever is bound. */
        { uint32_t mode = (regs->shader_stage_prog >> (5 * i)) & 31u;
          regs->psh.tex_mode[i] = (uint8_t)mode;
          /* Which earlier stage a BUMPENVMAP stage takes its (du, dv) from:
           * stage 1 always from 0; 2 and 3 from SET_SHADER_OTHER_STAGE_INPUT
           * (xemu psh.c, input_tex). */
          regs->psh.bump_src[i] = (uint8_t)(i == 2 ? ((regs->shader_other_input >> 16) & 1u)
                                      : i == 3 ? ((regs->shader_other_input >> 20) & 3u) : 0u);
          if (regs->psh.bump_src[i] >= i) regs->psh.bump_src[i] = 0;
          regs->psh.tex_signed[i] = 0;   /* set below for bump sources */
          regs->psh.clip_cmp[i] = (uint8_t)((regs->shader_clip_mode >> (4 * i)) & 15u);
          if (mode == 0 || mode == 4 || mode == 5) live = 0; }
        regs->psh.tex_bound[i] = (uint8_t)(live ? 1 : 0);
        /* A8 and the swizzled A8: colour comes back as zero from GL and as
         * one from the console. */
        regs->psh.tex_alpha_only[i] = (uint8_t)((t->color == 0x19 || t->color == 0x1F)
                                            ? 1 : 0);
    }
    /* Keep the bump fields out of the program key unless a stage uses them:
     * a signed bit on a texture nobody bumps from changes nothing. */
    /* A bump stage's (du, dv) are signed bytes whatever the title's sign
     * bits say (xemu reads them as two's complement unless the texture is
     * already signed). A source decoded from guest memory is uploaded with
     * those two bytes offset by 0x80 (g_upload_bias_bg) so that filtering
     * interpolates them as numbers rather than as bit patterns -- two's
     * complement read unsigned jumps from 255 to 0 at every zero crossing,
     * and a linear filter turns each crossing into a spike. A surface used
     * as a source cannot be re-encoded and is read raw.
     * tex_signed: 0x10 = offset-binary source, 0x20 = raw two's complement. */
    { uint8_t need[4] = { 0, 0, 0, 0 }; int k;
      for (k = 1; k < 4; k++)
          if (regs->psh.tex_mode[k] == 6 || regs->psh.tex_mode[k] == 7) need[regs->psh.bump_src[k]] = 1;
          else regs->psh.bump_src[k] = 0;
      regs->psh.bump_src[0] = 0;
      for (k = 0; k < 4; k++)
          regs->psh.tex_signed[k] = !need[k] ? 0
              : surface_find(regs->tex[k].offset, regs->tex[k].width, regs->tex[k].height, 1) >= 0
                ? 0x20 : 0x10; }
    regs->psh.alpha_test = (uint8_t)(regs->alpha_test ? 1 : 0);
    regs->psh.alpha_func = (uint32_t)regs->alpha_func;
    regs->psh.alpha_ref  = regs->alpha_ref;
    /* What the title wrote to CONTROL0; RECOMP_GL_WBUFFER=1 forces it on. */
    regs->psh.w_buffer = (uint8_t)(sw_int(SW_RECOMP_GL_WBUFFER) ? 1u : ((regs->control0 >> 16) & 1u));
}

/*
 * Sticky vertex attributes (do_draw_body keeps them, and the fixed-function
 * programs read them).
 *
 * The hardware keeps one current value per vertex attribute, and fetching a
 * vertex from an array writes into it: after a draw, every attribute that
 * came from an array is left holding the last vertex's value, and the next
 * draw that leaves that attribute's array disabled reads it. xemu models it
 * the same way (pgraph_gl_bind_vertex_attributes: the "provoking" element of
 * every enabled array is copied into the attribute's inline value).
 *
 * This used to keep only what the title set explicitly with the
 * SET_VERTEX_DATA methods, which this title never does for the normal -- and
 * the pause map's counter box is five lit draws with no normal array of their
 * own. On the console they are lit with the normal the map's own geometry
 * left behind, one that faces the viewer, and come out in the colours the
 * title gives the light for each of them; here they got a normal of nothing
 * and came out black.
 */

/* The combiner state's half of the program key, hashed again only when it
 * changed: comparing it costs a few nanoseconds, hashing it a byte at a time
 * a few hundred. It leaves out what the shader reads as uniforms
 * (nv2a_psh_key), so a fade through a constant keeps its program. */
uint32_t psh_hash(void)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    static Nv2aPshState last;
    static uint32_t h;
    static int valid;
    Nv2aPshState key;
    nv2a_psh_key(&key, &regs->psh);
    if (!valid || memcmp(&last, &key, sizeof last)) {
        memcpy(&last, &key, sizeof last);
        h = nv2a_gl_fnv(&key, sizeof key);
        valid = 1;
    }
    return h;
}

/* The combiner constants (nv2a_psh_consts.h), sent to the program when they
 * changed since it last had them: a fade changes one a frame, and most draws
 * none. */
void psh_consts_send(int slot)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    const Nv2aGfx *gfx = nv2a_gl_device();
    uint32_t w[NV2A_PSH_NCONSTS];
    float v[NV2A_PSH_NCONSTS * 4];
    if (!nv2a_gl_uses(slot, NV2A_U_PSHC)) return;
    nv2a_psh_const_words(w, &regs->psh);
    if (nv2a_gl_last.psh_ok && !memcmp(w, nv2a_gl_last.psh_c, sizeof w)) return;
    nv2a_psh_const_values(v, w);
    gfx->uniform_f(NV2A_U_PSHC, v, NV2A_PSH_NCONSTS);
    memcpy(nv2a_gl_last.psh_c, w, sizeof w);
    nv2a_gl_last.psh_ok = 1;
}

/* Which inputs a fixed-function batch actually has.
 *
 * The emitted shader declares only the arrays the batch supplies; an
 * attribute the title left as a set constant still reads correctly through
 * fetch(), which copies the constant into the packed vertex, so "has an
 * array" and "has a value" are the same question here. Position is always
 * present -- do_draw() rejects a batch without it before this is reached. */

/*
 * Texture coordinate generation, for the fixed-function transform
 * (NV097_SET_TEXGEN_S..Q): which components of which stage the T&L unit makes
 * itself, and what that needs read.
 *
 * The normal-based modes are made (see emit_ff). The two linear modes would
 * need the planes as uniforms of their own and this title has not been seen
 * to ask for them: their components stay the vertex's own, and the first
 * batch that asks says so.
 */
static void texgen_describe(Nv2aVshFixed *f)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    int s, c, nrm = 0;
    for (s = 0; s < 4; s++) {
        int any = 0;
        for (c = 0; c < 4; c++) {
            uint8_t code = NV2A_TEXGEN_OFF;
            switch (regs->texgen[s][c]) {
            case 0x2402: if (c < 2) code = NV2A_TEXGEN_SPHERE_MAP; break;
            case 0x8511: if (c < 3) code = NV2A_TEXGEN_NORMAL_MAP; break;
            case 0x8512: if (c < 3) code = NV2A_TEXGEN_REFLECTION_MAP; break;
            case 0: break;
            default: {
                static int said;
                if (said++ < 4)
                    recomp_log(RL_INFO, GL, " texture coordinates generated by mode %04X (stage %d, %c) "
                            "are not made: the vertex's own are used\n", regs->texgen[s][c], s, "STRQ"[c]);
                break; }
            }
            f->texgen[s][c] = code;
            if (code) { any = 1; nrm = 1; }
        }
        /* The components left to the vertex read its coordinate -- the
         * attribute's latched value when the batch has no array of them. */
        if (any) f->inputs_read |= 1u << (9 + s);
    }
    if (nrm && !f->lit) {
        f->inputs_read |= 1u << 2; f->has_normal = 1;
        f->tg_normalize = regs->normalization ? 1 : 0;
    }
}

static void ff_describe(Nv2aVshFixed *f)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    int i;
    memset(f, 0, sizeof *f);
    f->inputs_read = 1u;                       /* v0, position */
    if (regs->attr[3].size) { f->inputs_read |= 1u << 3;  f->has_diffuse = 1; }
    if (regs->attr[4].size) { f->inputs_read |= 1u << 4;  f->has_specular = 1; }
    for (i = 0; i < 4; i++)
        if (regs->attr[9 + i].size) f->inputs_read |= 1u << (9 + i);
    f->tex_matrix = (uint8_t)(regs->ff_texmat_enable & 0xF);
    /* How the fog distance is made. Part of the shape whether or not fog is
     * on: the title switches fog on and off between neighbouring batches,
     * and with the enable left to a uniform those share one program. */
    f->fog_gen = (uint8_t)(regs->fog_gen_mode <= 6 ? regs->fog_gen_mode : 0xFF);
    if (f->fog_gen == 6 && regs->attr[5].size) f->inputs_read |= 1u << 5;
    f->lit = (uint8_t)(regs->ff_lighting ? 1 : 0);
    if (f->lit) {
        /* Lit, the normal is always read: from its array when the batch has
         * one, otherwise the attribute's current value (Sticky vertex
         * attributes, above). */
        f->inputs_read |= 1u << 2; f->has_normal = 1;
        f->colmat = (uint8_t)(regs->color_material & 0xFF);
        f->lflags = (uint8_t)(((regs->light_control & 1u) ? 1 : 0)
                            | ((regs->light_control & (1u << 16)) ? 2 : 0)
                            | (regs->specular_enable ? 4 : 0)
                            | (regs->normalization ? 8 : 0));
        f->light_mask = (uint16_t)(regs->light_enable_mask & 0xFFFFu);
    }
    texgen_describe(f);
}

/*
 * What the shader cache keeps of a program besides its sources: the NV2A state
 * it was translated from (nv2a_sc_state_add) -- the fixed-function descriptor
 * or the vertex program's microcode, then the combiner state. At start-up each
 * is translated again (shader_cache_states), so a new translator finds the
 * programs it makes differently already built. SC_LAYOUT is how those bytes
 * are laid out, and changes with Nv2aVshFixed and Nv2aPshState: a state of
 * another layout is dropped at start-up, and its program with it, which is
 * built again when the game next asks for it. Raising it is a change to note
 * in CHANGELOG-JSRF-PC.md. The combiner state is kept as its key
 * (nv2a_psh_key), without the constants; one kept with them makes the same
 * program, since the shader no longer reads them from its source.
 */
enum { SC_FIXED, SC_PROGRAM };

static void sc_state_note(uint32_t kind, const void *head, uint32_t hlen)
{
    const struct Nv2aRegs *regs = nv2a_regs();
    unsigned char st[NV2A_VSH_MAX_INSNS * 16 + sizeof(Nv2aPshState)];
    Nv2aPshState key;
    if (!nv2a_sc_is_open() || hlen > NV2A_VSH_MAX_INSNS * 16) return;
    nv2a_psh_key(&key, &regs->psh);
    memcpy(st, head, hlen);
    memcpy(st + hlen, &key, sizeof key);
    nv2a_sc_state_add(SC_LAYOUT, kind, st, hlen + (uint32_t)sizeof regs->psh);
}

/* A state's sources, as the draw that kept it made them: 1, or 0 for one
 * this translator cannot read. */
int sc_state_emit(uint32_t kind, const unsigned char *st, uint32_t len, char *v, char *f)
{
    Nv2aPshState ps;
    uint32_t hlen = len - (uint32_t)sizeof ps;
    int ok = 0;
    if (len < sizeof ps) return 0;
    memcpy(&ps, st + hlen, sizeof ps);
    if (kind == SC_FIXED && hlen == sizeof(Nv2aVshFixed)) {
        Nv2aVshFixed ff;
        memcpy(&ff, st, sizeof ff);
        ok = nv2a_vsh_emit_ff_glsl(&ff, v, 96 * 1024);
    } else if (kind == SC_PROGRAM && hlen && hlen % 16 == 0 && hlen <= NV2A_VSH_MAX_INSNS * 16) {
        uint32_t tok[NV2A_VSH_MAX_INSNS * 4];
        Nv2aVshProgram vp;
        memcpy(tok, st, hlen);
        ok = nv2a_vsh_decode(tok, (int)(hlen / 16), &vp) > 0
          && nv2a_vsh_emit_glsl(&vp, v, 96 * 1024);
    }
    return ok && nv2a_psh_emit_glsl(&ps, f, 96 * 1024);
}

static int ff_program_for_current(void)
{
    struct Nv2aRegs *regs = nv2a_regs_mut();
    const Nv2aGfx *gfx = nv2a_gl_device();
    Nv2aVshFixed f;
    uint32_t hash, prog;
    char *vsrc, *fsrc;
    int slot;

    ff_describe(&f);
    psh_sync_textures();
    /* A namespace of its own: hashing the descriptor alone could collide with
     * a translated program's microcode hash, and the two are not
     * interchangeable. */
    hash = 0xF1EDF1EDu;   /* a namespace of its own */
    hash = hash * FNV32_PRIME + nv2a_gl_fnv(&f, sizeof f);
    hash = hash * FNV32_PRIME + psh_hash();
    { int hit = pcache_find(hash);
      if (hit >= 0) return hit; }
    slot = pcache_alloc(hash);

    vsrc = (char *)malloc(96 * 1024);
    if (!vsrc) return -1;
    if (!nv2a_vsh_emit_ff_glsl(&f, vsrc, 96 * 1024)) {
        free(vsrc); regs->shader_fails++; return -1;
    }
    if (sw_given(SW_RECOMP_GL_DUMP_FF)) {
        static int shown;
        if (shown++ < 2)
            recomp_log_text(RL_INFO, GL, "----- fixed-function GLSL (inputs %04X, "
                    "texmat %X) -----\n%s\n",
                    f.inputs_read, f.tex_matrix, vsrc);
    }
    fsrc = (char *)malloc(96 * 1024);
    if (!fsrc) { free(vsrc); return -1; }
    if (!nv2a_psh_emit_glsl(&regs->psh, fsrc, 96 * 1024)) {
        free(fsrc); free(vsrc); regs->shader_fails++; return -1;
    }
    prog = build_program(vsrc, fsrc, "fixed-function transform + combiners");
    free(vsrc);
    free(fsrc);
    if (!prog) { regs->shader_fails++; return -1; }
    sc_state_note(SC_FIXED, &f, sizeof f);
    if (nv2a_gl_pcache[slot].used && nv2a_gl_pcache[slot].prog) gfx->prog_free(nv2a_gl_pcache[slot].prog);
    free(nv2a_gl_pcache[slot].dis);
    memset(&nv2a_gl_pcache[slot], 0, sizeof nv2a_gl_pcache[slot]);
    nv2a_gl_pcache[slot].used = 1;
    nv2a_gl_pcache[slot].hash = hash;
    nv2a_gl_pcache[slot].last_draw = regs->draws;
    nv2a_gl_pcache[slot].prog = prog;
    nv2a_gl_pcache[slot].inputs = f.inputs_read;
    /* A stage whose coordinates any texgen makes: not the vertex's own. */
    { int s, c;
      for (s = 0; s < 4; s++)
          for (c = 0; c < 4; c++)
              if (f.texgen[s][c] != NV2A_TEXGEN_OFF)
                  nv2a_gl_pcache[slot].tex_made |= (uint8_t)(1u << s); }
    nv2a_gl_pcache[slot].dis = (dump_slot() >= 0 || dump_big() > 0)
                       ? strdup("  (fixed-function transform, no microcode)\n")
                       : NULL;
    regs->prog_switches++;
    return slot;
}

int program_for_current(void)
{
    struct Nv2aRegs *regs = nv2a_regs_mut();
    const Nv2aGfx *gfx = nv2a_gl_device();
    uint32_t hash, start;
    Nv2aVshProgram vp;
    char *vsrc, *fsrc;
    uint32_t prog;
    int slot, len;

    /*
     * Programs run from where NV097_SET_TRANSFORM_PROGRAM_START points, not
     * from slot zero.
     *
     * The 136 instruction slots are one shared pool. A title uploads several
     * programs into it and switches between them by moving the start address
     * -- which costs one method, where re-uploading would cost a hundred and
     * thirty. JSRF keeps a dozen in there at once.
     *
     * Decoding from slot zero regardless therefore runs ONE program for the
     * whole game: whichever happens to sit at the bottom of the pool. Draws
     * whose intended program is that one come out right, which is why the
     * logos and the menu text look correct, and every other draw is shaded by
     * a program written for different geometry. The scenery's program reads
     * its texture coordinates from v9 and v10; the program at slot zero reads
     * v2, which those vertices do not have, so every surface sampled one
     * texel and the city rendered as flat panels.
     *
     * The hash has to start there too, or the cache cannot tell two programs
     * apart either.
     */
    /*
     * A fixed-function batch runs no program at all.
     *
     * NV097_SET_TRANSFORM_EXECUTION_MODE selects between the hardware T&L
     * unit and the programmable one, and D3D8 puts every FVF draw through the
     * former. Decoding the pool regardless hands such a batch whatever
     * program was loaded last, which is how the scenery ended up being drawn
     * by the driver's pre-transformed-vertex passthrough.
     */
    if (regs->xf_mode == NV2A_XF_MODE_FIXED) return ff_program_for_current();

    start = regs->prog_start < NV2A_VSH_MAX_INSNS ? regs->prog_start : 0;
    /* Decoding the program and hashing it was most of a draw's own cost here
     * (a hundred instructions, and two kilobytes hashed a byte at a time),
     * for a program that is nearly always the one the last draw used. The
     * pool's write counter and the start address say whether it is; the
     * decode is redone only if this turns out to be a program the cache has
     * never seen. */
    { static uint32_t m_gen, m_start, m_hash; static int m_len, m_ok;
      int decoded = 0;
      if (m_gen != nv2a_gl_vsh_generation() || m_start != start) {
          len = nv2a_vsh_decode(regs->prog + start * 4,
                                (int)(NV2A_VSH_MAX_INSNS - start), &vp);
          m_gen = nv2a_gl_vsh_generation(); m_start = start; m_len = len;
          /* No write to oPos means every vertex lands on the origin. That is
           * not a program the title expects to draw with -- it is the state
           * before one has been uploaded -- and compiling it wastes a slot
           * and a shader. */
          m_ok = len > 0 && (vp.outputs_written & 1u);
          m_hash = m_ok ? nv2a_gl_fnv(regs->prog + start * 4, (size_t)len * 16) : 0;
          decoded = 1;
      }
      if (!m_ok) { regs->skipped_no_prog++; return -1; }
      len = m_len;

      psh_sync_textures();
      /* One key for both halves: a title reuses a vertex program with
       * several combiner setups and vice versa, and caching on either alone
       * hands back a shader that is half right. */
      hash = m_hash * FNV32_PRIME + psh_hash();
      { int hit = pcache_find(hash);
        if (hit >= 0) return hit; }
      if (!decoded)
          len = nv2a_vsh_decode(regs->prog + start * 4,
                                (int)(NV2A_VSH_MAX_INSNS - start), &vp); }
    slot = pcache_alloc(hash);

    vsrc = (char *)malloc(96 * 1024);
    if (!vsrc) return -1;
    if (!nv2a_vsh_emit_glsl(&vp, vsrc, 96 * 1024)) {
        free(vsrc); regs->shader_fails++; return -1;
    }
    if (sw_given(SW_RECOMP_GL_DUMP_RAW)) {
        /* The microcode itself, so a decoder can be checked against it
         * offline instead of through a rebuild each time. */
        static int dumped;
        if (dumped < 8) {
            char nm[64];
            FILE *f;
            snprintf(nm, sizeof nm, "vsh_%08X.bin", hash);
            f = fopen(nm, "wb");
            if (f) { fwrite(regs->prog + start * 4, 1, (size_t)len * 16, f); fclose(f); }
            recomp_log_i(RL_INFO, GL, " wrote %s (%d slots, start=%u load=%u)\n",
                    nm, len, regs->prog_start, regs->prog_load);
            dumped++;
        }
    }
    if (dump_slot() >= 0 || dump_big() > 0) {
        char dis[16384];
        free(nv2a_gl_pcache[slot].dis);
        nv2a_gl_pcache[slot].dis = nv2a_vsh_disasm(&vp, dis, sizeof dis)
                           ? strdup(dis) : NULL;
    }
    if (sw_given(SW_RECOMP_GL_DUMP_VSH) || (dump_slot() >= 0 && slot == dump_slot())) {
        char dis[16384];
        if (nv2a_vsh_disasm(&vp, dis, sizeof dis))
            recomp_log_text(RL_INFO, GL, "----- NV2A program (%d slots, hash %08X) -----\n%s",
                    len, hash, dis);
        recomp_log_text(RL_INFO, GL, "----- GLSL -----\n%s\n", vsrc);
    }

    fsrc = (char *)malloc(96 * 1024);
    if (!fsrc) { free(vsrc); return -1; }
    if (!nv2a_psh_emit_glsl(&regs->psh, fsrc, 96 * 1024)) {
        free(fsrc); free(vsrc); regs->shader_fails++; return -1;
    }
    if (sw_given(SW_RECOMP_GL_SOLID) || sw_given(SW_RECOMP_GL_DRAWID)
        || sw_given(SW_RECOMP_GL_TINT_XF) || sw_given(SW_RECOMP_GL_TINT_GEQUAL)
        || sw_given(SW_RECOMP_GL_TINTCLIP)) {
        free(fsrc); fsrc = NULL;
    }
    /* RECOMP_GL_DUMP_PSH_3D=<n>: the generated combiner shader for the first
     * few programs compiled once the scene is up, with the raw register words
     * beside it. The logo phase compiles dozens of one-stage shaders that all
     * look the same and say nothing about why the streets are dark. */
    { static int psh_shots;
      const char *v = sw_text(SW_RECOMP_GL_DUMP_PSH_3D);
      long at3d = v ? atol(v) : -1;
      if (sw_given(SW_RECOMP_GL_DUMP_PSH)
       || (dump_slot() >= 0 && slot == dump_slot())
       || (at3d >= 0 && (long)regs->draws_3d >= at3d && psh_shots < 4)) {
        int k;
        psh_shots++;
        recomp_log_text(RL_INFO, GL, "----- combiners: %u stage(s), control %08X, "
                        "final %08X/%08X c0 %08X c1 %08X -----\n",
                (unsigned)(regs->psh.control & 0xF), regs->psh.control,
                regs->psh.final_abcd, regs->psh.final_efg, regs->psh.final_c0, regs->psh.final_c1);
        for (k = 0; k < (int)(regs->psh.control & 0xF) && k < NV2A_PSH_STAGES; k++)
            recomp_log_text(RL_INFO, GL, "  stage %d: rgb in %08X out %08X | "
                            "a in %08X out %08X | c0 %08X c1 %08X\n",
                    k, regs->psh.rgb_icw[k], regs->psh.rgb_ocw[k],
                    regs->psh.alpha_icw[k], regs->psh.alpha_ocw[k],
                    regs->psh.c0[k], regs->psh.c1[k]);
        recomp_log_text(RL_INFO, GL, "  tex bound %d%d%d%d, alpha-only %d%d%d%d, "
                        "alpha test %d func %04X ref %.3f\n%s\n",
                regs->psh.tex_bound[0], regs->psh.tex_bound[1], regs->psh.tex_bound[2],
                regs->psh.tex_bound[3], regs->psh.tex_alpha_only[0],
                regs->psh.tex_alpha_only[1], regs->psh.tex_alpha_only[2],
                regs->psh.tex_alpha_only[3], regs->psh.alpha_test, regs->psh.alpha_func,
                regs->psh.alpha_ref, fsrc ? fsrc : "(solid)");
      } }
    prog = build_program(vsrc, fsrc ? fsrc : frag_solid(),
                         "translated vertex program + combiners");
    free(vsrc);
    free(fsrc);
    if (!prog) { regs->shader_fails++; return -1; }
    sc_state_note(SC_PROGRAM, regs->prog + start * 4, (uint32_t)len * 16);

    if (nv2a_gl_pcache[slot].used && nv2a_gl_pcache[slot].prog)
        gfx->prog_free(nv2a_gl_pcache[slot].prog);
    nv2a_gl_pcache[slot].used   = 1;
    nv2a_gl_pcache[slot].hash   = hash;
    nv2a_gl_pcache[slot].last_draw = regs->draws;
    nv2a_gl_pcache[slot].prog   = prog;
    nv2a_gl_pcache[slot].csync  = 0;     /* a new program has no constants yet */
    nv2a_gl_pcache[slot].inputs = vp.inputs_read;
    nv2a_gl_pcache[slot].tex_made = nv2a_vsh_tex_made(&vp);
    /* Which input feeds the address register.
     *
     * The bone index is not always in the same place. One family of this
     * title's programs holds it in v2 with the weight in v1; another holds it
     * in v1 with a normal in v2, and a diagnostic that assumed the first read
     * a unit normal as a bone index and reported a hundred vertices reaching
     * past the end of the constant file when nothing was wrong. So ask the
     * program: find the ARL, see which register it reads, and if that is a
     * temporary, find the instruction that last wrote it and take the input
     * IT read. One level is enough for every program here -- they all spell
     * it "multiply the input by a scale, then ARL". */
    { int q; nv2a_gl_pcache[slot].uses_a0 = 0; nv2a_gl_pcache[slot].a0_input = 0xFF;
      for (q = 0; q < vp.length; q++)
          if (vp.insns[q].rel_addr) { nv2a_gl_pcache[slot].uses_a0 = 1; break; }
      for (q = 0; q < vp.length; q++) {
          const Nv2aVshInsn *in = &vp.insns[q];
          if (in->mac != NV2A_MAC_ARL) continue;
          /* An input register's number is a single field in the
           * instruction, shared by every source that selects the input bank
           * -- src[].index is the register number only for temporaries. The
           * first version of this read src[0].index for an input and got 0
           * every time, which named the position attribute as the bone index
           * and made the position of every vertex look like a wild index. */
          if (in->src[0].type == NV2A_PARAM_V) {
              nv2a_gl_pcache[slot].a0_input = in->input_index;
          } else if (in->src[0].type == NV2A_PARAM_R) {
              int r = in->src[0].index, k, j;
              for (k = (int)q - 1; k >= 0; k--) {
                  if (!vp.insns[k].mac_mask || vp.insns[k].mac_temp != r)
                      continue;
                  for (j = 0; j < 3; j++)
                      if (vp.insns[k].src[j].type == NV2A_PARAM_V) {
                          nv2a_gl_pcache[slot].a0_input = vp.insns[k].input_index;
                          break;
                      }
                  break;
              }
          }
          break;
      } }
    regs->prog_switches++;
    if (nv2a_gl_verbose())
        recomp_log_i(RL_INFO, GL, " compiled vertex program %08X (%d slots, "
                "inputs %04X)\n", hash, len, vp.inputs_read);
    return slot;
}

struct Nv2aProgSlot *program_slots(void) { return nv2a_gl_pcache; }
struct Nv2aLastSet *program_last(void) { return &nv2a_gl_last; }
uint32_t program_dead_count(unsigned stage, unsigned reason) { return g_tex_dead[stage][reason]; }
