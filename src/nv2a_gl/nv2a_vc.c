/* The vertex cache: the title's vertices converted once and kept. Moved from
 * nv2a_gl.c as it was. */

#include "nv2a_gl_units.h"

/* One vertex, from the console's formats into four floats an attribute. */
void vtx_convert(const VtxLive *live, int nlive, uint32_t src_i, float *dst)
{
    int j;
    for (j = 0; j < nlive; j++) {
        const uint8_t *p = live[j].base + (size_t)src_i * live[j].stride;
        float *o = dst + j * 4;
        uint32_t c, sz = live[j].size;
        o[0] = o[1] = o[2] = 0.0f; o[3] = 1.0f;
        switch (live[j].type) {
        case 0:   /* D3DCOLOR: one dword, B,G,R,A in memory order */
            o[0] = p[2] * (1.0f / 255.0f); o[1] = p[1] * (1.0f / 255.0f);
            o[2] = p[0] * (1.0f / 255.0f); o[3] = p[3] * (1.0f / 255.0f);
            break;
        case 1:   /* signed short, normalised */
            for (c = 0; c < sz; c++)
                o[c] = ((const int16_t *)p)[c] * (1.0f / 32767.0f);
            break;
        case 2:   /* float */
            for (c = 0; c < sz; c++) o[c] = ((const float *)p)[c];
            break;
        case 4:   /* unsigned byte, normalised, RGBA order */
            for (c = 0; c < sz; c++) o[c] = p[c] * (1.0f / 255.0f);
            break;
        case 5:   /* signed short, not normalised */
            for (c = 0; c < sz; c++) o[c] = (float)((const int16_t *)p)[c];
            break;
        case 6: { /* packed 11/11/10, signed and normalised */
            uint32_t v = *(const uint32_t *)p;
            o[0] = ((int32_t)(v << 21) >> 21) * (1.0f / 1023.0f);
            o[1] = ((int32_t)(v << 10) >> 21) * (1.0f / 1023.0f);
            o[2] = ((int32_t)(v)       >> 22) * (1.0f / 511.0f);
            break;
        }
        default: break;
        }
    }
}

/* The bytes of one vertex that vtx_convert reads for an attribute. */
static uint32_t vtx_bytes(const VtxLive *l)
{
    switch (l->type) {
    case 0: case 6: return 4;
    case 1: case 5: return 2u * l->size;
    case 2:         return 4u * l->size;
    case 4:         return l->size;
    default:        return 0;
    }
}

/*
 * ── geometry kept between frames ─────────────────────────────────────────
 *
 * Every draw used to convert each vertex it drew from the console's formats
 * into floats -- once per index, so a vertex shared by six triangles was
 * converted six times -- and hand the driver a fresh buffer of them: fifteen
 * megabytes a frame in the attract sequence's busy scenes, converted and
 * copied again sixty times a second, though nearly all of it is the city,
 * which never changes. On the cloud test machine that was nine milliseconds
 * of every frame's sixteen.
 *
 * So a draw that indexes its arrays converts the vertices it names once
 * each -- the range from its lowest index to its highest -- and draws them
 * through an index list; and what it converted is kept, so the next frame's
 * draw of the same thing converts and copies nothing. "The same thing" is
 * the same arrays at the same addresses, laid out the same way, over the same
 * range, with the same index list; and it is still the same if the bytes it
 * was converted from still hash as they did. The hash is the price -- one
 * pass over the source bytes, a fraction of what converting them cost -- and
 * it is what makes this safe: geometry the title rewrites (its dynamic
 * buffers, the particles) no longer matches, is converted again, and its
 * buffer refilled.
 *
 * A draw seen once and never again (a particle burst at an address it will
 * not use twice) is not worth a buffer of its own: a draw is kept the second
 * time it is seen, and until then goes through one shared buffer. Small
 * draws, inline vertices, and the 2D draws the widescreen squeeze measures
 * take the old path, as does every draw while a debugging switch is on:
 * those read the converted vertices back, and a kept draw has none.
 *
 * RECOMP_GL_VCACHE=0 turns it off; RECOMP_GL_VCACHE_MB sets how much it may
 * keep (128 MB), the least recently drawn going first.
 */
#define VC_MAX     8192        /* entries, at most */
#define VC_NHASH   16384       /* buckets: a power of two */
#define VC_NSEEN   8192        /* the second-sighting filter: a power of two */


