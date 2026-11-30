/* Run with: python tests/vc_hash/run.py
 *
 * vc_hash hands 256 bytes and more to nv2a_hash_wide (nv2a_hash.h), which
 * hashes 64 bytes a step in eight lanes with SSE2, or AVX2 where the
 * processor has it. Both ways must give what the same steps give one lane at
 * a time in plain C, at every length from 64 bytes to over 4 KB, at any
 * alignment and with any seed; vc_hash must give its own loop's hash under
 * 256 bytes, as it did before the wider hash (k_vc_loop, below), and the
 * wider one from there; a changed bit, 64 bytes moved within
 * a kilobyte and two words swapped within a step must each change the hash;
 * and nothing may be read past either end of the bytes it is given. It says
 * how fast each way is too, which is not checked.
 */
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

static int fails;

static void check(int ok, const char *what)
{
    if (!ok) fails++;
    printf("  %s: %s\n", ok ? "ok" : "FAIL", what);
}

/* The data: the same every run. */
static uint64_t g_rng = 0x2545F4914F6CDD1Dull;
static uint64_t rnd(void)
{
    g_rng ^= g_rng << 13; g_rng ^= g_rng >> 7; g_rng ^= g_rng << 17;
    return g_rng;
}
static void fill(uint8_t *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) p[i] = (uint8_t)(rnd() >> 24);
}

/* vc_hash under 256 bytes: its own loop's hash, the same as before the wider
 * hash. Each length from 0 to 255 bytes of loop_bytes, from its fourth byte
 * on, at its own seed (loop_seed), as vc_hash's loop alone gave them (the
 * function without its hand-over to the wider hash) at 6737aa4. */
