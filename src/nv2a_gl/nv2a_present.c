/* The presenter: frames reach the screen from a thread of their own, and the
 * present at each flip. Moved from nv2a_gl.c as it was. */

#include "nv2a_present.h"
#include "nv2a_backend.h"
#include "nv2a_diag.h"
#include "nv2a_display_clock.h"
#include "nv2a_fit.h"
#include "nv2a_flip.h"
#include "nv2a_gl.h"
#include "nv2a_gl_internal.h"
#include "nv2a_gl_platform.h"
#include "nv2a_latency.h"
#include "nv2a_pace.h"
#include "nv2a_prof.h"
#include "nv2a_prompts_draw.h"
#include "nv2a_regs.h"
#include "nv2a_surface.h"
#include "nv2a_tex_cache.h"
#include "nv2a_wide.h"
#include "nv2a_widescreen.h"
#include "nv2a_window.h"

#if defined(NV2A_GL_USE_SDL)
/* For the input latency log (nv2a_latency.h): when the window's events were
 * last pumped and the time before that (sdl_pump), and as each key or mouse
 * button went down, those two: when SDL had it, and the pump it came in
 * after. */
static volatile double g_sdl_pump_at, g_sdl_pump_before;
#endif

/* The finished frame's counts.
 *
 * The dump and the per-frame reset both happen inside nv2a_present(), and the
 * reset ran first -- so the census written beside each screenshot counted
 * one draw, not the thousands the picture was made of. Keep the completed
 * frame's totals and write those: they are the frame the screenshot shows. */
static uint32_t g_slot_prev[SLOTCENSUS_MAX];

static uint32_t     g_shown_rt;        /* what was put on screen at the last flip */

static uint32_t g_frame_chars_prev;  /* ... and in the frame just finished */

#if defined(NV2A_GL_USE_SDL)
/* The window opened minimized on Windows (sdl_show_minimized), and not shown
 * since: the presenter measures the display once it is (pres_main). Set
 * before the presenter starts, and cleared under its lock (sdl_min_shown). */
static int g_min_start;

typedef struct {
    GLuint   tex, fbo;       /* the GL thread's: the copy, and a framebuffer on it */
    int      w, h;           /* the frame's size */
    float    shape;          /* and what it is shown at (sdl_fit) */
    unsigned gen;            /* changes when the texture is given new storage */
    GLsync   fence;          /* signalled when the copy is done */
} GlShown;
static GlShown       g_gs[3];
static SDL_mutex    *g_gs_mu;
static SDL_cond     *g_gs_cv;
static int           g_gs_new = -1;     /* the newest slot handed over */
static int           g_gs_busy = -1;    /* the slot being put on screen */
static uint64_t      g_gs_serial;       /* frames handed over so far */
static SDL_GLContext g_pres_ctx;
static volatile int  nv2a_presenter;       /* 0 not used, 1 running, -1 failed */

/* The display as the presenter measured it, for frame_pace: seconds per
 * refresh (0: unknown, as when the swap does not wait for it), and when the
 * last swap ended (mono_now). */
static volatile double g_vs_period, g_vs_last;
static volatile int    g_vs_hz;         /* what SDL says the display runs at */

/* How it went: frames shown, frames replaced before they could be, and how
 * long each stayed on screen, in refreshes (1, 2, 3, 4 or more; or, with no
 * refresh to count in, under 14 ms / about 1/60 s / up to 30 ms / up to
 * 45 ms / longer). */
struct Nv2aPresented { uint64_t shown, dropped, on[5]; double last; };
static struct Nv2aPresented nv2a_present_ps;

#if defined(_WIN32)
/* Windows' compositor knows exactly when the display refreshed last and how
 * often it does (DwmGetCompositionTimingInfo): a better reference than when a
 * swap returned, which with one frame in flight need not wait for anything.
 * Fetched from dwmapi.dll when there; Wine fills in the period but not the
 * time, and then the swaps are what there is. */
#include <dwmapi.h>
typedef HRESULT (WINAPI *DwmTimingFn)(HWND, DWM_TIMING_INFO *);
static DwmTimingFn g_dwm_timing;
static double      g_qpc_s;          /* seconds per QueryPerformanceCounter tick */
static double      g_qpc_off;        /* mono_now() - QPC time, should be 0 */

static void dwm_open(void)
{
    LARGE_INTEGER f, c;
    HMODULE m = LoadLibraryW(L"dwmapi.dll");
    if (m) g_dwm_timing = (DwmTimingFn)(void (*)(void))GetProcAddress(m, "DwmGetCompositionTimingInfo");
    if (QueryPerformanceFrequency(&f) && f.QuadPart > 0 && QueryPerformanceCounter(&c)) {
        g_qpc_s = 1.0 / (double)f.QuadPart;
        g_qpc_off = mono_now() - (double)c.QuadPart * g_qpc_s;
    } else {
        g_dwm_timing = NULL;
    }
}

/* The compositor's last refresh (in mono_now() time) and its period. */
static int dwm_vblank(double *last, double *period)
{
    DWM_TIMING_INFO ti;
    double p;
    if (!g_dwm_timing) return 0;
    memset(&ti, 0, sizeof ti);
    ti.cbSize = sizeof ti;
    if (g_dwm_timing(NULL, &ti) != S_OK || !ti.qpcRefreshPeriod || !ti.qpcVBlank) return 0;
    p = (double)ti.qpcRefreshPeriod * g_qpc_s;
    if (p < 0.004 || p > 0.05) return 0;
    *period = p;
    *last = (double)ti.qpcVBlank * g_qpc_s + g_qpc_off;
    return 1;
}
#endif

#if defined(_WIN32)
#include <SDL2/SDL_syswm.h>      /* the window's own handle, for sdl_show_minimized */

/* The window's own handle, shown minimized by it (sdl_show_minimized): what
 * sdl_min_shown asks Windows about. */
static HWND g_min_hwnd;
#endif

/* --minimized (RECOMP_MINIMIZED): the window, made hidden, shown minimized
 * and not made the active one, so the keyboard stays where it was. On
 * Windows by its own handle (SW_SHOWMINNOACTIVE). Elsewhere it is shown,
 * then minimized: SDL's minimized flag isn't kept on X11, where the window
 * is iconified before it is mapped, which the window manager ignores; so it
 * may be seen for a moment, and given the keyboard. Under gamescope there
 * is nothing to minimize to, and it stays as shown. */
void sdl_show_minimized(void)
{
#if defined(_WIN32)
    SDL_SysWMinfo wm;
    SDL_VERSION(&wm.version);
    if (SDL_GetWindowWMInfo(nv2a_window(), &wm) && wm.subsystem == SDL_SYSWM_WINDOWS) {
        g_min_hwnd = wm.info.win.window;
        ShowWindow(g_min_hwnd, SW_SHOWMINNOACTIVE);
        g_min_start = 1;
        return;
    }
    recomp_log("  [WIN] no handle for the window (%s): shown, then minimized\n", SDL_GetError());
#endif
    SDL_ShowWindow(nv2a_window());
    SDL_MinimizeWindow(nv2a_window());
}

