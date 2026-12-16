/* Run with: python tests/boost_haze/run.py
 *
 * Drive the camera constructor and draw hooks. The generated calls place
 * the quad where the game keeps it, before the hooks widen its corners.
 *
 *   1. In 4:3 nothing changes, and nothing is logged.
 *   2. Widened, the corners' x is divided by the squeeze; y, z and the
 *      texture coordinates stay.
 *   3. Called again without a new placing, they don't move again.
 *   4. A new placing is widened from what the game put, not from before.
 *   5. Another shape: from what the game put, by the new squeeze.
 *   6. Widescreen off: back to what the game put.
 */
#include "overrides.h"
#include "pad.h"
#include "photo_mode.h"

void sub_000A4D80(void);
void sub_000A2960(void);

/* The mesh address and stride expected by the game. */
#define HAZE_VERTS  0x215458u
#define HAZE_STRIDE 0x1Cu

uint32_t s_cam_dev;
int s_wide_applied, s_auto_n;
float s_wide_squeeze_applied;
volatile uint32_t s_cam_mode_now;

static int s_wide_on;
static float s_squeeze = 1.0f;
static unsigned s_logged;
int nv2a_wide_scene(void) { return s_wide_on; }
float nv2a_wide_squeeze(void) { return s_squeeze; }
int photo_mode_holding(void) { return 0; }
double pad_now(void) { s_logged++; return 0.0; }
uint32_t nv2a_gl_flips(void) { return 0; }

static uint8_t *s_guest;
static int s_fail;

static float *vert(int i) { return (float *)(s_guest + HAZE_VERTS + (uint32_t)i * HAZE_STRIDE); }

/* The game's corners at depth 2.45 under its 60-degree camera: x +-1.4145,
 * y +-1.0609, z 2.45, then the two pairs of texture coordinates. */
static void put(float xs)
{
    static const float cx[4] = { -1.0f, 1.0f, -1.0f, 1.0f }, cy[4] = { 1.0f, 1.0f, -1.0f, -1.0f };
    int i, k;
    for (i = 0; i < 4; i++) {
        float *v = vert(i);
        v[0] = cx[i] * xs; v[1] = cy[i] * 1.0609f; v[2] = 2.45f;
        for (k = 3; k < 7; k++) v[k] = 10.0f * (float)i + (float)k;
    }
}

static const float x = 1.4145f;
static int s_first_frame;
static unsigned s_draws;

#define STACK 0x80000u
void sub_000A4D80_gen(void) { put(x); g_esp += 20; }

static void construct(void)
{
    g_esp = STACK;
    sub_000A4D80();
    if (g_esp != STACK + 20) {
        fprintf(stderr, "FAIL camera constructor left esp at %08X\n", g_esp);
        s_fail++;
    }
}

void sub_000A2960_gen(void)
{
    s_draws++;
    if (s_first_frame) put(x);
    g_esp += 8;
}

static void draw(int first_frame)
{
    unsigned before = s_draws;
    s_first_frame = first_frame;
    g_esp = STACK;
    sub_000A2960();
    if (g_esp != STACK + 8) {
        fprintf(stderr, "FAIL camera draw left esp at %08X\n", g_esp);
        s_fail++;
    }
    if (s_draws != before + 1) {
        fprintf(stderr, "FAIL camera draw must call sub_000A2960_gen once\n");
        s_fail++;
    }
}

static void want(float xs, const char *what)
{
    static const float cx[4] = { -1.0f, 1.0f, -1.0f, 1.0f }, cy[4] = { 1.0f, 1.0f, -1.0f, -1.0f };
    int i, k;
    for (i = 0; i < 4; i++) {
        const float *v = vert(i);
        int ok = fabsf(v[0] - cx[i] * xs) < 1e-5f && v[1] == cy[i] * 1.0609f && v[2] == 2.45f;
        for (k = 3; k < 7; k++) ok = ok && v[k] == 10.0f * (float)i + (float)k;
        if (!ok) {
            fprintf(stderr, "FAIL %s: vertex %d is %.5f %.5f %.5f, x should be %.5f\n",
                    what, i, v[0], v[1], v[2], cx[i] * xs);
            s_fail++;
        }
    }
}

static void logged(unsigned n, const char *what)
{
    if (s_logged != n) {
        fprintf(stderr, "FAIL %s: %u log lines, not %u\n", what, s_logged, n);
        s_fail++;
    }
}

int main(void)
{
    const float s169 = 0.75f, s219 = (4.0f / 3.0f) / (21.0f / 9.0f);
    g_xbox_total_ram = HAZE_VERTS + 4 * HAZE_STRIDE + 16;
    s_guest = calloc(1, g_xbox_total_ram);
    if (!s_guest) return 1;
    g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)s_guest;

    /* 1. 4:3. */
    construct();
    want(x, "4:3, made");
    draw(1);
    want(x, "4:3, a boost");
    logged(0, "4:3");

    /* 2. 16:9: the quad as wide as the widened view. */
    s_wide_on = 1; s_squeeze = s169;
    draw(1);
    want(x / s169, "16:9, a boost");
    logged(1, "16:9, a boost");

    /* 3. The frames after: the game draws from them and doesn't place them. */
    draw(0);
    draw(0);
    want(x / s169, "16:9, frames after");
    logged(1, "16:9, frames after");

    /* 4. The next boost places them again. */
    draw(1);
    want(x / s169, "16:9, the next boost");
    logged(2, "16:9, the next boost");

    /* 5. 21:9 in the middle of a boost. */
    s_squeeze = s219;
    draw(0);
    want(x / s219, "21:9, mid-boost");
    logged(3, "21:9, mid-boost");

    /* 6. Widescreen off, then a boost placing them in 4:3. */
    s_wide_on = 0;
    draw(0);
    want(x, "off, mid-boost");
    draw(1);
    want(x, "off, a boost");
    logged(4, "off");

    /* The constructor must also widen a fresh placement. */
    s_wide_on = 1;
    construct();
    want(x / s219, "21:9, made");
    logged(5, "21:9, made");

    free(s_guest);
    if (s_fail) {
        fprintf(stderr, "boost_haze: %d failed\n", s_fail);
        return 1;
    }
    printf("boost_haze: all cases pass\n");
    return 0;
}