static uint64_t loop_seed(size_t n) { return 0x9E3779B97F4A7C15ull * (uint64_t)(n + 1); }
static void loop_bytes(uint8_t *p, size_t n)
{
    uint64_t x = 0x0123456789ABCDEFull;
    size_t i;
    for (i = 0; i < n; i++) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; p[i] = (uint8_t)(x >> 24); }
}
static const uint64_t k_vc_loop[NV2A_HASH_MIN] = {
    0x7127E7FB58A67C72ull, 0x2AF59EB5462E68BCull, 0x00AEDBDD3F6F05DBull,
    0xF9F0F4C560D2BD9Bull, 0xB2550E6B057C8BD7ull, 0xA5CC2BB94BBCC6BAull,
    0xF36402B1E44F1E0Dull, 0x96047E23935D9E80ull, 0xE8F7191D6745C1EDull,
    0x7EBFBD039E30BBAAull, 0x929A366FD6EB77DDull, 0x19B2303767427121ull,
    0xAED23F314EF8B845ull, 0xEE53A78F578EAFB3ull, 0x6A265A3971D3CF15ull,
    0xCE213B1DA369C303ull, 0x76B53A6BE2E136C1ull, 0xA61172A663CDED29ull,
    0xD851907F7A750E56ull, 0x2FFFD0CCAAB7DA29ull, 0x13DCF3532E67BC51ull,
    0xBD8B2AB79BBF4B6Bull, 0x7AC7381BC432B17Full, 0x153474BE121C6D69ull,
    0xC3D5EB5F5246BE19ull, 0x585963842C70D067ull, 0x6569D9D5BE949842ull,
    0xBD0256CD0E651753ull, 0xC55B5B1EE0A40399ull, 0x27B3A33BAE75FD5Eull,
    0xFEBC3F5D966656B5ull, 0x44C49929F5FD6685ull, 0x1F84E6957C515076ull,
    0xD794D2A364AB54E4ull, 0xDF681539440E6CDFull, 0x6D9D9A79266C1C7Cull,
    0x44F9A85C6D433360ull, 0xD3F246148B52175Aull, 0x1C3CC894F30FCF20ull,
    0x03B16494D3EC3895ull, 0xB1C877DED0EEF888ull, 0x6D86DAD10A58D8E9ull,
    0x90A089ECAE59D39Aull, 0xD0840E6B025B4AD0ull, 0xFF021C7A4A6D289Eull,
    0x00F3F2395E3A42EAull, 0x3864C8D5C6040A76ull, 0xD976ACB8A1372287ull,
    0xDAABFCB8472E084Bull, 0x28369D1D4658F088ull, 0x26C3CE9CA4B64229ull,
    0x35F60F3843C5875Eull, 0x07DFFDDD08F3F4EBull, 0xD6EA9C708F8D90AAull,
    0xAC1A4A72F7147922ull, 0xC517AA3A229B0410ull, 0x2CD53439EA1D58D7ull,
    0x93A70CF30F88F9D1ull, 0x1DD55B10F224C917ull, 0xD257A1B19727E7EEull,
    0xD6E3F69F2100C336ull, 0xCD1335D79F16170Dull, 0x2EAE5AF0F9387438ull,
    0x0C65D759D64C0FBFull, 0xEC4D016F01949C01ull, 0x3B60E01C933EB174ull,
    0xAAFCCFE1E7634FFAull, 0x4B84A630998ECD10ull, 0x7E71B2B9B321794Aull,
    0x6D5A7ADDEA8BCCBCull, 0x63D1D181FB02CE5Eull, 0x92D7AF5BEAAB35BAull,
    0x44208C0D50E1C41Full, 0x99B65DDB61402946ull, 0xB4726FEC00D495B2ull,
    0x7F1D220EEEE3023Aull, 0xB5D93DA6C38C21DBull, 0xB18CF9E00736AD9Aull,
    0x5804B1E57FB3063Full, 0x02C5B2471033FE91ull, 0xF69CE2F5751EBBF0ull,
    0x84007B00DB273648ull, 0xA69ED3AF0DB5D70Full, 0x25874CFE596FC06Full,
    0x2B0B1788854F1B8Full, 0x1804DC4D78FC10D6ull, 0x64CEBA572F614E1Cull,
    0xB3375422657C8EB3ull, 0xEE82CBE61BE2A8FBull, 0xB2BC0FF6D7B77C78ull,
    0x2618DD6A5D9E759Cull, 0x0A46C28B2BC01FB8ull, 0x79090A81838A0B9Full,
    0xD67C96813B5E13A0ull, 0x92407E9C31154EF6ull, 0xE873BF2326A9820Aull,
    0x054BB243BAC2EB97ull, 0x7094D2A38966A5A8ull, 0x81B864B3B823939Aull,
    0x39FB536E6760F34Eull, 0xDA674BED7F031D84ull, 0x9C0730AA56683B98ull,
    0xAB3E953781BBA183ull, 0x6FEDAA40F1C32415ull, 0x1709E94769B7AFCBull,
    0xD7570E6EDF7BAD52ull, 0xEA196D7C2298652Bull, 0x0DBD008BFC6533F1ull,
    0xB390B219A26EF424ull, 0x3E0EF21B44587F02ull, 0xD1BD1669DE96AEE0ull,
    0x66833D63FD258149ull, 0x0DE18A1E802A64ABull, 0x81778B889ADF0B9Aull,
    0x5119E313160DAD5Full, 0xE253EAB3DB7775E2ull, 0x586E81497F1352A7ull,
    0x7AEF79478E8EBC0Dull, 0x2DBB6A5643D7BB44ull, 0xC006B2E0E034FED8ull,
    0x24990750A5361091ull, 0x02ABB0B841324711ull, 0x2AD3D1DE69CB1269ull,
    0xE901BE5E71E5B130ull, 0x9DC0FE2EC5EDCFBFull, 0xBF6C272CC4216DF5ull,
    0x5E0DAD31259600BBull, 0xDFFFF9828A454CA3ull, 0x3F2ABF2EE7A5A636ull,
    0x0CFA33065117CDAAull, 0xF18314C87D912520ull, 0xDCDD71E45D5FD2A9ull,
    0x2DBCEFE13E7FB628ull, 0xE933A96FEEFEB1CEull, 0xB727C76423963889ull,
    0xEA0598F14CEE5AFAull, 0x9286503CBBB162BFull, 0xE3A9D341756CFD9Eull,
    0x05BF61CE28096D5Cull, 0x202D32E57CD00402ull, 0x83F22DF4F889AC42ull,
    0x52C82D6513F951E9ull, 0xFA96305579C6AC5Eull, 0x5FCE5F6FE718C9FEull,
    0x5937CCD7D3A4E5F6ull, 0xC176091AE1F0D20Cull, 0xB56B275E29A14A6Eull,
    0x4B4C6468E2E52EEAull, 0x843F1270D0D5F9BEull, 0x3B38C7624D3DCD63ull,
    0x23745304BD112191ull, 0x852669D8343B26B1ull, 0x3F25A454A259487Full,
    0xBA4EFC08C083E6E7ull, 0x1F525F84E965409Bull, 0xD18E106C9D176055ull,
    0xF45414DA8692D893ull, 0x17001DC99502CCACull, 0xCE21D7042F768C3Eull,
    0xCB9C8D4D611DB557ull, 0xCDA8EC72EAB44CF6ull, 0x585BB49436855381ull,
    0x33B2B92E2E720290ull, 0xAFDDE8ACCD41B285ull, 0xD1D62322191F654Dull,
    0xD77E56685ABFB01Eull, 0x63001073A3CC35EEull, 0x27913EA30455B403ull,
    0xA8E934F4D35DDB29ull, 0x292FB5DAB3D567A4ull, 0xCCED1B831815DB04ull,
    0x45FA092985609784ull, 0xDDD3D4C3BF2E60B8ull, 0x3853EF753DF9B0FFull,
    0x2402DC7B6F3BDF29ull, 0x82BD6A8800129AB8ull, 0xBFCD882ED35D1336ull,
    0xBE373EDA3EB0CF2Cull, 0x3B6947EEF0773811ull, 0xC8DC554DCA6F926Cull,
    0x7A221C032AFE84AAull, 0xA18BBCD81D190186ull, 0x2E988EA43703F518ull,
    0xBDFCFEA74D5BDA32ull, 0x4D86DA75D45A914Aull, 0xBC11785382495CCEull,
    0x7D121EB0F04DDC1Bull, 0xCFA44468A423587Full, 0x925967FDAEA95C3Cull,
    0x77CD6B1BBBE08841ull, 0x64C320B100A90852ull, 0x21754AA44BF2253Eull,
    0x9F5BAAF3F5A9A175ull, 0xF7632665CA572767ull, 0xF15AF1444107FF0Aull,
    0xF3DA2727BC72C2F1ull, 0x11F3ED60E066D96Bull, 0x870421B01A851422ull,
    0x1BF64F1F975D4194ull, 0xEE5E318AC28A54D0ull, 0x8334A885D0E12677ull,
    0x1D34424EFC6B257Cull, 0xC3849F2F9E228215ull, 0x102D4A2529E08923ull,
    0x574BBC7C3DE22776ull, 0x1FBA752508020151ull, 0x9FF39F36AC403770ull,
    0x0667885C812AE225ull, 0xF266B8ECB81B3512ull, 0x3D9E607731C0304Cull,
    0xC5B677B7163678E8ull, 0xCDB84F0029FCF4CFull, 0xF1E5ED2BE0DF640Bull,
    0xDEE98E4439EEE6A8ull, 0xEBC17A9DEBC1B675ull, 0x1D3BBEA50F20EC89ull,
    0xD6A29A7D537A7DDFull, 0xADF73D225BDF8584ull, 0xA1094229D517E4E5ull,
    0xEE56E1291C096780ull, 0x986AE5BB5694E24Dull, 0x0C2E193A4844B77Cull,
    0xC3D559F4434B90BBull, 0x750E83DFD6E9D808ull, 0xD111983092899303ull,
    0x77CEFAE150B6CC2Eull, 0xBA6F30F52C9C4408ull, 0xCD7CB43D505EC778ull,
    0x163354785F021ED9ull, 0xE45E8C0513D9120Dull, 0xBC9330A0F7E7EC59ull,
    0xF76D60665643080Bull, 0x5956BEB9773A9E19ull, 0x6EE50BA153D65C55ull,
    0x193A69EBF3F0D68Cull, 0xF0ACD10F689255A5ull, 0x7CB8F7EE565A5F49ull,
    0x82CBB54CDE63EFE6ull, 0x88371B13A915F3AEull, 0x40520E2270BD9989ull,
    0x6A9CB3FC9882CE3Bull, 0xB6056B816881435Cull, 0xDF23AAFCD358A1D5ull,
    0xF1611AEB4DBB1B51ull, 0xBA22899AD4559F06ull, 0x04DC74D942C1540Bull,
    0x5810DF125AF830F7ull, 0x4D1D4976BE40682Full, 0xFE9045536E6AE75Dull,
    0xD70935B02A8E7FFEull, 0x1FDF44129312F169ull, 0x4E12E3A95EF6FF31ull,
    0x9027F17C2C7A932Cull, 0xE361451B260BCCFCull, 0x341C48288DF08C60ull,
    0x276075C9A14661FFull
};