VcEntry  *nv2a_vc;
static int32_t   g_vc_bucket[VC_NHASH];
static int32_t   g_vc_newest = -1, g_vc_oldest = -1, g_vc_free = -1;
static int       g_vc_n;
static uint64_t  g_vc_seen[VC_NSEEN];
static uint64_t  g_vc_held, g_vc_budget;
static uint32_t  g_vc_stream;         /* the shared buffer */
static uint8_t  *g_vc_buf;            /* converted vertices, then indices */
static size_t    g_vc_buf_cap;
static int       g_vc_on = -1;
struct Nv2aVcStats g_vc_st;

static uint64_t vc_rotl(uint64_t x, int r) { return (x << r) | (x >> (64 - r)); }

/* A 64-bit hash of n bytes, four lanes wide (xxHash64's round): a few GB/s,
 * which is what makes checking the source of every kept draw affordable.
 * From NV2A_HASH_MIN bytes on x86-64, the wider one in nv2a_hash.h. */
uint64_t vc_hash(const void *data, size_t n, uint64_t seed)
{
    const uint64_t P1 = 0x9E3779B185EBCA87ull, P2 = 0xC2B2AE3D27D4EB4Full,
                   P3 = 0x165667B19E3779F9ull;
    const uint8_t *p = (const uint8_t *)data;
    uint64_t a = seed + P1 + P2, b = seed + P2, c = seed, d = seed - P1, h, w;
    size_t len = n;
#if defined(NV2A_HASH_WIDE)
    if (n >= NV2A_HASH_MIN) return nv2a_hash_wide(data, n, seed);
#endif
    while (n >= 32) {
        uint64_t w0, w1, w2, w3;
        memcpy(&w0, p, 8); memcpy(&w1, p + 8, 8);
        memcpy(&w2, p + 16, 8); memcpy(&w3, p + 24, 8);
        a = vc_rotl(a + w0 * P2, 31) * P1;
        b = vc_rotl(b + w1 * P2, 31) * P1;
        c = vc_rotl(c + w2 * P2, 31) * P1;
        d = vc_rotl(d + w3 * P2, 31) * P1;
        p += 32; n -= 32;
    }
    h = vc_rotl(a, 1) + vc_rotl(b, 7) + vc_rotl(c, 12) + vc_rotl(d, 18) + (uint64_t)len;
    while (n >= 8) {
        memcpy(&w, p, 8);
        h ^= vc_rotl(w * P2, 31) * P1;
        h = vc_rotl(h, 27) * P1 + P3;
        p += 8; n -= 8;
    }
    while (n) { h ^= (uint64_t)(*p++) * P3; h = vc_rotl(h, 11) * P1; n--; }
    h ^= h >> 33; h *= P2; h ^= h >> 29; h *= P3; h ^= h >> 32;
    return h;
}

/* One more value into a hash: Boost's hash_combine, with 2^64 over the golden
 * ratio, then times xxHash64's second prime (vc_hash's P2). */
#define VC_MIX_GOLDEN 0x9E3779B97F4A7C15ull
#define VC_MIX_PRIME  0xC2B2AE3D27D4EB4Full
static uint64_t vc_mix(uint64_t h, uint64_t v)
{
    h ^= v + VC_MIX_GOLDEN + (h << 6) + (h >> 2);
    return h * VC_MIX_PRIME;
}

/* The debugging switches that read a draw's converted vertices back. All
 * of them are RECOMP_GL_*; these are the RECOMP_GL_* that are not. */
