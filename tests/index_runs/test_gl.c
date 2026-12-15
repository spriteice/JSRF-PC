/* Run with: python tests/index_runs/run.py
 *
 * src/nv2a_gl/nv2a_gl.c whole, linked with the units beside it (run.py),
 * with no surface, so the renderer never starts and every draw returns at
 * once. A run of index words through nv2a_gl_indices must leave the
 * renderer's state as the same words one at a time through nv2a_gl_method
 * leave it, from whatever state the run starts in: every byte of s_regs but its
 * two batch buffers, and of those, the part in use (idx up to idx_count,
 * inline_buf up to inline_count), as nothing reads past it. So it is the
 * same at any batch limits: run.py builds it at the renderer's own and at
 * the 16384 they were before upstream's 9d21bd8.
 * - ARRAY_ELEMENT16 and 32, inside Begin/End and outside it;
 * - runs of 1 to 2047 words, with the list empty, part full, at an odd
 *   count, and full, so the words past its end are dropped alike (filled
 *   word by word to the limit, past 16384 at the renderer's own);
 * - after a constant or a vertex array moved, where the run's first word
 *   draws what the list holds first (split_batch_if_state_moved);
 * - with the renderer off, or failed;
 * - with the profile on, where the run must be counted word by word too.
 * Then the renderer's time per index word both ways, shown, not checked.
 */
#include "nv2a_gl.c"

#define RUN_MAX     2047        /* a method header's count: 11 bits */
#define ROUNDS      40000
#define TIMED_DRAWS 20000
#define TIMED_WORDS 120         /* about 99th Street's index words a draw */
#define PRIM_LIST   8           /* a primitive split_batch_if_state_moved splits */

/* s_regs kept as the test compares it: every byte but the batch buffers, and the
 * buffers up to their counts. */
#define IDX_AT  offsetof(__typeof__(s_regs), idx)
#define IDX_END (IDX_AT + sizeof s_regs.idx)
#define INL_AT  offsetof(__typeof__(s_regs), inline_buf)
#define INL_END (INL_AT + sizeof s_regs.inline_buf)
_Static_assert(IDX_END <= INL_AT, "s_regs: idx before inline_buf, apart");

typedef struct {
    uint8_t rest[sizeof s_regs - sizeof s_regs.idx - sizeof s_regs.inline_buf];
    uint32_t idx_count, inline_count;
    uint32_t idx[MAX_INDICES], inline_buf[MAX_INLINE];
} Kept;

static Kept s_before, s_one_by_one;
static uint32_t s_words[RUN_MAX];
static unsigned long s_runs, s_fails, s_split_runs, s_full_runs;
static uint32_t s_seed = 12345u;

static uint32_t rnd(void)
{
    s_seed = s_seed * 1103515245u + 12345u;
    return s_seed >> 8;
}

static void keep(Kept *k)
{
    const uint8_t *s = (const uint8_t *)&s_regs;
    memcpy(k->rest, s, IDX_AT);
    memcpy(k->rest + IDX_AT, s + IDX_END, INL_AT - IDX_END);
    memcpy(k->rest + IDX_AT + (INL_AT - IDX_END), s + INL_END, sizeof s_regs - INL_END);
    k->idx_count = s_regs.idx_count;
    k->inline_count = s_regs.inline_count;
    memcpy(k->idx, s_regs.idx, k->idx_count * sizeof s_regs.idx[0]);
    memcpy(k->inline_buf, s_regs.inline_buf, k->inline_count * sizeof s_regs.inline_buf[0]);
}

/* s_regs as kept in k. Past the kept counts, the buffers hold what was written
 * since; up to `after`'s counts, that is spoilt, so that a word the next run
 * leaves out can't be found there by chance. */
static void put_back(const Kept *k, const Kept *after)
{
    uint8_t *s = (uint8_t *)&s_regs;
    uint32_t i;
    memcpy(s, k->rest, IDX_AT);
    memcpy(s + IDX_END, k->rest + IDX_AT, INL_AT - IDX_END);
    memcpy(s + INL_END, k->rest + IDX_AT + (INL_AT - IDX_END), sizeof s_regs - INL_END);
    memcpy(s_regs.idx, k->idx, k->idx_count * sizeof s_regs.idx[0]);
    memcpy(s_regs.inline_buf, k->inline_buf, k->inline_count * sizeof s_regs.inline_buf[0]);
    for (i = k->idx_count; i < after->idx_count; i++) s_regs.idx[i] = ~after->idx[i];
    for (i = k->inline_count; i < after->inline_count; i++) s_regs.inline_buf[i] = ~after->inline_buf[i];
}