/* The steps one lane at a time. */
static uint64_t le64(const uint8_t *p)
{
    uint64_t v = 0;
    int i;
    for (i = 7; i >= 0; i--) v = (v << 8) | p[i];
    return v;
}
static void ref_step(uint64_t acc[8], const uint8_t *p, const uint64_t *k)
{
    int j;
    for (j = 0; j < 8; j++) {
        uint64_t d = le64(p + 8 * j), dk = d ^ k[j];
        acc[j] += (dk & 0xFFFFFFFFull) * (dk >> 32);
        acc[j ^ 1] += d;
    }
}
static void ref_scramble(uint64_t acc[8], const uint64_t *k)
{
    int j;
    for (j = 0; j < 8; j++)
        acc[j] = (acc[j] ^ (acc[j] >> 47) ^ k[j]) * 0x9E3779B1ull;
}
/* The 128-bit product from 32-bit halves, its halves xored. */
static uint64_t ref_fold(uint64_t a, uint64_t b)
{
    const uint64_t m = 0xFFFFFFFFull;
    uint64_t ll = (a & m) * (b & m), lh = (a & m) * (b >> 32);
    uint64_t hl = (a >> 32) * (b & m), hh = (a >> 32) * (b >> 32);
    uint64_t mid = (ll >> 32) + (lh & m) + (hl & m);
    uint64_t lo = (ll & m) | (mid << 32), hi = hh + (lh >> 32) + (hl >> 32) + (mid >> 32);
    return lo ^ hi;
}
static uint64_t ref_hash(const uint8_t *data, size_t n, uint64_t seed)
{
    const uint64_t *k = nv2a_hash_key;
    const uint8_t *p = data;
    size_t blocks = (n - 1) / 1024, steps = (n - 1) % 1024 / 64, b, s;
    uint64_t acc[8], h;
    int j;
    for (j = 0; j < 8; j++) acc[j] = seed;
    for (b = 0; b < blocks; b++, p += 1024) {
        for (s = 0; s < 16; s++) ref_step(acc, p + 64 * s, k + s);
        ref_scramble(acc, k + 23);
    }
    for (s = 0; s < steps; s++) ref_step(acc, p + 64 * s, k + s);
    ref_step(acc, data + n - 64, k + 31);
    h = (uint64_t)n * 0x9E3779B185EBCA87ull;
    for (j = 0; j < 8; j += 2) h += ref_fold(acc[j] ^ k[39 + j], acc[j + 1] ^ k[39 + j + 1]);
    h ^= h >> 33; h *= 0xC2B2AE3D27D4EB4Full; h ^= h >> 29; h *= 0x165667B19E3779F9ull; h ^= h >> 32;
    return h;
}