#if defined(_WIN32)
#  define VC_ENVIRON _environ
#else
extern char **environ;
#  define VC_ENVIRON environ
#endif
static const char *vc_debug_switch(void)
{
    static const char *const fine[] = {
        "SCALE", "READBACK", "CURTAIN", "PRESENTER", "PROFILE", "VCACHE",
        "VCACHE_MB", "VCACHE_VERIFY", "ANISO", "MIPMAP", "DEPTHCLAMP",
        "TEXHASH_FULL", "HEAP_FIRST",
        /* a method count, textures */
        "UNHANDLED", "DXT",
        /* the stencil buffer drawn in place of the batches sent a vertex at a
         * time (imm_draw), which never use the cache */
        "STENCILVIS",
        /* GL errors after every draw (gl_error_check): reads nothing back */
        "ERRORS_PER_DRAW",
        /* the frame dumps: taken at the flip, from the picture */
        "DUMP_FB", "DUMP_AFTER", "DUMP_EVERY", "DUMP_3D", "DUMP_TRIS",
        "DUMP_CHARS", "DUMP_DEPTH",
        /* the timeline probe: a draw's number, slot and vertex count */
        "TIMELINE",
        /* the see-through fix's census, and its see-through pixels drawn in
         * place (nv2a_seethru.h): a draw's state and order */
        "SEETHRU_LOG", "SEETHRU_HOLD",
        /* 2D upscaling's census: a texture's verdict, from its cache entry */
        "UPSCALE_LOG", NULL
    };
    static char name[64];
    char **e;
    for (e = VC_ENVIRON; e && *e; e++) {
        const char *s = *e, *eq;
        size_t n;
        int k, ok = 0;
        if (strncmp(s, "RECOMP_GL_", 10)) continue;
        eq = strchr(s, '=');
        n = eq ? (size_t)(eq - s) : strlen(s);
        for (k = 0; fine[k]; k++)
            if (strlen(fine[k]) == n - 10 && !strncmp(s + 10, fine[k], n - 10)) { ok = 1; break; }
        if (ok) continue;
        snprintf(name, sizeof name, "%.*s", (int)n, s);
        return name;
    }
    return NULL;
}

int vc_on(void)
{
    const char *v, *mb, *why = NULL;
    int i;
    if (g_vc_on >= 0) return g_vc_on;
    v = sw_text(SW_RECOMP_GL_VCACHE);
    mb = sw_text(SW_RECOMP_GL_VCACHE_MB);
    g_vc_on = (v ? atoi(v) != 0 : 1)
           && G->vbuf_new && G->vbuf_free && G->vbuf_fill && G->vbuf_bind && G->draw_indexed;
    if (g_vc_on && !v && (why = vc_debug_switch()) != NULL) g_vc_on = 0;
    g_vc_budget = (uint64_t)(mb && atoi(mb) > 0 ? atoi(mb) : 128) << 20;
    if (g_vc_on) {
        nv2a_vc = (VcEntry *)calloc(VC_MAX, sizeof *nv2a_vc);
        g_vc_stream = nv2a_vc ? G->vbuf_new(1) : 0;
        if (!nv2a_vc || !g_vc_stream) { free(nv2a_vc); nv2a_vc = NULL; g_vc_on = 0; }
    }
    if (g_vc_on) {
        for (i = 0; i < VC_NHASH; i++) g_vc_bucket[i] = -1;
        for (i = 0; i < VC_MAX; i++) nv2a_vc[i].next = i + 1 < VC_MAX ? i + 1 : -1;
        g_vc_free = 0;
    }
    if (g_vc_on)
        recomp_log("  [GL] vertex cache: on, up to %u MB\n",
                (unsigned)(g_vc_budget >> 20));
    else if (why)
        recomp_log("  [GL] vertex cache: off while %s is set (it reads "
                "converted vertices back)\n", why);
    else
        recomp_log("  [GL] vertex cache: off\n");
    return g_vc_on;
}

static int32_t vc_find(uint64_t key)
{
    int32_t e = g_vc_bucket[key & (VC_NHASH - 1)];
    while (e >= 0 && nv2a_vc[e].key != key) e = nv2a_vc[e].next;
    return e;
}

static void vc_unlink(int32_t e)
{
    if (nv2a_vc[e].newer >= 0) nv2a_vc[nv2a_vc[e].newer].older = nv2a_vc[e].older;
    else g_vc_newest = nv2a_vc[e].older;
    if (nv2a_vc[e].older >= 0) nv2a_vc[nv2a_vc[e].older].newer = nv2a_vc[e].newer;
    else g_vc_oldest = nv2a_vc[e].newer;
}

static void vc_link_newest(int32_t e)
{
    nv2a_vc[e].newer = -1;
    nv2a_vc[e].older = g_vc_newest;
    if (g_vc_newest >= 0) nv2a_vc[g_vc_newest].newer = e;
    g_vc_newest = e;
    if (g_vc_oldest < 0) g_vc_oldest = e;
}

static void vc_touch(int32_t e)
{
    if (g_vc_newest != e) { vc_unlink(e); vc_link_newest(e); }
    nv2a_vc[e].last_frame = S.frames;
}