/* The window shown, after it opened minimized on Windows: SDL is told, and
 * the presenter, waiting for that (pres_main), goes on to measure the
 * display. On each of the window's events (sdl_pump), while it is still to
 * come. Windows itself is asked whether it is shown, not SDL: SDL marks a
 * window shown only when it shows it (SDL_ShowWindow) or is sent
 * WM_SHOWWINDOW, which a hidden window shown minimized by its own handle
 * isn't, so SDL has it as hidden until told. SDL_ShowWindow tells it,
 * without making it the active window (SW_SHOWNA, as the hint asks), which
 * changes nothing on screen: the window is up already. Its full screen
 * needs that (F11): SDL changes full screen only on a window it has as
 * shown. */
static void sdl_min_shown(void)
{
#if defined(_WIN32)
    Uint32 f;
    if (!g_min_start || IsIconic(g_min_hwnd) || !IsWindowVisible(g_min_hwnd))
        return;
    f = SDL_GetWindowFlags(nv2a_window());
    recomp_log("[WIN] the window shown, after starting minimized (SDL had it as %s, %s)\n",
            (f & SDL_WINDOW_HIDDEN) ? "hidden" : "shown",
            (f & SDL_WINDOW_MINIMIZED) ? "minimized" : "not minimized");
    SDL_SetHint(SDL_HINT_WINDOW_NO_ACTIVATION_WHEN_SHOWN, "1");
    SDL_ShowWindow(nv2a_window());
    SDL_ResetHint(SDL_HINT_WINDOW_NO_ACTIVATION_WHEN_SHOWN);
    if (g_gs_mu) SDL_LockMutex(g_gs_mu);
    g_min_start = 0;
    if (g_gs_cv) SDL_CondSignal(g_gs_cv);
    if (g_gs_mu) SDL_UnlockMutex(g_gs_mu);
#endif
}

static int ps_bucket(double dt)
{
    double p = g_vs_period;
    if (p > 0.0) {
        int n = (int)(dt / p + 0.5);
        return n <= 1 ? 0 : n >= 5 ? 4 : n - 1;
    }
    return dt < 0.014 ? 0 : dt < 0.0195 ? 1 : dt < 0.030 ? 2 : dt < 0.045 ? 3 : 4;
}

static void ps_line(const char *what, const uint64_t *on, uint64_t shown, uint64_t dropped)
{
    if (g_vs_period > 0.0)
        recomp_log("[PRESENT] %s: %llu frames shown, %llu replaced before they could be; "
                "on screen for 1 refresh %llu, 2 %llu, 3 %llu, 4 %llu, more %llu "
                "(display %.2f Hz)\n", what,
                (unsigned long long)shown, (unsigned long long)dropped,
                (unsigned long long)on[0], (unsigned long long)on[1], (unsigned long long)on[2],
                (unsigned long long)on[3], (unsigned long long)on[4], 1.0 / g_vs_period);
    else
        recomp_log("[PRESENT] %s: %llu frames shown, %llu replaced before they could be; "
                "on screen under 14 ms %llu, a 60th of a second %llu, 19-30 ms %llu, "
                "30-45 ms %llu, longer %llu (the display's refresh not measured)\n", what,
                (unsigned long long)shown, (unsigned long long)dropped,
                (unsigned long long)on[0], (unsigned long long)on[1], (unsigned long long)on[2],
                (unsigned long long)on[3], (unsigned long long)on[4]);
}

static void pres_clear(void)
{
    int ww = 0, wh = 0;
    SDL_GL_GetDrawableSize(nv2a_window(), &ww, &wh);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glViewport(0, 0, ww > 0 ? ww : 1, wh > 0 ? wh : 1);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
}

/* The display check (pres_calibrate): PRES_SWAPS cleared swaps a try, the
 * first PRES_SWAPS_SKIP dropped while the driver settles, the gaps within
 * PRES_ALIKE of their median counted as alike, and a refresh taken when at
 * least PRES_ALIKE_N of PRES_ALIKE_D are. A median between PRES_REFRESH_MIN
 * and PRES_REFRESH_MAX seconds is a display's refresh. Up to PRES_TRIES
 * tries: the GPU thread makes the game's first render targets while it
 * runs, and a try they hold up is measured again. */
enum { PRES_SWAPS = 40, PRES_SWAPS_SKIP = 8, PRES_TRIES = 3,
       PRES_ALIKE_N = 3, PRES_ALIKE_D = 4 };
#define PRES_ALIKE       0.1
#define PRES_REFRESH_MIN 0.004
#define PRES_REFRESH_MAX 0.05

/* What one try found. */
enum { PRES_PACED,      /* the swap waits for the display: *period is its refresh */
       PRES_UNEVEN,     /* the median is a refresh, but too few gaps are alike */
       PRES_NO_WAIT,    /* the median is under a refresh: the swap doesn't wait */
       PRES_SLOW };     /* the median is longer than any refresh */

/* One try, from the times t[0..PRES_SWAPS) its swaps ended: *med the
 * median gap after the first PRES_SWAPS_SKIP, *kept of *gaps alike, and for
 * PRES_PACED their mean, *period. */
static int pres_measure(const double *t, double *period, double *med, int *kept, int *gaps)
{
    double iv[PRES_SWAPS], sum = 0.0;
    int i, j, m = 0, k = 0;
    for (i = PRES_SWAPS_SKIP + 1; i < PRES_SWAPS; i++) iv[m++] = t[i] - t[i - 1];
    for (i = 1; i < m; i++)                         /* sort, for the median */
        for (j = i; j > 0 && iv[j - 1] > iv[j]; j--) { double x = iv[j]; iv[j] = iv[j - 1]; iv[j - 1] = x; }
    *med = iv[m / 2];
    for (i = 0; i < m; i++)
        if (iv[i] > *med * (1.0 - PRES_ALIKE) && iv[i] < *med * (1.0 + PRES_ALIKE)) { sum += iv[i]; k++; }
    *kept = k;
    *gaps = m;
    if (*med < PRES_REFRESH_MIN) return PRES_NO_WAIT;
    if (*med > PRES_REFRESH_MAX) return PRES_SLOW;
    if (k < m * PRES_ALIKE_N / PRES_ALIKE_D) return PRES_UNEVEN;
    *period = sum / k;
    return PRES_PACED;
}

/* The display check's tries, each of PRES_SWAPS calls of swap(), which
 * returns when its swap ended, until one isn't uneven or PRES_TRIES are
 * made (*tries): what the last one found, as pres_measure says it. */