static int have_avx2(void)
{
    /* Asked once, as the engine asks (nv2a_hash.h): CPUID is slow, and much
     * slower in a virtual machine, where each one traps to the host. */
    static int avx2 = -1;
    if (avx2 < 0) avx2 = nv2a_hash_cpu_avx2();
    return avx2;
}

static double now_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}
/* GB/s hashing n bytes at a time through 32 KB, the best of five. */
static double speed(uint64_t (*f)(const void *, size_t, uint64_t), const uint8_t *buf, size_t n)
{
    size_t span = n < 32768 ? 32768 : n, reps = (64u << 20) / n, off, i;
    double best = 0.0, t0, r;
    uint64_t h = 0;
    int t;
    for (t = 0; t < 5; t++) {
        t0 = now_s();
        for (i = 0, off = 0; i < reps; i++) {
            h = f(buf + off, n, h);
            off += n;
            if (off + n > span) off = 0;
        }
        r = (double)(reps * n) / (now_s() - t0) / 1e9;
        if (r > best) best = r;
    }
    if (h == 1) puts("");
    return best;
}
static uint64_t avx2_or_sse2(const void *d, size_t n, uint64_t s)
{
    return have_avx2() ? nv2a_hash_avx2(d, n, s) : nv2a_hash_sse2(d, n, s);
}