/*
 * RECOMP_GL_VCACHE_VERIFY=1: check every draw the cache serves against the
 * old path -- the vertices converted again from the title's memory, one per
 * index, as they always were -- and say so if any differs. A kept draw's
 * contents are shadowed in memory for it. A test of the cache's idea of
 * "the same draw", not something to play with.
 */
static int vc_verify_on(void)
{
    return sw_int(SW_RECOMP_GL_VCACHE_VERIFY) != 0;
}

static void vc_verify(const VtxLive *live, int nlive, uint32_t stride_floats,
                      uint32_t fan, uint32_t out_n, const uint8_t *data,
                      uint32_t vbytes, int seq, int idx32, const char *what)
{
    static unsigned long checked, bad;
    static const uint32_t q1[6] = { 0, 1, 2, 2, 3, 0 }, q2[6] = { 0, 1, 3, 3, 2, 0 };
    float want[NUM_ATTRS * 4];
    const float *verts = (const float *)data;
    const uint8_t *ib = data + vbytes;
    uint32_t k;
    if (!nlive) return;
    checked++;
    for (k = 0; k < out_n; k++) {
        uint32_t src_i = fan == 1 ? S.idx[(k / 6) * 4 + q1[k % 6]]
                       : fan == 2 ? S.idx[(k / 6) * 2 + q2[k % 6]] : S.idx[k];
        uint32_t at = seq ? k : idx32 ? ((const uint32_t *)ib)[k] : ((const uint16_t *)ib)[k];
        vtx_convert(live, nlive, src_i, want);
        if (memcmp(want, verts + (size_t)at * stride_floats, (size_t)nlive * 16)) {
            if (bad++ < 20)
                recomp_log("[VCVERIFY] %s: draw %u, vertex %u of %u (index %u) "
                        "is not what the title's memory holds now\n",
                        what, S.draws, k, out_n, src_i);
            break;
        }
    }
    if (checked % 50000 == 0)
        recomp_log("[VCVERIFY] %lu draws checked, %lu differed\n", checked, bad);
}

/* GL keeps a deleted buffer's storage until the draws already queued from it
 * are done, so this is safe at any point in a frame. */
static void vc_evict(int32_t e)
{
    int32_t *pp = &g_vc_bucket[nv2a_vc[e].key & (VC_NHASH - 1)];
    while (*pp >= 0 && *pp != e) pp = &nv2a_vc[*pp].next;
    if (*pp == e) *pp = nv2a_vc[e].next;
    vc_unlink(e);
    G->vbuf_free(nv2a_vc[e].vb);
    free(nv2a_vc[e].shadow);
    nv2a_vc[e].shadow = NULL;
    g_vc_held -= nv2a_vc[e].bytes;
    nv2a_vc[e].used = 0;
    nv2a_vc[e].next = g_vc_free;
    g_vc_free = e;
    g_vc_n--;
    g_vc_st.evicted++;
}

static int32_t vc_insert(uint64_t key, uint64_t content, uint32_t bytes)
{
    int32_t e;
    uint32_t vb;
    while (g_vc_oldest >= 0 && (g_vc_n >= VC_MAX || g_vc_held + bytes > g_vc_budget))
        vc_evict(g_vc_oldest);
    if (g_vc_free < 0 || bytes > g_vc_budget) return -1;
    vb = G->vbuf_new(0);
    if (!vb) return -1;
    e = g_vc_free;
    g_vc_free = nv2a_vc[e].next;
    nv2a_vc[e].key = key;
    nv2a_vc[e].content = content;
    nv2a_vc[e].vb = vb;
    nv2a_vc[e].bytes = bytes;
    nv2a_vc[e].used = 1;
    nv2a_vc[e].next = g_vc_bucket[key & (VC_NHASH - 1)];
    g_vc_bucket[key & (VC_NHASH - 1)] = e;
    vc_link_newest(e);
    nv2a_vc[e].last_frame = S.frames;
    g_vc_n++;
    g_vc_held += bytes;
    return e;
}

/* The hash of what a draw's vertices are made from: for each array, the
 * bytes from its lowest vertex to its highest. Attributes interleaved in one
 * array (the same stride, spans that meet) are hashed as one span. */
