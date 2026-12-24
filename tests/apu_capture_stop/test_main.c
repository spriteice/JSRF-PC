/* A real VP list and trap, with no guest, device or frame thread. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "apu_state.h"
#include "apu.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif

extern MCPXAPUState *g_apu_state;
void mcpx_apu_vp_write(void *, hwaddr, uint64_t, unsigned int);
int mcpx_apu_irq_pending_global(void);
int apu_capture_start(void);
int apu_capture_pass(uint32_t tick, FILE *out);
int apu_capture_armed(void) __attribute__((weak));
int apu_capture_early_frame(void) __attribute__((weak));

/* No SDL output, as in apu_debug_line. */
int xa2_init(void) { return 0; }
void xa2_shutdown(void) {}
int xa2_is_active(void) { return 0; }
int xa2_submit_samples(const int16_t *samples, int count) { (void)samples; return count; }
int xa2_get_buffer_size(void) { return 0; }
int xa2_ring_level(void) { return 0; }
int xa2_ms_since_pull(void) { return 0; }
int xa2_muted(void) { return 0; }

#define CHECK(test) do { if (!(test)) { \
    fprintf(stderr, "apu_capture_stop line %d: %s failed\n", __LINE__, #test); \
    exit(EXIT_FAILURE); \
} } while (0)

enum {
    MUSIC = 0x44, /* the voice CRI stops in the attract demo */
    OTHER = MUSIC + 1,
    END_LIST = UINT16_MAX, /* all ones in the next handle */
    NOTIFY_BYTES = 16,     /* set_notify_status writes the last two bytes */
    RATE = 48000,          /* mixer samples per second */
    STEREO = 2
};
/* One NTSC step lasts 1001/60000 s. Round only at a pass boundary. */
#define END(tick) (((tick) + 1) * RATE * 1001 / 60000)
static MCPXAPUState d;
static struct {
    uint32_t voice[MCPX_HW_MAX_VOICES][NV_PAVS_SIZE / sizeof(uint32_t)];
    uint8_t notify[NOTIFY_BYTES * (MCPX_HW_NOTIFIER_BASE_OFFSET +
                                  MCPX_HW_MAX_VOICES * MCPX_HW_NOTIFIER_COUNT)];
} ram;
static int16_t ramp[END(2) + NUM_SAMPLES_PER_FRAME];

static void link_voice(unsigned list, unsigned v)
{
    d.regs[list] = v;
    /* Active but paused so it needs no source data and the mixer ramp
     * below is the entire output. */
    ram.voice[v][NV_PAVS_VOICE_PAR_STATE / sizeof(uint32_t)] =
        NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE | NV_PAVS_VOICE_PAR_STATE_PAUSED;
    ram.voice[v][NV_PAVS_VOICE_TAR_PITCH_LINK / sizeof(uint32_t)] = END_LIST;
}

static void stop(unsigned v)
{
    mcpx_apu_vp_write(&d, NV1BA0_PIO_VOICE_OFF, v, sizeof(uint32_t));
}

static void no_frame(void)
{
    static uint32_t regs[ARRAY_SIZE(d.regs)];
    int before = d.ep_frame_div;
    memcpy(regs, d.regs, sizeof regs);
    CHECK(!apu_capture_early_frame());
    CHECK(!apu_capture_armed() && d.ep_frame_div == before);
    CHECK(!memcmp(regs, d.regs, sizeof regs));
}

static void report(unsigned v)
{
    int before = d.ep_frame_div;
    CHECK(apu_capture_armed() && apu_capture_early_frame());
    CHECK(d.ep_frame_div == before + 1);
    CHECK((d.regs[NV_PAPU_FECTL] & NV_PAPU_FECTL_FEMETHMODE) ==
          NV_PAPU_FECTL_FEMETHMODE_TRAPPED);
    CHECK(d.regs[NV_PAPU_FEDECMETH] == SE2FE_IDLE_VOICE);
    CHECK(d.regs[NV_PAPU_FEDECPARAM] == v);
    CHECK(mcpx_apu_irq_pending_global());
}