static int pres_check(double (*swap)(void), double *period, double *med,
                      int *kept, int *gaps, int *tries)
{
    double t[PRES_SWAPS];
    int i, v;
    for (*tries = 1; ; ++*tries) {
        for (i = 0; i < PRES_SWAPS; i++) t[i] = swap();
        v = pres_measure(t, period, med, kept, gaps);
        if (v != PRES_UNEVEN || *tries == PRES_TRIES) return v;
        recomp_log("[WIN] the swaps were uneven (%d of %d alike, around %.2f ms): "
                "measuring again\n", *kept, *gaps, *med * 1000.0);
    }
}

/* One of the check's swaps: the window cleared and swapped, and when that
 * ended. */
static double pres_swap(void)
{
    pres_clear();
    SDL_GL_SwapWindow(nv2a_window());
    glFinish();
    return mono_now();
}

/* How long a synchronised swap takes, with nothing else going on: the
 * display's refresh -- or next to nothing, when the driver does not wait
 * (vsync turned off in its control panel, a remote desktop, a VM). */
static void pres_calibrate(void)
{
    double period = 0.0, med = 0.0;
    int kept = 0, gaps = 0, tries = 0;
    int v = pres_check(pres_swap, &period, &med, &kept, &gaps, &tries);
    g_vs_period = v == PRES_PACED ? period : 0.0;
    if (v == PRES_PACED)
        recomp_log("[WIN] display: %.3f Hz, measured over %d swaps (%d Hz reported)\n",
                1.0 / g_vs_period, kept, g_vs_hz);
    else if (v == PRES_UNEVEN)
        recomp_log("[WIN] the swaps stayed too uneven to measure the display (%d of %d "
                "alike, around %.2f ms, %d tries; %d Hz reported): frames are paced by the "
                "game's clock\n", kept, gaps, med * 1000.0, tries, g_vs_hz);
    else if (v == PRES_SLOW)
        recomp_log("[WIN] a swap takes %.2f ms, longer than a display's refresh (%d Hz "
                "reported): frames are paced by the game's clock\n", med * 1000.0, g_vs_hz);
    else
        recomp_log("[WIN] the swap does not wait for the display (a swap takes %.2f ms; "
                "%d Hz reported): frames are paced by the game's clock\n", med * 1000.0, g_vs_hz);
    g_vs_last = mono_now();
}

static int SDLCALL pres_main(void *arg)
{
    GLuint fbo[3] = { 0, 0, 0 };
    Nv2aFit fit = { { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 }, 0, 0, 0 };   /* this context's */
    uint64_t seen = 0, shown0 = 0, dropped0 = 0, on0[5] = { 0, 0, 0, 0, 0 };
    double report = 0.0;
    int told = 0;
    (void)arg;
    if (SDL_GL_MakeCurrent(nv2a_window(), g_pres_ctx) != 0) {
        recomp_log("[WIN] the presenter has no context (%s): frames are shown at the flip\n",
                SDL_GetError());
        nv2a_presenter = -1;
        return 0;
    }
    /* No epoxy_handle_external_wglMakeCurrent here: it switches libepoxy to
     * per-thread function tables, which then exist only on the threads that
     * called it -- the GPU thread died on its next shader. Both contexts have
     * the window's pixel format and the same driver, so the entry points
     * libepoxy has already fetched are good for both. */
    SDL_SetThreadPriority(SDL_THREAD_PRIORITY_HIGH);
    if (SDL_GL_SetSwapInterval(1) != 0)
        recomp_log("[WIN] no synchronised swap: %s\n", SDL_GetError());
    glGenFramebuffers(3, fbo);
    /* A window opened minimized has no swaps to time: the display is
     * measured once it is first shown (sdl_min_shown). Until then nothing is
     * put on screen, and frames are paced as pres_lock says: by the
     * compositor's refresh where Windows gives it, else by the game's clock. */
    SDL_LockMutex(g_gs_mu);
    if (g_min_start) {
        recomp_log("[WIN] the window is minimized: the display is measured when it is "
                "first shown\n");
        while (g_min_start) SDL_CondWait(g_gs_cv, g_gs_mu);
    }
    SDL_UnlockMutex(g_gs_mu);
    pres_calibrate();
#if defined(_WIN32)
    { double l = 0.0, p = 0.0;
      if (dwm_vblank(&l, &p))
          recomp_log("[WIN] the compositor refreshes at %.3f Hz: frames are lined up with it\n",
                  1.0 / p); }
#endif
    /* What was handed over while that ran is not counted as replaced. */
    SDL_LockMutex(g_gs_mu);
    seen = g_gs_serial ? g_gs_serial - 1 : 0;
    SDL_UnlockMutex(g_gs_mu);
    report = mono_now() + 10.0;
    for (;;) {
        int slot, w, h, ww = 0, wh = 0, dw, dh;
        float shape;
        GLuint tex;
        GLsync fence;
        uint64_t serial;
        double t;
        SDL_LockMutex(g_gs_mu);
        while (g_gs_serial == seen) SDL_CondWait(g_gs_cv, g_gs_mu);
        slot = g_gs_new;
        serial = g_gs_serial;
        g_gs_busy = slot;
        tex = g_gs[slot].tex; w = g_gs[slot].w; h = g_gs[slot].h; shape = g_gs[slot].shape;
        fence = g_gs[slot].fence;
        SDL_UnlockMutex(g_gs_mu);
        if (serial - seen > 1) nv2a_present_ps.dropped += serial - seen - 1;
        seen = serial;

        if (fence) glWaitSync(fence, 0, GL_TIMEOUT_IGNORED);
        /* Attached afresh each time: what one context did to a shared texture
         * is only promised to the other once it binds it again. */
        glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo[slot]);
        glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
        SDL_GL_GetDrawableSize(nv2a_window(), &ww, &wh);
        pres_clear();
        if (ww > 0 && wh > 0 && w > 0 && h > 0) {
            sdl_fit(w, h, shape, ww, wh, &dw, &dh);
            nv2a_fit_blit(&fit, fbo[slot], w, h, 0, (ww - dw) / 2, (wh - dh) / 2, dw, dh);
            if (told < 3) {
                told++;
                recomp_log("[WIN] presented #%d: %dx%d frame into %dx%d (%dx%d), from the "
                        "presenter\n", told, w, h, ww, wh, dw, dh);
            }
        }
#if defined(XBOXRECOMP_MENU)
        xbox_MenuDraw();
#endif
        SDL_GL_SwapWindow(nv2a_window());
        glFinish();                     /* the swap done: when the display took it */
        t = mono_now();
        if (nv2a_lat_on()) nv2a_lat_swapped(nv2a_latency(), serial, t, 0.0);
        SDL_LockMutex(g_gs_mu);
        g_gs_busy = -1;
        SDL_UnlockMutex(g_gs_mu);

        if (nv2a_present_ps.last > 0.0) nv2a_present_ps.on[ps_bucket(t - nv2a_present_ps.last)]++;
        nv2a_present_ps.last = t;
        nv2a_present_ps.shown++;
        g_vs_last = t;
        if (t >= report) {
            uint64_t on[5];
            int i;
            for (i = 0; i < 5; i++) { on[i] = nv2a_present_ps.on[i] - on0[i]; on0[i] = nv2a_present_ps.on[i]; }
            ps_line("the last 10 s", on, nv2a_present_ps.shown - shown0, nv2a_present_ps.dropped - dropped0);
            shown0 = nv2a_present_ps.shown; dropped0 = nv2a_present_ps.dropped;
            report = t + 10.0;
        }
    }
    return 0;
}