static uint64_t vc_content(const VtxLive *live, int nlive, uint32_t lo, uint32_t hi)
{
    struct { const uint8_t *from, *to; uint32_t stride; } sp[NUM_ATTRS];
    int ns = 0, j, s;
    uint64_t h = 0x3C6EF372FE94F82Bull;
    for (j = 0; j < nlive; j++) {
        uint32_t sz = vtx_bytes(&live[j]);
        const uint8_t *from, *to;
        if (!sz) continue;
        from = live[j].base + (size_t)lo * live[j].stride;
        to   = live[j].base + (size_t)hi * live[j].stride + sz;
        for (s = 0; s < ns; s++)
            if (sp[s].stride == live[j].stride && from <= sp[s].to && to >= sp[s].from)
                break;
        if (s < ns) {
            if (from < sp[s].from) sp[s].from = from;
            if (to > sp[s].to) sp[s].to = to;
        } else {
            sp[ns].from = from; sp[ns].to = to; sp[ns].stride = live[j].stride;
            ns++;
        }
    }
    for (s = 0; s < ns; s++) {
        h = vc_hash(sp[s].from, (size_t)(sp[s].to - sp[s].from), h);
        g_vc_st.hashed += (unsigned long long)(sp[s].to - sp[s].from);
    }
    return h;
}

/* The index list of a draw over its own range: the batch's indices less its
 * lowest, quads turned into two triangles each as the old path did. */
static void vc_indices(uint32_t fan, uint32_t out_n, uint32_t lo, int idx32, void *dst)
{
    static const uint8_t q1[6] = { 0, 1, 2, 2, 3, 0 }, q2[6] = { 0, 1, 3, 3, 2, 0 };
    const uint32_t *ix = S.idx;
    uint16_t *d16 = (uint16_t *)dst;
    uint32_t *d32 = (uint32_t *)dst;
    uint32_t k, b, j;
    if (!fan) {
        if (idx32) for (k = 0; k < out_n; k++) d32[k] = ix[k] - lo;
        else       for (k = 0; k < out_n; k++) d16[k] = (uint16_t)(ix[k] - lo);
        return;
    }
    for (k = 0, b = 0; k < out_n; k += 6, b += (fan == 1 ? 4u : 2u)) {
        const uint8_t *q = fan == 1 ? q1 : q2;
        for (j = 0; j < 6; j++) {
            uint32_t v = ix[b + q[j]] - lo;
            if (idx32) d32[k + j] = v; else d16[k + j] = (uint16_t)v;
        }
    }
}

/*
 * The kept buffer a draw goes through -- its own, found or made, or the
 * shared one -- or 0 for the old path. *idx32 says what size its indices are
 * and *seq that it has none: its vertices are drawn in order.
 */