static void resume_front_end(void)
{
    mcpx_apu_mmio_write(&d, NV_PAPU_FECTL, NV_PAPU_FECTL_FEMETHMODE_FREE_RUNNING, sizeof(uint32_t));
    mcpx_apu_mmio_write(&d, NV_PAPU_ISTS, d.regs[NV_PAPU_ISTS], sizeof(uint32_t));
    CHECK(!mcpx_apu_irq_pending_global());
}

static void pass(FILE *out, int tick)
{
    CHECK(apu_capture_pass(tick, out));
    CHECK(ftell(out) == (long)(END(tick) * STEREO * sizeof(int16_t)));
    /* The frames whose time has passed, never one ahead: the next pass's
     * guest code reads its voices' offsets after just these. */
    CHECK(d.ep_frame_div == END(tick) / NUM_SAMPLES_PER_FRAME);
}

/* Another thread that lowers IRQL between this thread's VOICE_OFF and its
 * own drop must not take the request: the frame belongs at the stopping
 * thread's drop, whatever the other threads do meanwhile. */
static int other_armed, other_made;

static void other_thread(void)
{
    int before = d.ep_frame_div;
    other_armed = apu_capture_armed();
    other_made = apu_capture_early_frame() || d.ep_frame_div != before;
}

#ifdef _WIN32
static DWORD WINAPI other_thread_main(LPVOID unused) { (void)unused; other_thread(); return 0; }
#else
static void *other_thread_main(void *unused) { (void)unused; other_thread(); return NULL; }
#endif

static void other_thread_takes_nothing(void)
{
#ifdef _WIN32
    HANDLE thread = CreateThread(NULL, 0, other_thread_main, NULL, 0, NULL);
    CHECK(thread && WaitForSingleObject(thread, INFINITE) == WAIT_OBJECT_0);
    CloseHandle(thread);
#else
    pthread_t thread;
    CHECK(!pthread_create(&thread, NULL, other_thread_main, NULL));
    CHECK(!pthread_join(thread, NULL));
#endif
    CHECK(!other_armed && !other_made && apu_capture_armed());
}

/* Keep the voice linked while the handler clears each trap. */
static void fill_pass(int tick)
{
    while (d.ep_frame_div < END(tick) / NUM_SAMPLES_PER_FRAME) {
        report(MUSIC);
        resume_front_end();
    }
}