/* On the GL thread, with its context current, once the window is open. */
void pres_start(void)
{
    const char *e = sw_text(SW_RECOMP_GL_PRESENTER);
    SDL_DisplayMode m;
#if defined(_WIN32)
    int want = !(e && e[0] == '0');
#else
    int want = e && e[0] == '1';
#endif
    if (!want) return;
    if (SDL_GetWindowDisplayMode(nv2a_window(), &m) == 0) g_vs_hz = m.refresh_rate;
#if defined(_WIN32)
    dwm_open();
#endif
    g_gs_mu = SDL_CreateMutex();
    g_gs_cv = SDL_CreateCond();
    SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 1);
    g_pres_ctx = SDL_GL_CreateContext(nv2a_window());         /* current on this thread for now */
    SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 0);
    SDL_GL_MakeCurrent(nv2a_window(), nv2a_context());
    if (!g_gs_mu || !g_gs_cv || !g_pres_ctx) {
        recomp_log("[WIN] no presenter (%s): frames are shown at the flip\n", SDL_GetError());
        nv2a_presenter = -1;
        return;
    }
    nv2a_presenter = 1;
    if (!SDL_CreateThread(pres_main, "nv2a-present", NULL)) {
        recomp_log("[WIN] no presenter thread (%s): frames are shown at the flip\n",
                SDL_GetError());
        nv2a_presenter = -1;
        return;
    }
    recomp_log("[WIN] frames are put on screen by a presenter thread, in step with the display\n");
}

/* The flip's half: copy the finished frame into a free slot and say so. */
static void sdl_hand_over(GLuint src_fbo, int sw, int sh, float shape)
{
    GLint rfb = 0, dfb = 0;
    GLboolean sc = glIsEnabled(GL_SCISSOR_TEST), cm[4];
    GlShown *s;
    int slot = 0, i;
    if (sw <= 0 || sh <= 0) return;
    SDL_LockMutex(g_gs_mu);
    for (i = 0; i < 3; i++)
        if (i != g_gs_new && i != g_gs_busy) { slot = i; break; }
    SDL_UnlockMutex(g_gs_mu);
    s = &g_gs[slot];
    glGetBooleanv(GL_COLOR_WRITEMASK, cm);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &rfb);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &dfb);
    if (!s->tex || s->w != sw || s->h != sh) {
        GLint act = 0, prev = 0;
        glGetIntegerv(GL_ACTIVE_TEXTURE, &act);
        glActiveTexture(GL_TEXTURE7);           /* a unit no shader samples */
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev);
        if (!s->tex) glGenTextures(1, &s->tex);
        glBindTexture(GL_TEXTURE_2D, s->tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, sw, sh, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindTexture(GL_TEXTURE_2D, (GLuint)prev);
        glActiveTexture((GLenum)act);
        if (!s->fbo) glGenFramebuffers(1, &s->fbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s->fbo);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, s->tex, 0);
        s->w = sw;
        s->h = sh;
        s->gen++;
    }
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, src_fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s->fbo);
    glBlitFramebuffer(0, 0, sw, sh, 0, 0, sw, sh, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    if (s->fence) glDeleteSync(s->fence);
    s->fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    glFlush();                                  /* the copy and the fence on their way */
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)rfb);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)dfb);
    if (sc) glEnable(GL_SCISSOR_TEST);
    glColorMask(cm[0], cm[1], cm[2], cm[3]);
    SDL_LockMutex(g_gs_mu);
    s->shape = shape;
    g_gs_new = slot;
    g_gs_serial++;
    SDL_CondSignal(g_gs_cv);
    SDL_UnlockMutex(g_gs_mu);
}

/* For frame_pace: the period to pace the game at when the display can set
 * it -- a whole number of its refreshes within 3% of the game's own period --
 * and a refresh to line the frames up against. 0 when it cannot. */
double pres_lock(double base, double *ref, double *refresh)
{
    double p = g_vs_period, last = g_vs_last, n;
    if (nv2a_presenter != 1 || base <= 0.0) return 0.0;
#if defined(_WIN32)
    { double dl, dp;
      if (dwm_vblank(&dl, &dp)) { p = dp; last = dl; } }
#endif
    if (p <= 0.0) return 0.0;
    n = floor(base / p + 0.5);
    if (n < 1.0 || fabs(n * p - base) > base * 0.03) return 0.0;
    *ref = last;
    *refresh = p;
    return n * p;
}

/* The window closed, as its close button and File > Exit close it (sdl_pump's
 * SDL_QUIT), from any thread: the end of an unattended playback run
 * (port/playback.c). */
void nv_window_close(void);
void nv_window_close(void)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_QUIT;
    SDL_PushEvent(&e);
}

/* A pad's button or trigger changed: handed to the input layer, which runs
 * what a press of the port's own controls in the controller's layout does
 * (port/freecam.c's free camera: src/input/input_remap.h), here on the
 * window's thread, as a pad's Back opens the menu; and not while the menu
 * is open, when the pad is the menu's. The game sees whatever else the
 * layout has the input press. Its value is 0 to 255, as the input layer
 * reads a pad (xinput_device.c). A press, from half way, is the pad in
 * hand for the button prompts (src/input/input_prompts.h), as a key or a
 * mouse button down is the keyboard (sdl_pump). */
#define NV_PAD_FULL      255    /* a button held */
#define NV_TRIGGER_SHIFT 7      /* a trigger's 0 to 32767, to 0 to 255 */
#define NV_PAD_PRESSED   128    /* from half way, as the layouts press (INPUT_LAYOUT_DOWN) */
void input_remap_pad_event(int pad, int input, int value, int shut);
static void sdl_pad(SDL_JoystickID pad, int input, int value)
{
    if (value >= NV_PAD_PRESSED) input_prompts_used(0, xbox_InputPadKind((int)pad));
    input_remap_pad_event((int)pad, input, value, nv_window_menu_open() <= 0);
}