uint32_t vc_prepare(const VtxLive *live, int nlive, uint32_t stride_floats,
                           uint32_t n, uint32_t fan, uint32_t out_n,
                           int *idx32, int *seq_out)
{
    const uint32_t *ix = S.idx;
    uint32_t lo = ix[0], hi = ix[0], first = ix[0], k, nuniq, vbytes, ibytes, vb;
    uint64_t key, content;
    int seq = (fan == 0), i32;
    int32_t e;
    size_t need;

    for (k = 1; k < n; k++) {
        uint32_t v = ix[k];
        if (v < lo) lo = v;
        if (v > hi) hi = v;
        seq &= (v == first + k);
    }
    nuniq = hi - lo + 1;
    /* Indices scattered over a far larger range than they draw: converting
     * the range would cost more than converting what is drawn. */
    if (nuniq > 2u * out_n + 64u) return 0;
    i32 = nuniq > 65536u;

    /* What the draw is... */
    key = 0x6A09E667F3BCC909ull;
    key = vc_mix(key, stride_floats | ((uint64_t)fan << 32) | ((uint64_t)nlive << 40));
    for (k = 0; k < (uint32_t)nlive; k++) {
        key = vc_mix(key, (uint64_t)(uintptr_t)live[k].base);
        key = vc_mix(key, live[k].stride | ((uint64_t)live[k].type << 32)
                        | ((uint64_t)live[k].size << 40) | ((uint64_t)live[k].idx << 48));
    }
    key = vc_mix(key, lo | ((uint64_t)nuniq << 32));
    key = vc_mix(key, n);
    if (!seq) {
        key = vc_mix(key, vc_hash(ix, (size_t)n * 4, key));
        g_vc_st.hashed += (unsigned long long)n * 4;
    }
    /* ...and whether what it is made of is still what it was. */
    content = vc_content(live, nlive, lo, hi);

    e = vc_find(key);
    vbytes = nuniq * stride_floats * (uint32_t)sizeof(float);
    ibytes = seq ? 0 : out_n * (i32 ? 4u : 2u);
    if (e >= 0 && nv2a_vc[e].content == content) {
        vc_touch(e);
        g_vc_st.hit++;
        if (nv2a_vc[e].shadow)
            vc_verify(live, nlive, stride_floats, fan, out_n, nv2a_vc[e].shadow,
                      vbytes, seq, i32, "found");
        *idx32 = i32; *seq_out = seq;
        return nv2a_vc[e].vb;
    }

    need = (size_t)vbytes + ibytes;
    if (g_vc_buf_cap < need) {
        free(g_vc_buf);
        g_vc_buf_cap = need + 65536;
        g_vc_buf = (uint8_t *)malloc(g_vc_buf_cap);
        if (!g_vc_buf) { g_vc_buf_cap = 0; return 0; }
    }
    for (k = 0; k < nuniq; k++)
        vtx_convert(live, nlive, lo + k, (float *)g_vc_buf + (size_t)k * stride_floats);
    g_vc_st.converted += nuniq;

    if (e >= 0) {
        /* Rewritten since it was kept: the same buffer, new vertices. */
        vb = nv2a_vc[e].vb;
        nv2a_vc[e].content = content;
        vc_touch(e);
        g_vc_st.changed++;
        { PROF_T0(); G->vbuf_fill(vb, (const float *)g_vc_buf, vbytes, NULL, 0); PROF_ADD(vbo); }
        g_vc_st.uploaded += vbytes;
        nv2a_prof.vbo_bytes += vbytes;
        if (nv2a_vc[e].shadow) {
            memcpy(nv2a_vc[e].shadow, g_vc_buf, vbytes);
            vc_verify(live, nlive, stride_floats, fan, out_n, nv2a_vc[e].shadow,
                      vbytes, seq, i32, "rewritten");
        }
        *idx32 = i32; *seq_out = seq;
        return vb;
    }
    if (!seq) vc_indices(fan, out_n, lo, i32, g_vc_buf + vbytes);
    if (vc_verify_on())
        vc_verify(live, nlive, stride_floats, fan, out_n, g_vc_buf, vbytes, seq, i32, "new");
    { uint32_t slot = (uint32_t)(key >> 20) & (VC_NSEEN - 1);
      if (g_vc_seen[slot] == key
          && (e = vc_insert(key, content, vbytes + ibytes)) >= 0) {
          vb = nv2a_vc[e].vb;
          g_vc_st.kept++;
          if (vc_verify_on() && (nv2a_vc[e].shadow = (uint8_t *)malloc(need)) != NULL)
              memcpy(nv2a_vc[e].shadow, g_vc_buf, need);
      } else {
          g_vc_seen[slot] = key;
          vb = g_vc_stream;
          g_vc_st.stream++;
      } }
    { PROF_T0();
      G->vbuf_fill(vb, (const float *)g_vc_buf, vbytes,
                   seq ? NULL : g_vc_buf + vbytes, ibytes);
      PROF_ADD(vbo); }
    g_vc_st.uploaded += (unsigned long long)vbytes + ibytes;
    nv2a_prof.vbo_bytes += (unsigned long)vbytes + ibytes;
    *idx32 = i32; *seq_out = seq;
    return vb;
}

void vc_report(const char *when)
{
    if (!nv2a_vc) return;
    recomp_log("  [GL] vertex cache%s: %d kept (%llu KB); draws %lu found, "
            "%lu found rewritten, %lu newly kept, %lu one-off, %lu the old way; "
            "%lu let go; %llu K vertices converted, %llu KB hashed, %llu KB sent\n",
            when, g_vc_n, (unsigned long long)(g_vc_held >> 10),
            g_vc_st.hit, g_vc_st.changed, g_vc_st.kept, g_vc_st.stream,
            g_vc_st.old_path, g_vc_st.evicted,
            g_vc_st.converted / 1000, g_vc_st.hashed >> 10, g_vc_st.uploaded >> 10);
}