int main(int argc, char **argv)
{
    if (!apu_capture_armed || !apu_capture_early_frame) {
        fprintf(stderr, "apu_capture_stop: missing early frame for VOICE_OFF\n");
        return EXIT_FAILURE;
    }
    int budget = argc > 2 && !strcmp(argv[2], "budget");
    FILE *out = fopen(argv[1], "w+b");
    CHECK(out);
    g_apu_state = g_state = &d;
    g_apu_window_only = 1;
    g_apu_ram_ptr = d.ram_ptr = (uint8_t *)&ram;
    qemu_mutex_init(&d.lock);
    qemu_cond_init(&d.cond);
    mcpx_apu_vp_init(&d);
    mcpx_apu_dsp_init(&d);
    d.regs[NV_PAPU_FENADDR] = sizeof ram.voice;
    d.regs[NV_PAPU_TVL3D] = d.regs[NV_PAPU_TVLMP] = END_LIST;
    d.regs[NV_PAPU_SECTL] = NV_PAPU_SECTL_XCNTMODE;
    d.regs[NV_PAPU_FECTL] = NV_PAPU_FECTL_FEMETHMODE_FREE_RUNNING;
    d.regs[NV_PAPU_FETFORCE1] = NV_PAPU_FETFORCE1_SE2FE_IDLE_VOICE;
    d.regs[NV_PAPU_IEN] = NV_PAPU_ISTS_GINTSTS | NV_PAPU_ISTS_FETINTSTS;
    link_voice(NV_PAPU_TVL2D, MUSIC);
    stop(MUSIC);
    CHECK(!apu_capture_armed());
    no_frame();
    CHECK(apu_capture_start());
    no_frame(); /* still idle, but no VOICE_OFF since capture began */

    for (size_t i = 0; i < ARRAY_SIZE(ramp); i++) ramp[i] = (int16_t)(i + 1);
    int slot = apu_mixer_alloc_voice();
    APUMixerVoice *mix = apu_mixer_get_voice(slot);
    CHECK(mix);
    mix->pcm_data = ramp;
    mix->pcm_bytes = sizeof ramp;
    mix->num_channels = 1;
    mix->sample_rate = RATE;
    apu_mixer_play(slot, 0);
    link_voice(NV_PAPU_TVL2D, MUSIC);
    if (budget) {
        /* Pass 0 fits a whole number of frames exactly. Once the voice
         * retires, an empty budget alone must not fail the capture. */
        stop(MUSIC);
        fill_pass(0);
        d.regs[NV_PAPU_TVL2D] = END_LIST;
        no_frame();
        link_voice(NV_PAPU_TVL2D, MUSIC);
    }
    pass(out, 0);
    if (argc > 2 && !strcmp(argv[2], "skip")) {
        apu_capture_pass(2, out);
        CHECK(0 && "accepted a skipped pass");
    }
    stop(MUSIC);
    CHECK(!mcpx_apu_irq_pending_global());
    other_thread_takes_nothing();
    report(MUSIC);
    d.regs[NV_PAPU_TVL2D] = END_LIST;
    resume_front_end();
    no_frame();
    pass(out, 1);

    link_voice(NV_PAPU_TVL3D, MUSIC);
    stop(MUSIC);
    if (budget) {
        /* Pass 1 left a partial frame, so one fewer whole frame fits. */
        fill_pass(2);
        fprintf(stderr, "budget full\n");
        apu_capture_early_frame();
        CHECK(0 && "did not fail at the pass boundary");
    }
    link_voice(NV_PAPU_TVLMP, OTHER);
    stop(OTHER);
    report(MUSIC);
    d.regs[NV_PAPU_TVL3D] = END_LIST;
    resume_front_end();
    report(OTHER);
    d.regs[NV_PAPU_TVLMP] = END_LIST;
    resume_front_end();
    no_frame();
    pass(out, 2);

    /* A request alone cannot make a report. Each failed check disarms. */
    link_voice(NV_PAPU_TVL2D, MUSIC);
    stop(MUSIC);
    d.regs[NV_PAPU_SECTL] = NV_PAPU_SECTL_XCNTMODE_OFF;
    no_frame();
    d.regs[NV_PAPU_SECTL] = NV_PAPU_SECTL_XCNTMODE;
    stop(MUSIC);
    d.regs[NV_PAPU_FECTL] = NV_PAPU_FECTL_FEMETHMODE_TRAPPED;
    no_frame();
    resume_front_end();
    stop(MUSIC);
    d.regs[NV_PAPU_FETFORCE1] = 0;
    no_frame();
    d.regs[NV_PAPU_FETFORCE1] = NV_PAPU_FETFORCE1_SE2FE_IDLE_VOICE;
    stop(MUSIC);
    link_voice(NV_PAPU_TVL2D, MUSIC); /* active again before lowering */
    no_frame();

    /* Every sample identifies its place, after the first frame's silence,
     * including the previous frame's tail, each held frame and the first
     * frame made at the end of a pass. */
    rewind(out);
    for (int i = 0; i < END(2); i++) {
        int16_t pair[STEREO];
        CHECK(fread(pair, sizeof pair, 1, out) == 1);
        int16_t want = i < NUM_SAMPLES_PER_FRAME ? 0 : ramp[i - NUM_SAMPLES_PER_FRAME];
        CHECK(pair[0] == want && pair[1] == want);
    }
    CHECK(!fclose(out));
    apu_mixer_free_voice(slot);
    free(d.gp.dsp);
    free(d.ep.dsp);
    qemu_cond_destroy(&d.cond);
    qemu_mutex_destroy(&d.lock);
    return 0;
}