/* Is s_regs as kept in k? */
static int same(const Kept *k)
{
    const uint8_t *s = (const uint8_t *)&s_regs;
    return !memcmp(k->rest, s, IDX_AT)
        && !memcmp(k->rest + IDX_AT, s + IDX_END, INL_AT - IDX_END)
        && !memcmp(k->rest + IDX_AT + (INL_AT - IDX_END), s + INL_END, sizeof s_regs - INL_END)
        && !memcmp(k->idx, s_regs.idx, k->idx_count * sizeof s_regs.idx[0])
        && !memcmp(k->inline_buf, s_regs.inline_buf, k->inline_count * sizeof s_regs.inline_buf[0]);
}

/* The run both ways from the same state: what the words one at a time
 * leave, then the run whole from the state before, and the two compared. */
static void run(uint32_t method, uint32_t n, const char *what)
{
    unsigned long words = nv2a_profile()->pbk_words[PBK_INDEX], counted;
    unsigned splits = s_regs.midbatch_splits;
    uint32_t i, had = s_regs.idx_count, after;
    int failed = g_failed, failed_after;

    keep(&s_before);
    for (i = 0; i < n; i++)
        nv2a_gl_method(method, s_words[i]);
    keep(&s_one_by_one);
    after = s_regs.idx_count;
    failed_after = g_failed;
    counted = nv2a_profile()->pbk_words[PBK_INDEX] - words;
    if (s_regs.midbatch_splits != splits) s_split_runs++;
    if (s_regs.idx_count + (method == NV097_ARRAY_ELEMENT16 ? 2 : 1) > MAX_INDICES) s_full_runs++;

    put_back(&s_before, &s_one_by_one);
    g_failed = failed;
    nv2a_profile()->pbk_words[PBK_INDEX] = words;
    nv2a_gl_indices(method, s_words, n);
    s_runs++;
    if (!same(&s_one_by_one) || g_failed != failed_after
        || nv2a_profile()->pbk_words[PBK_INDEX] - words != counted) {
        if (s_fails++ < 10)
            printf("FAIL %s: %04X x%u from %u indices: one at a time %u, whole %u%s%s\n",
                   what, method, n, had, after, s_regs.idx_count, g_failed != failed_after ? ", failed differs" : "",
                   nv2a_profile()->pbk_words[PBK_INDEX] - words != counted ? ", counted differs" : "");
    }
}

static void fill(uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++) s_words[i] = rnd() ^ (rnd() << 16);
}

static double now_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + t.tv_nsec * 1e-9;
}