int main(void)
{
    enum { BIG = (1 << 20) + 64 };
    uint8_t *buf = malloc(BIG + 64), *copy = malloc(BIG + 64);
    int avx2 = have_avx2(), ok, i;
    size_t n, a, j;

    if (!buf || !copy) return 2;
    fill(buf, BIG + 64);
    printf("vc_hash: the wider hash %s\n", avx2 ? "with SSE2 and AVX2 (this processor has both)"
                                                : "with SSE2 (this processor has no AVX2: that way is not checked)");

    printf("the key words\n");
    {
        uint64_t x = 0, z;
        ok = 1;
        for (i = 0; i < NV2A_HASH_KEYS; i++) {
            x += 0x9E3779B97F4A7C15ull;
            z = x;
            z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
            z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
            ok &= nv2a_hash_key[i] == (z ^ (z >> 31));
        }
        check(ok, "splitmix64's first 47 from 0");
    }

    printf("the same as one lane at a time\n");
    {
        int sse = 1, wide = 1, avx = 1;
        for (n = 64; n <= 4200; n++)
            for (a = 0; a < 3; a++) {
                const uint8_t *p = buf + (a == 0 ? 0 : a == 1 ? 1 : 7) + (n * 13) % 4096;
                uint64_t seed = rnd(), want = ref_hash(p, n, seed);
                sse &= nv2a_hash_sse2(p, n, seed) == want;
                if (avx2) avx &= nv2a_hash_avx2(p, n, seed) == want;
                if (n >= NV2A_HASH_MIN) wide &= nv2a_hash_wide(p, n, seed) == want;
            }
        {
            static const size_t big[] = { 16384, 16385, 65536 + 9, 1 << 20, (1 << 20) + 63 };
            for (j = 0; j < sizeof big / sizeof *big; j++) {
                uint64_t seed = rnd(), want = ref_hash(buf + 1, big[j], seed);
                sse &= nv2a_hash_sse2(buf + 1, big[j], seed) == want;
                if (avx2) avx &= nv2a_hash_avx2(buf + 1, big[j], seed) == want;
                wide &= nv2a_hash_wide(buf + 1, big[j], seed) == want;
            }
        }
        check(sse, "SSE2: every length from 64 bytes to 4200, at three alignments, and up to 1 MB");
        if (avx2) check(avx, "AVX2: the same");
        check(wide, "nv2a_hash_wide: from 256 bytes");
    }

    printf("vc_hash\n");
    {
        int loop = 1, wide = 1;
        uint8_t b[3 + NV2A_HASH_MIN - 1];
        loop_bytes(b, sizeof b);
        for (n = 0; n < NV2A_HASH_MIN; n++)
            if (vc_hash(b + 3, n, loop_seed(n)) != k_vc_loop[n]) {
                printf("  %zu bytes: %016llX, its own loop's %016llX\n", n,
                       (unsigned long long)vc_hash(b + 3, n, loop_seed(n)), (unsigned long long)k_vc_loop[n]);
                loop = 0;
            }
        for (n = 0; n < 2048; n++) {
            uint64_t seed = rnd();
            if (n >= NV2A_HASH_MIN) wide &= vc_hash(buf + 3, n, seed) == ref_hash(buf + 3, n, seed);
        }
        check(loop, "under 256 bytes, its own loop's hash, as before");
        check(wide, "from 256 bytes, the wider hash");
    }

    printf("what changes the hash\n");
    {
        static const size_t lens[] = { 256, 257, 1000, 1024, 1025, 3000 };
        int bits = 1, moved = 1, swapped = 1, seeds = 1;
        for (j = 0; j < sizeof lens / sizeof *lens; j++) {
            uint64_t h0;
            n = lens[j];
            memcpy(copy, buf, n);
            h0 = nv2a_hash_wide(copy, n, 0);
            for (a = 0; a < n * 8; a++) {
                copy[a / 8] ^= (uint8_t)(1u << (a % 8));
                bits &= nv2a_hash_wide(copy, n, 0) != h0;
                copy[a / 8] ^= (uint8_t)(1u << (a % 8));
            }
        }
        check(bits, "every bit, one at a time, at 256, 257, 1000, 1024, 1025 and 3000 bytes");
        /* 64 bytes moved: two steps swapped, within a kilobyte and across. */
        n = 2048;
        {
            uint64_t h0 = nv2a_hash_wide(buf, n, 0);
            size_t s, t;
            for (s = 0; s < n / 64; s++)
                for (t = s + 1; t < n / 64; t++) {
                    memcpy(copy, buf, n);
                    memcpy(copy + 64 * s, buf + 64 * t, 64);
                    memcpy(copy + 64 * t, buf + 64 * s, 64);
                    moved &= nv2a_hash_wide(copy, n, 0) != h0;
                }
            /* Two words of one step swapped: the lane each is added to as well. */
            for (s = 0; s + 8 <= n; s += 64)
                for (t = 0; t < 8; t++) {
                    size_t u;
                    for (u = t + 1; u < 8; u++) {
                        memcpy(copy, buf, n);
                        memcpy(copy + s + 8 * t, buf + s + 8 * u, 8);
                        memcpy(copy + s + 8 * u, buf + s + 8 * t, 8);
                        swapped &= nv2a_hash_wide(copy, n, 0) != h0;
                    }
                }
        }
        check(moved, "every two of the 32 steps of 2 KB swapped");
        check(swapped, "every two words of a step swapped, in every step of 2 KB");
        /* The seed: vc_hash's chain over a draw's arrays. */
        {
            static uint64_t seen[4096];
            size_t m = 0, x, y;
            memset(copy, 0, 4096);
            for (x = 0; x < 4096; x++) seen[m++] = nv2a_hash_wide(copy, 1024, x * 0x9E3779B97F4A7C15ull);
            for (x = 0; x < m; x++)
                for (y = x + 1; y < m; y++) seeds &= seen[x] != seen[y];
        }
        check(seeds, "4096 seeds over the same kilobyte of zeros, all different");
    }

    printf("no two the same\n");
    {
        enum { N = 1 << 19 };
        uint64_t *h = malloc(sizeof(uint64_t) * N);
        int unique = 1;
        size_t k;
        if (!h) return 2;
        /* Each from its own byte, so no two are the same bytes. */
        for (k = 0; k < N; k++)
            h[k] = nv2a_hash_wide(buf + k, NV2A_HASH_MIN + (size_t)(rnd() % 1793), 0);
        /* Sorted, then side by side. */
        {
            size_t gap, x;
            for (gap = N / 2; gap > 0; gap /= 2)          /* Shell's sort */
                for (x = gap; x < N; x++) {
                    uint64_t v = h[x];
                    size_t y = x;
                    while (y >= gap && h[y - gap] > v) { h[y] = h[y - gap]; y -= gap; }
                    h[y] = v;
                }
            for (x = 1; x < N; x++) unique &= h[x] != h[x - 1];
        }
        check(unique, "2^19 pieces of 256 bytes to 2 KB, each from its own byte, every hash different");
        free(h);
    }

    printf("nothing read past either end\n");
    {
        long page = sysconf(_SC_PAGESIZE);
        uint8_t *m = mmap(NULL, (size_t)page * 4, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (m == MAP_FAILED) return 2;
        /* A guard page, two pages to read, a guard page. */
        mprotect(m, (size_t)page, PROT_NONE);
        mprotect(m + 3 * page, (size_t)page, PROT_NONE);
        fill(m + page, (size_t)page * 2);
        for (n = 64; n <= (size_t)page * 2; n++) {
            uint64_t h1 = nv2a_hash_sse2(m + page, n, 0), h2 = nv2a_hash_sse2(m + 3 * page - n, n, 0);
            if (avx2) { h1 ^= nv2a_hash_avx2(m + page, n, 0); h2 ^= nv2a_hash_avx2(m + 3 * page - n, n, 0); }
            if (h1 == 1 && h2 == 1) puts("");
        }
        check(1, "every length from 64 bytes to two pages, at the start and at the end of them");
        munmap(m, (size_t)page * 4);
    }

    printf("how fast (not checked)\n");
    {
        static const size_t sizes[] = { 256, 1024, 12288, 1 << 20 };
        printf("  %7d bytes: vc_hash's own loop %.1f GB/s\n", NV2A_HASH_MIN - 1,
               speed(vc_hash, buf, NV2A_HASH_MIN - 1));
        for (j = 0; j < sizeof sizes / sizeof *sizes; j++) {
            double s = speed(nv2a_hash_sse2, buf, sizes[j]);
            if (avx2) printf("  %7zu bytes: SSE2 %.1f GB/s, AVX2 %.1f\n", sizes[j], s,
                             speed(avx2_or_sse2, buf, sizes[j]));
            else      printf("  %7zu bytes: SSE2 %.1f GB/s\n", sizes[j], s);
        }
    }

    free(buf);
    free(copy);
    if (fails) {
        printf("vc_hash: %d FAILED\n", fails);
        return 1;
    }
    printf("vc_hash: all cases pass\n");
    return 0;
}