static void sdl_pump(void)
{
    SDL_Event ev;
    if (nv2a_lat_on()) {                /* when the keys below came in (sdl_key) */
        g_sdl_pump_before = g_sdl_pump_at;
        g_sdl_pump_at = mono_now();
    }
    while (SDL_PollEvent(&ev)) {
#if defined(XBOXRECOMP_MENU)
        if (xbox_MenuEvent(&ev)) continue;      /* F1, a pad's Back, or the menu's */
#endif
        switch (ev.type) {
        case SDL_QUIT:
            recomp_log("  [GL] window closed; stopping\n");
            nv2a_gl_report();
            exit(0);
        case SDL_KEYDOWN:
            if (!ev.key.repeat) {
                SDL_Scancode k = ev.key.keysym.scancode;
                input_prompts_used(1, 0);
                if (k == SDL_SCANCODE_F11
                 || (k == SDL_SCANCODE_RETURN && (ev.key.keysym.mod & KMOD_ALT))) {
                    sdl_choose_fullscreen();
                    break;
                }
                if (k == SDL_SCANCODE_F10) { sdl_toggle_widescreen(); break; }
#if defined(XBOXRECOMP_MENU)
                if (k == SDL_SCANCODE_F9)  { sdl_res_box(); break; }
#endif
                if (sdl_hotkey(k)) break;
            }
            sdl_key(ev.key.keysym.scancode, 1);
            break;
        case SDL_KEYUP:
            sdl_key(ev.key.keysym.scancode, 0);
            break;
        case SDL_MOUSEBUTTONDOWN:
        case SDL_MOUSEBUTTONUP:
            if (ev.type == SDL_MOUSEBUTTONDOWN) input_prompts_used(1, 0);
            sdl_mouse_button(ev.button.button, ev.type == SDL_MOUSEBUTTONDOWN);
            break;
        case SDL_CONTROLLERBUTTONDOWN:
        case SDL_CONTROLLERBUTTONUP:
            sdl_pad(ev.cbutton.which, ev.cbutton.button,
                    ev.type == SDL_CONTROLLERBUTTONDOWN ? NV_PAD_FULL : 0);
            break;
        case SDL_CONTROLLERAXISMOTION:
            /* The triggers follow the buttons, as the layouts number them. */
            if (ev.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT
             || ev.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT)
                sdl_pad(ev.caxis.which,
                        SDL_CONTROLLER_BUTTON_MAX + (ev.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT),
                        ev.caxis.value > 0 ? ev.caxis.value >> NV_TRIGGER_SHIFT : 0);
            break;
        case SDL_MOUSEMOTION:
            sdl_mouse_moved(&ev.motion);
            break;
        case SDL_WINDOWEVENT:
            /* Losing focus with a key held never delivers its key-up. */
            if (ev.window.event == SDL_WINDOWEVENT_FOCUS_LOST) sdl_keys_release();
            /* Onto another display: Match screen takes its shape. */
            if (ev.window.event == SDL_WINDOWEVENT_DISPLAY_CHANGED) sdl_wide_display();
            /* Opened minimized, and now shown: restored or maximized. */
            sdl_min_shown();
            break;
        default:
            break;
        }
    }
    sdl_mouse_hold();
#if defined(XBOXRECOMP_MENU)
    xbox_MenuFrame();                           /* nothing once it has shut */
#endif
}

/* The display's next refresh at or after t, for the input latency log: on
 * Linux, as the kernel counts them (nv2a_display_clock.c); 0 when not known. */
static double sdl_next_refresh(double t)
{
#if defined(NV2A_DISPLAY_CLOCK)
    return nv2a_dclock_next(t);
#else
    (void)t;
    return 0.0;
#endif
}

/* A finished frame to the window, the way frames go -- handed to the
 * presenter, or presented here -- and then the window's events. The input
 * latency log is told when each frame is handed over and, for one presented
 * here, when its swap ended (the presenter tells it of its own). Each frame
 * is counted, as the picture moving (nv2a_gl_progress). */
void sdl_show(GLuint fbo, int w, int h, float shape)
{
    struct Nv2aRegs *regs = nv2a_regs_mut();
    int lat = nv2a_lat_on();
    double t = lat ? mono_now() : 0.0;
#if defined(NV2A_SDL_PRESENTER)
    if (nv2a_presenter == 1) {
        sdl_hand_over(fbo, w, h, shape);
        if (lat) nv2a_lat_handed(nv2a_latency(), g_gs_serial, t);
    } else
#endif
    {
        static uint64_t swaps;          /* frames handed over here */
        if (lat) nv2a_lat_handed(nv2a_latency(), ++swaps, t);
        if (sdl_present(fbo, w, h, shape) && lat) {
            double end = mono_now();
            nv2a_lat_swapped(nv2a_latency(), swaps, end, sdl_next_refresh(end));
        }
    }
    regs->shows++;
    sdl_pump();
}

#endif
/* The side fill (nv2a_wide.h) on target rt, pw of the raster's pixels
 * across and shown at shape (0 for its own, a frame that isn't widened): the
 * column just inside each 4:3 edge out across that side, the columns
 * between it and the edge included, by the device. The first frame filled,
 * and each shape's columns, are logged. */
static void wide_fill_sides(uint32_t rt, uint32_t pw, float shape)
{
    const Nv2aGfx *gfx = nv2a_gl_device();
    struct Nv2aWideFrame *wide = nv2a_wide_frame();
    static float told_shape;
    uint32_t x0, x1, l, r;
    if (!nv2a_wide_scene() || !(shape > NV2A_WIDE_4_3) || !gfx->fill_sides) return;
    if (!nv2a_wide_fill_cols(pw, nv2a_wide_squeeze_of(shape), &x0, &x1, &l, &r)) return;
    gfx->fill_sides(rt, l, r);
    if (told_shape != shape) {
        told_shape = shape;
        recomp_log("[WIDE] piece %u: the side fill, at %.3f:1 on a raster %u wide, the 4:3 "
                "screen %u..%u: column %u across 0..%u, column %u across %u..%u\n",
                wide->fill_piece, (double)shape, pw, x0, x1, l, l, r, r + 1u, pw);
    }
}

/* The strip at the top of the picture (NV2A_WIDE_HUD_STRIP,
 * nv2a_wide_fill_strip) on target rt, pw x ph and shown at shape, running
 * width title pixels into the 4:3 picture, after the side fill, whichever
 * way the frame was filled: its rows, from the screen's left edge to there,
 * take the colour of the row under it. Each shape and width is logged the
 * first time, up to eight. */