int main(void)
{
    unsigned long r;
    uint32_t i;
    double t0, one_by_one, whole;

    switches_put(SW_RECOMP_GL, "1");   /* the renderer on, as RECOMP_GL=1 */
    prof_enable(0);

    /* Off, and failed: nothing either way. */
    fill(100);
    switches_put(SW_RECOMP_GL, "0");
    run(NV097_ARRAY_ELEMENT16, 100, "renderer off");
    switches_put(SW_RECOMP_GL, "1");
    g_failed = 1;
    run(NV097_ARRAY_ELEMENT32, 100, "renderer failed");
    g_failed = 0;

    /* Full: an odd count, then 16-bit runs to the end and two past it, then
     * 32-bit ones. */
    nv2a_gl_method(NV097_SET_BEGIN_END, PRIM_LIST);
    fill(1);
    run(NV097_ARRAY_ELEMENT32, 1, "one 32-bit index");
    while (s_regs.idx_count + 2 <= MAX_INDICES) {
        fill(RUN_MAX);
        run(NV097_ARRAY_ELEMENT16, RUN_MAX, "16-bit, filling");
    }
    for (i = 0; i < 2; i++) { fill(RUN_MAX); run(NV097_ARRAY_ELEMENT16, RUN_MAX, "16-bit, past the end"); }
    fill(RUN_MAX);
    run(NV097_ARRAY_ELEMENT32, RUN_MAX, "32-bit, full");
    nv2a_gl_method(NV097_SET_BEGIN_END, 0);

    /* Three short of full, then a run that has room for one word. */
    for (i = 0; i < 2; i++) {
        uint32_t m = i ? NV097_ARRAY_ELEMENT32 : NV097_ARRAY_ELEMENT16;
        nv2a_gl_method(NV097_SET_BEGIN_END, PRIM_LIST);
        while (s_regs.idx_count < MAX_INDICES - 3) {
            uint32_t n = MAX_INDICES - 3 - s_regs.idx_count;
            fill(n > RUN_MAX ? RUN_MAX : n);
            nv2a_gl_indices(NV097_ARRAY_ELEMENT32, s_words, n > RUN_MAX ? RUN_MAX : n);
        }
        fill(5);
        run(m, 5, "three short of full");
        nv2a_gl_method(NV097_SET_BEGIN_END, 0);
    }

    /* A constant, then a vertex array, moved inside Begin/End. */
    nv2a_gl_method(NV097_SET_BEGIN_END, PRIM_LIST);
    fill(10);
    run(NV097_ARRAY_ELEMENT16, 10, "before a constant moves");
    nv2a_gl_method(NV097_SET_TRANSFORM_CONSTANT_LOAD, 96);
    nv2a_gl_method(NV097_SET_TRANSFORM_CONSTANT, 0x3F800000u);
    run(NV097_ARRAY_ELEMENT16, 10, "after a constant moved");
    nv2a_gl_method(NV097_SET_VERTEX_DATA_ARRAY_OFFSET, 0x00123400u);
    run(NV097_ARRAY_ELEMENT32, 10, "after an array moved");
    nv2a_gl_method(NV097_SET_BEGIN_END, 0);

    /* At random: any primitive or none, any run, things moving between,
     * and the profile on now and then. */
    for (r = 0; r < ROUNDS; r++) {
        uint32_t what = rnd() % 16, n;
        prof_enable((r / 1000) % 4 == 3);
        switch (what) {
        case 0: nv2a_gl_method(NV097_SET_BEGIN_END, 1 + rnd() % 10); break;
        case 1: nv2a_gl_method(NV097_SET_BEGIN_END, 0); break;
        case 2:
            nv2a_gl_method(NV097_SET_TRANSFORM_CONSTANT_LOAD, rnd() % 192);
            nv2a_gl_method(NV097_SET_TRANSFORM_CONSTANT, rnd());
            break;
        case 3: nv2a_gl_method(NV097_SET_VERTEX_DATA_ARRAY_OFFSET + 4 * (rnd() % 16), rnd()); break;
        default:
            n = 1 + rnd() % (what == 4 ? RUN_MAX : what < 10 ? 4 : 300);
            fill(n);
            run(rnd() & 1 ? NV097_ARRAY_ELEMENT16 : NV097_ARRAY_ELEMENT32, n, "at random");
        }
    }
    prof_enable(0);
    printf("at the limits of %u indices and %u inline words: %lu runs the same both ways, "
           "%lu of them after something moved, %lu past a full list\n", MAX_INDICES, MAX_INLINE,
           s_runs - s_fails, s_split_runs, s_full_runs);
    if (s_fails) { printf("index_runs renderer: %lu run(s) FAIL\n", s_fails); return 1; }
    if (!s_split_runs || !s_full_runs) { printf("FAIL: a case was never reached\n"); return 1; }

    /* The time per index word: draws of TIMED_WORDS 16-bit words. */
    fill(TIMED_WORDS);
    t0 = now_s();
    for (r = 0; r < TIMED_DRAWS; r++) {
        nv2a_gl_method(NV097_SET_BEGIN_END, PRIM_LIST);
        for (i = 0; i < TIMED_WORDS; i++) nv2a_gl_method(NV097_ARRAY_ELEMENT16, s_words[i]);
        nv2a_gl_method(NV097_SET_BEGIN_END, 0);
    }
    one_by_one = now_s() - t0;
    t0 = now_s();
    for (r = 0; r < TIMED_DRAWS; r++) {
        nv2a_gl_method(NV097_SET_BEGIN_END, PRIM_LIST);
        nv2a_gl_indices(NV097_ARRAY_ELEMENT16, s_words, TIMED_WORDS);
        nv2a_gl_method(NV097_SET_BEGIN_END, 0);
    }
    whole = now_s() - t0;
    printf("the renderer's time per index word, in draws of %d: %.1f ns one at a time, "
           "%.1f ns in a run\n", TIMED_WORDS, one_by_one * 1e9 / (TIMED_DRAWS * TIMED_WORDS),
           whole * 1e9 / (TIMED_DRAWS * TIMED_WORDS));
    printf("index_runs renderer: all cases pass\n");
    return 0;
}