static void wide_fill_strip(uint32_t rt, uint32_t pw, uint32_t ph, float shape, unsigned width)
{
    const Nv2aGfx *gfx = nv2a_gl_device();
    struct Nv2aWideFrame *wide = nv2a_wide_frame();
    static float told_shape[8];
    static unsigned told_width[8], n_told;
    uint32_t x1, r0, r1;
    unsigned k;
    if (!nv2a_wide_scene() || !(shape > NV2A_WIDE_4_3) || !gfx->fill_strip) return;
    if (!nv2a_wide_fill_strip(pw, ph, nv2a_wide_squeeze_of(shape), width, &x1, &r0, &r1)) return;
    gfx->fill_strip(rt, x1, r1, r0, r1);
    for (k = 0; k < n_told; k++)
        if (told_shape[k] == shape && told_width[k] == width) break;
    if (k == n_told && n_told < 8) {
        told_shape[n_told] = shape;
        told_width[n_told++] = width;
        recomp_log("[WIDE] piece %u: its strip at the top, %u title pixels into the 4:3 "
                "picture, hidden, at %.3f:1 on a raster %ux%u: rows %u..%u of columns 0..%u "
                "take row %u's colour\n",
                wide->fill_piece, width, (double)shape, pw, ph, r0, r1, x1, r1);
    }
}

/* Input playback's steps (port/playback.c's playback_flip), at each flip on
 * this, the window's thread: a menu row chosen as a click chooses it, or the
 * picture this flip shows written as a BMP (shot_write). Weak, for the
 * tests that build the renderer without port/. */
extern void playback_flip(int (*shot)(const char *path)) __attribute__((weak));
static uint32_t g_shot_rt, g_shot_w, g_shot_h;

static int shot_write(const char *path)
{
    const Nv2aGfx *gfx = nv2a_gl_device();
    static uint8_t *buf;
    static size_t cap;
    size_t need = (size_t)g_shot_w * g_shot_h * 4;
    if (!g_shot_rt || !need) return 0;
    if (cap < need) { free(buf); buf = (uint8_t *)malloc(need); cap = buf ? need : 0; }
    return buf && gfx->target_read(g_shot_rt, 0, 0, g_shot_w, g_shot_h, 1, buf)
        && write_bmp(path, buf, g_shot_w, g_shot_h);
}

void nv2a_present(int is_frame)
{
    struct Nv2aRegs *regs = nv2a_regs_mut();
    const Nv2aGfx *gfx = nv2a_gl_device();
    struct Nv2aSurfaces *targets = nv2a_surfaces();
    struct Nv2aDrawDiagnostics *diag = nv2a_draw_diagnostics();
    struct Nv2aWideFrame *wide = nv2a_wide_frame();
    const struct Nv2aDisplayOptions *video = nv2a_display_options();
    uint32_t va, bpp, x, y;
    uint8_t *dst;
    /* A plain menu drew in it, and no part was moved to an edge: the side
     * fill, unless it was drawn draw by draw, under a part over the sides
     * (wide_fill_copies), which copying the columns would paint over. */
    int fill = is_frame && wide->fill && !wide->moved && !wide->over;
    /* Its strip at the top hidden, either way it was filled. */
    unsigned strip = is_frame && wide->fill && !wide->moved ? wide->strip : 0u;

    if (is_frame) {
        static int told_moved;
        if (wide->fill && wide->moved && !told_moved++)
            recomp_log("[WIDE] piece %u: the side fill left out, on a frame with parts at "
                    "the screen's edges\n", wide->fill_piece);
        wide_hud_frame_end();
        prompts_upright_frame_end();
        wide->fill_last = wide->fill && !wide->moved;
        wide->fill = wide->moved = wide->over = 0;
        wide->anchor_ok = 0;
        wide->strip = 0;
    }
    if (!nv2a_gl_is_ready() || !targets->fbo_w || !targets->fbo_h || !regs->color_offset) return;
    prof_set_probe_time(mono_now());
    if (is_frame) { regs->frames++; nv2a_prof_report(); tcache_sweep(); tcache_verify(); aniso_take(); prompts_take(); up_take();
                    /* the census counts one frame, not everything since the
                     * last dump -- otherwise it measures the gap, not the
                     * picture next to it */
                    memcpy(g_slot_prev, diag->slot_draws, sizeof g_slot_prev);
                    memset(diag->slot_draws, 0, sizeof diag->slot_draws);
                    g_frame_chars_prev = diag->frame_chars; diag->frame_chars = 0; }

    /* RECOMP_PACE=1: one line a second saying how the boot is progressing.
     *
     * The question it answers is whether this title's start-up is counted in
     * frames or in seconds. If capping the frame rate stretches the boot in
     * proportion, the loader is being driven by the frame loop; if the boot
     * takes the same wall time either way, it is on a clock and the cap costs
     * nothing. Guessing was cheaper than measuring exactly once. */
    {
        static int pace = -1;
        static struct timespec t0, tprev;
        static uint32_t fprev, dprev;
        static unsigned long vprev;
        if (pace < 0) {
            pace = sw_given(SW_RECOMP_PACE);
            clock_gettime(CLOCK_MONOTONIC, &t0);
            tprev = t0;
        }
        if (pace) {
            struct timespec now;
            double dt, since;
            clock_gettime(CLOCK_MONOTONIC, &now);
            dt = (double)(now.tv_sec - tprev.tv_sec)
               + (double)(now.tv_nsec - tprev.tv_nsec) * 1e-9;
            if (dt >= 1.0) {
                since = (double)(now.tv_sec - t0.tv_sec)
                      + (double)(now.tv_nsec - t0.tv_nsec) * 1e-9;
                recomp_log("[PACE] t=%6.1fs frames=%-7u (%5.1f/s) "
                                "draws=%-8u (%6.0f/s) vbl=%-7lu (%5.1f/s)\n",
                        since, regs->frames, (double)(regs->frames - fprev) / dt,
                        regs->draws, (double)(regs->draws - dprev) / dt,
                        (&g_vblank_count ? g_vblank_count : 0UL),
                        (&g_vblank_count
                         ? (double)(g_vblank_count - vprev) / dt : 0.0));
                vprev = (&g_vblank_count ? g_vblank_count : 0UL);
                tprev = now; fprev = regs->frames; dprev = regs->draws;
            }
        }
    }

    /* The frame's GL errors (see gl_error_check), before pacing: its sleep
     * covers the wait for the driver's thread. */
    if (is_frame && !gl_errors_per_draw()) gl_error_check(0, 0);

    if (is_frame) { PROF_T0(); cache_idle_frame(); frame_pace(); PROF_ADD(pace); }

    /* Anti-aliasing turned on, off or changed since the last flip, and a
     * new resolution: between frames, before this one is shown. */
    if (is_frame) { smaa_take(); msaa_take(); res_take(); }

    /* Put the finished frame on screen: the surface the title has set up
     * when it flips, which is what the window showed while surfaces were
     * bound as their methods arrived (JSRF: the display buffer it copies
     * each frame into). Surfaces are bound when used now, and the last one
     * used at the flip is the off-screen frame instead. */
    if (is_frame) {
        PROF_T0();
        uint32_t prt = targets->rt;
        uint32_t pw = targets->fbo_pw ? targets->fbo_pw : targets->fbo_w;
        uint32_t ph = targets->fbo_ph ? targets->fbo_ph : targets->fbo_h;
        float shape = targets->current >= 0 ? targets->slots[targets->current].shape : 0.0f;
        const int slot = nv2a_flip_slot();
        if (slot >= 0 && slot < SURF_CACHE && targets->slots[slot].used) {
            prt = targets->slots[slot].rt;
            pw = targets->slots[slot].pw;
            ph = targets->slots[slot].ph;
            shape = targets->slots[slot].shape;
        }
        /* With SMAA, what is shown is the copy of it with its edges smoothed. */
        if (video->smaa_now && gfx->target_smaa) prt = gfx->target_smaa(prt);
        /* A frame a plain menu drew in (the side fill, nv2a_wide.h): the
         * column just inside each 4:3 edge is copied out across that side,
         * when what is shown is a widened frame. */
        if (fill) wide_fill_sides(prt, pw, shape);
        if (strip) wide_fill_strip(prt, pw, ph, shape, strip - 1u);
        g_shown_rt = prt;
        card_mark();
        if (playback_flip) {
            g_shot_rt = prt;
            g_shot_w = pw;
            g_shot_h = ph;
            playback_flip(shot_write);
        }
#if defined(NV2A_GL_USE_SDL)
        if (nv2a_window()) {
            sdl_show(nv2a_gfx_gl_fbo(prt), (int)pw, (int)ph, shape);
        }
#endif
        (void)shape;                    /* only a window asks */
        /* The device's end of the frame: its work is handed to the GPU. */
        gfx->present(prt, pw, ph);
        PROF_ADD(present);
    }

    va = nv2a_gl_resolve(regs->color_offset);
    bpp = (regs->surf_pitch && regs->clip_w) ? regs->surf_pitch / regs->clip_w : 4;
    if (bpp != 2 && bpp != 4) return;
    if (!targets->readback) return;

    /* Reading the frame back into guest memory costs a full-surface transfer
     * and a pipeline stall, every frame. That is the price of letting the
     * rest of the runtime see a finished frame without knowing about GL, and
     * it is worth paying only when something will look at it: with it on, this
     * title managed 133k draws in two minutes, and with it off, 295k.
     *
     * RECOMP_GL_READBACK=n copies every nth frame (0 = never, the default).
     * A capture is scheduled separately and forces a copy for that frame
     * alone, so arming one no longer costs the whole run its speed.
     */
    {
        static int every = -1, dump_shots;
        static const char *pfx;
        static uint32_t dump_after, dump_every, dump_3d, dump_after_tris;
        int dump_due, chars_ok = 1;

        if (every < 0) {
            const char *v = sw_text(SW_RECOMP_GL_READBACK);
            const char *a = sw_text(SW_RECOMP_GL_DUMP_AFTER);
            const char *e = sw_text(SW_RECOMP_GL_DUMP_EVERY);
            const char *t = sw_text(SW_RECOMP_GL_DUMP_3D);
            every = v ? atoi(v) : 0;
            if (every < 0) every = 0;
            pfx = sw_text(SW_RECOMP_GL_DUMP_FB);
            dump_after = a ? (uint32_t)strtoul(a, 0, 0) : 0;
            dump_every = e ? (uint32_t)strtoul(e, 0, 0) : 90;
            dump_3d = t ? (uint32_t)strtoul(t, 0, 0) : 0;
            if (!dump_every) dump_every = 90;
        }
        /* RECOMP_GL_DUMP_TRIS=<n>: wait for a frame that actually has a scene
         * in it. A logo screen is a handful of quads; a level is thousands of
         * triangles, so triangles-per-frame separates the two far better than
         * a flip count guessed in advance. */
        { static uint64_t prev_tris; const char *tris = sw_text(SW_RECOMP_GL_DUMP_TRIS);
          regs->frame_tris = (uint32_t)(regs->tris - prev_tris);
          prev_tris = regs->tris;
          if (tris && *tris) dump_after_tris = (uint32_t)strtoul(tris, 0, 0); }

        /* RECOMP_GL_DARKHUNT_DROP=1: hunt the frame where the picture
         * actually goes dark, instead of one named in advance.
         *
         * Aiming the per-draw hunt by hand needs a frame number, and the only
         * way to get one is a previous run's screenshots -- which are numbered
         * by presents, on a timeline that moves the moment anything changes.
         * Two attempts at this landed on bright frames. The frame worth
         * hunting identifies itself perfectly well: it is the one after the
         * mean brightness falls off a cliff. One 64x48 readback per frame is
         * cheap enough to leave on for a whole run, and the fade lasts long
         * enough that the following frame is still dark, so the per-draw hunt
         * gets a frame in which the darkening is still happening. */
        { const int drop = sw_given(SW_RECOMP_GL_DARKHUNT_DROP); static double prev_mean = -1.0; static int armed;
          const char *dt = sw_text(SW_RECOMP_GL_DARKHUNT_TRIS);
          const int drop_tris = dt ? atoi(dt) : 5000;
          /* Only frames with a scene in them.
           *
           * The first attempt at this armed at present 1095, on a frame with
           * THREE triangles: the boot sequence flashes white and then black,
           * which is a fall from 255 to 0 and tells us nothing. A level frame
           * is tens of thousands of triangles, so requiring a real scene on
           * both sides of the fall removes every logo, flash and fade between
           * menus without needing to know where any of them are. */
          if (drop && !armed && regs->frame_tris >= (uint32_t)drop_tris) {
              static uint8_t strip[64 * 48 * 4];
              double m = 0.0; int q;
              gfx->target_read(targets->rt, 0, (targets->fbo_ph ? targets->fbo_ph : targets->fbo_h) / 2,
                             64, 48, 0, strip);
              for (q = 0; q < 64 * 48; q++)
                  m += strip[q*4] + strip[q*4+1] + strip[q*4+2];
              m /= (64.0 * 48.0 * 3.0);
              if (prev_mean >= 0.0)
                  recomp_log("  [DARK] present %u frame %u mean %.1f"
                                  " (was %.1f) tris %u\n",
                          regs->flips, regs->frames, m, prev_mean, regs->frame_tris);
              if (prev_mean > 25.0 && m < prev_mean * 0.45) {
                  armed = 1;
                  recomp_log("  [DARK] the picture fell from %.1f to %.1f"
                                  " at present %u -- hunting the next frame\n",
                          prev_mean, m, regs->flips);
                  { diag->darkhunt_at = (int)regs->frames + 1; }
              }
              prev_mean = m;
          } }

        draw_log_latch();
        /* RECOMP_GL_DUMP_CHARS=<n>: only frames with at least n big skinned
         * batches in them, which is what a scene with characters in it looks
         * like and a menu or loading screen never does. */
        { const char *c = sw_text(SW_RECOMP_GL_DUMP_CHARS);
          const uint32_t want_chars = c ? (uint32_t)strtoul(c, 0, 0) : 0;
          chars_ok = !want_chars || g_frame_chars_prev >= want_chars; }
        if (diag->dump_burst_left > 0 && pfx && is_frame
         && (regs->frames % (uint32_t)diag->dump_burst_every) == 0 && dump_shots < 72) {
            diag->dump_burst_left--;
            dump_due = 1;
        } else
        dump_due = pfx && dump_shots < dump_max() && chars_ok
                && (dump_after_tris ? regs->frame_tris >= dump_after_tris
                    : dump_3d ? regs->draws_3d >= dump_3d
                    : regs->flips >= dump_after)
                && (regs->flips % dump_every) == 0;
        /* RECOMP_GL_DUMP_SECS=<s>: none before s seconds into the run --
         * flips are no clock, a loading screen runs hundreds a second. */
        { static double t0 = -1.0, after_s = -1.0;
          if (t0 < 0.0) { const char *v = sw_text(SW_RECOMP_GL_DUMP_SECS);
                          t0 = mono_now(); after_s = v ? atof(v) : 0.0; }
          if (dump_due && after_s > 0.0 && mono_now() - t0 < after_s) dump_due = 0; }
        /* RECOMP_GL_DUMP_PAIRS=1: each dump and the frame straight after it. */
        { static int second;
          if (sw_given(SW_RECOMP_GL_DUMP_PAIRS) && is_frame) {
              if (second && pfx && dump_shots < dump_max()) { dump_due = 1; second = 0; }
              else if (dump_due) second = 1;
          } }

        if (!dump_due && (!every || (regs->flips % (uint32_t)every) != 0)) {
            regs->flips++;
            regs->since_present = 0;
            return;
        }
        if (dump_due) {
            diag->world_dump_pending = 1;   /* RECOMP_GL_DUMP_WORLD: next frame's map */
            ring_dump();
            /* Every surface, not just the one that happens to be current: a
             * title that builds its frame off-screen and composites leaves
             * the picture somewhere other than where the capture is pointed,
             * and one image per surface says which. RECOMP_GL_DUMP_SHOWN=1:
             * only what the window is given, for looking at the picture
             * rather than at how it was made. */
            int k;
            const int shown_only = sw_given(SW_RECOMP_GL_DUMP_SHOWN);
            for (k = 0; k < SURF_CACHE && !shown_only; k++) {
                char pf[256];
                static int per_surf[SURF_CACHE];
                if (!targets->slots[k].used) continue;
                snprintf(pf, sizeof pf, "%s_s%d_", pfx, k);
                { uint32_t sw = targets->fbo_w, sh = targets->fbo_h, spw = targets->fbo_pw, sph = targets->fbo_ph;
                  targets->fbo_w = targets->slots[k].w; targets->fbo_h = targets->slots[k].h;
                  targets->fbo_pw = targets->slots[k].pw; targets->fbo_ph = targets->slots[k].ph;
                  dump_fbo(targets->slots[k].rt, pf, &per_surf[k], 72);
                  targets->fbo_w = sw; targets->fbo_h = sh; targets->fbo_pw = spw; targets->fbo_ph = sph; }
            }
            /* And the one the window shows at this flip, under its own name,
             * so a headless run can see what a player would. */
            if (is_frame && nv2a_flip_slot() >= 0 && targets->slots[nv2a_flip_slot()].used) {
                char pf[256];
                static int shown_n;
                int k2 = nv2a_flip_slot();
                uint32_t sw = targets->fbo_w, sh = targets->fbo_h, spw = targets->fbo_pw, sph = targets->fbo_ph;
                snprintf(pf, sizeof pf, "%s_shown_", pfx);
                targets->fbo_w = targets->slots[k2].w; targets->fbo_h = targets->slots[k2].h;
                targets->fbo_pw = targets->slots[k2].pw; targets->fbo_ph = targets->slots[k2].ph;
                dump_fbo(targets->slots[k2].rt, pf, &shown_n, 72);
                /* And the picture the window was given, where anti-aliasing
                 * made it another one: the same frame, before and after. */
                if (g_shown_rt && g_shown_rt != targets->slots[k2].rt) {
                    static int aa_n;
                    snprintf(pf, sizeof pf, "%s_shown_aa_", pfx);
                    dump_fbo(g_shown_rt, pf, &aa_n, 72);
                }
                targets->fbo_w = sw; targets->fbo_h = sh; targets->fbo_pw = spw; targets->fbo_ph = sph;
                recomp_log("  [GL] shown at this flip: slot %d = surface %08X %ux%u (frame %u, %d shown)\n",
                        k2, targets->slots[k2].offset, targets->slots[k2].w, targets->slots[k2].h, regs->frames, shown_n);
            }
            { char nm[256]; FILE *sf;
              snprintf(nm, sizeof nm, "%s_slots_%03d.txt",
                       pfx ? pfx : "dump", dump_shots);
              sf = fopen(nm, "w");
              if (sf) {
                  int s2; uint32_t tot = 0;
                  for (s2 = 0; s2 < SLOTCENSUS_MAX; s2++) tot += g_slot_prev[s2];
                  fprintf(sf, "# frame at present %u, %u draws this frame\n",
                          regs->flips, tot);
                  for (s2 = 0; s2 < SLOTCENSUS_MAX; s2++)
                      if (g_slot_prev[s2])
                          fprintf(sf, "%d %u\n", s2, g_slot_prev[s2]);
                  fclose(sf);
              } }
            dump_shots++;
            /* dump_fbo did its own read; fall through so the guest surface
             * gets the same frame when a copy is also wanted. */
        }
    }

    dst = (uint8_t *)xbox_GetMemoryOffset() + va;
    for (y = 0; y < targets->fbo_h; y++) {
        /* GL's origin is bottom-left and the console's is top-left. */
        const uint8_t *row = targets->readback + (size_t)(targets->fbo_h - 1 - y) * targets->fbo_w * 4;
        uint8_t *out = dst + (size_t)y * regs->surf_pitch;
        if (bpp == 4) {
            memcpy(out, row, (size_t)targets->fbo_w * 4);
        } else {
            for (x = 0; x < targets->fbo_w; x++) {
                uint32_t b = row[x * 4 + 0], g = row[x * 4 + 1], r = row[x * 4 + 2];
                ((uint16_t *)out)[x] = (uint16_t)(((r & 0xF8) << 8)
                                                | ((g & 0xFC) << 3)
                                                | (b >> 3));
            }
        }
    }
    regs->flips++;
    regs->since_present = 0;
}

#if defined(NV2A_GL_USE_SDL)
double nv2a_pump_at(void) { return g_sdl_pump_at; }
double nv2a_pump_before(void) { return g_sdl_pump_before; }
int presenter_running(void) { return nv2a_presenter == 1; }

void presenter_report(void)
{
    if (presenter_running()) ps_line("the whole run", nv2a_present_ps.on, nv2a_present_ps.shown, nv2a_present_ps.dropped);
}
#endif
