/* One 16-bit voice in guest memory, played by the voice processor alone. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "apu_state.h"
#include "apu.h"

extern MCPXAPUState *g_apu_state;
void mcpx_apu_vp_write(void *, hwaddr, uint64_t, unsigned int);
int apu_capture_start(void);

/* No SDL output, as in apu_debug_line. */
int xa2_init(void) { return 0; }
void xa2_shutdown(void) {}
int xa2_is_active(void) { return 0; }
int xa2_submit_samples(const int16_t *samples, int count) { (void)samples; return count; }
int xa2_get_buffer_size(void) { return 0; }
int xa2_ring_level(void) { return 0; }
int xa2_ms_since_pull(void) { return 0; }
int xa2_muted(void) { return 0; }

#define CHECK(test, ...) do { if (!(test)) { \
    fprintf(stderr, "apu_capture_cursor line %d: %s failed: ", __LINE__, #test); \
    fprintf(stderr, __VA_ARGS__); \
    fputc('\n', stderr); \
    exit(EXIT_FAILURE); \
} } while (0)

enum {
    VOICE = 0x44,
    END_LIST = UINT16_MAX, /* all ones in the next handle */
    RING = 16384,          /* CRI's, in source frames of a channel */
    PITCH_OCTAVE = 4096,   /* the pitch register's units in an octave */
    PITCH_44100 = -501,    /* 4096 * log2(44100 / 48000) */
    PAGE = 4096
};
static MCPXAPUState d;
static struct {
    uint32_t voice[MCPX_HW_MAX_VOICES][NV_PAVS_SIZE / sizeof(uint32_t)];
    uint32_t pages[RING * sizeof(int16_t) / PAGE][2]; /* the voice's address table */
    int16_t source[RING];
    uint8_t notify[16 * (MCPX_HW_NOTIFIER_BASE_OFFSET + MCPX_HW_MAX_VOICES * MCPX_HW_NOTIFIER_COUNT)];
} ram __attribute__((aligned(PAGE)));

#define PAR(name) ram.voice[VOICE][NV_PAVS_VOICE_##name / sizeof(uint32_t)]

static uint32_t offset(void)
{
    return PAR(PAR_OFFSET) & NV_PAVS_VOICE_PAR_OFFSET_CBO;
}

static void move(uint32_t to)
{
    PAR(PAR_OFFSET) = (PAR(PAR_OFFSET) & ~(uint32_t)NV_PAVS_VOICE_PAR_OFFSET_CBO) | to;
}

static int playing(void)
{
    return (PAR(PAR_STATE) & NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE) != 0;
}

/* Starts the voice from a frame of its source, as DirectSound does: the
 * voice on, which puts its offset to 0, then its offset. */
static void start(uint32_t from, int pitch, int loop)
{
    d.regs[NV_PAPU_TVL2D] = END_LIST;
    PAR(CFG_FMT) = NV_PAVS_VOICE_CFG_FMT_SAMPLE_SIZE_S16 << 28
        | (uint32_t)NV_PAVS_VOICE_CFG_FMT_CONTAINER_SIZE_B16 << 30
        | (loop ? NV_PAVS_VOICE_CFG_FMT_LOOP : 0);
    PAR(PAR_NEXT) = RING - 1;
    PAR(TAR_PITCH_LINK) = (uint32_t)pitch << 16 | END_LIST;
    d.regs[NV_PAPU_FEAV] = 0;
    SET_MASK(d.regs[NV_PAPU_FEAV], NV_PAPU_FEAV_LST, 1); /* the 2D list, at its top */
    mcpx_apu_vp_write(&d, NV1BA0_PIO_VOICE_ON, VOICE, sizeof(uint32_t));
    CHECK(playing() && d.regs[NV_PAPU_TVL2D] == VOICE, "the voice did not start");
    move(from);
}

static void frame(void)
{
    float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME] = {0};
    qemu_mutex_lock(&d.lock);
    mcpx_apu_vp_frame(&d, mixbins);
    qemu_mutex_unlock(&d.lock);
}

static uint32_t played(uint32_t from, uint64_t frames, int pitch)
{
    double step = pow(2.0, (double)pitch / PITCH_OCTAVE);
    return (uint32_t)(((uint64_t)from + (uint64_t)(frames * NUM_SAMPLES_PER_FRAME * step)) % RING);
}

static const int pitches[] = { PITCH_44100, PITCH_OCTAVE, -PITCH_OCTAVE, 0 };

/* A minute of the ring, from starts that end a read of 128 just before,
 * at and past the ring's last frame. */
static void loop(void)
{
    enum { FRAMES = 60 * 1500 };
    static const uint32_t starts[] = { 0, 1, RING - 1, RING - RS_CHUNK - 1, RING - RS_CHUNK };
    for (size_t p = 0; p < ARRAY_SIZE(pitches); p++)
        for (size_t s = 0; s < ARRAY_SIZE(starts); s++) {
            start(starts[s], pitches[p], 1);
            for (int n = 1; n <= FRAMES; n++) {
                frame();
                uint32_t want = played(starts[s], n, pitches[p]);
                CHECK(offset() == want, "pitch %d from %u, frame %d: offset %u, played to %u",
                      pitches[p], starts[s], n, offset(), want);
            }
            mcpx_apu_vp_write(&d, NV1BA0_PIO_VOICE_OFF, VOICE, sizeof(uint32_t));
        }
}

/* Stopped and started from its offset, as a paused stream is, the voice
 * plays every source frame once. */
static void restart(void)
{
    uint32_t at = 0;
    for (int stops = 1; stops <= 200; stops++) {
        start(at, PITCH_44100, 1);
        int frames = 1 + stops % 7;
        for (int n = 0; n < frames; n++) frame();
        uint32_t want = played(at, frames, PITCH_44100);
        mcpx_apu_vp_write(&d, NV1BA0_PIO_VOICE_OFF, VOICE, sizeof(uint32_t));
        CHECK(offset() == want, "stop %d: offset %u, played to %u", stops, offset(), want);
        at = offset();
    }
}

static void moved(void)
{
    enum { TO = 5000 };
    start(0, PITCH_44100, 1);
    for (int n = 0; n < 10; n++) frame();
    move(TO);
    for (int n = 1; n <= 100; n++) {
        frame();
        CHECK(offset() == played(TO, n, PITCH_44100), "frame %d: offset %u", n, offset());
    }
}

/* The voice is off after the frame that plays its last source frame, and no
 * sooner: a read of 128 ended it as soon as it held that frame. */
static void end(void)
{
    for (size_t p = 0; p < ARRAY_SIZE(pitches); p++) {
        double step = pow(2.0, (double)pitches[p] / PITCH_OCTAVE);
        int last = (int)ceil((RING - 1) / (NUM_SAMPLES_PER_FRAME * step)), n = 0;
        start(0, pitches[p], 0);
        while (playing() && n <= last) {
            frame();
            n++;
        }
        CHECK(n == last, "pitch %d: ended in frame %d, not %d", pitches[p], n, last);
        CHECK(offset() == RING - 1, "pitch %d: ended at %u", pitches[p], offset());
    }
}

static void play(void)
{
    start(0, PITCH_44100, 1);
    for (int n = 1; n <= 1000; n++) {
        frame();
        CHECK(offset() % RS_CHUNK == 0, "frame %d: offset %u", n, offset());
    }
}

int main(int argc, char **argv)
{
    CHECK(argc == 2, "no case");
    g_apu_state = g_state = &d;
    g_apu_window_only = 1;
    g_apu_ram_ptr = d.ram_ptr = (uint8_t *)&ram;
    qemu_mutex_init(&d.lock);
    qemu_cond_init(&d.cond);
    mcpx_apu_vp_init(&d);
    mcpx_apu_dsp_init(&d);
    d.regs[NV_PAPU_VPSGEADDR] = (uint32_t)offsetof(__typeof__(ram), pages);
    d.regs[NV_PAPU_FENADDR] = (uint32_t)offsetof(__typeof__(ram), notify);
    for (size_t i = 0; i < ARRAY_SIZE(ram.pages); i++)
        ram.pages[i][0] = (uint32_t)(offsetof(__typeof__(ram), source) + i * PAGE);
    d.regs[NV_PAPU_TVL2D] = d.regs[NV_PAPU_TVL3D] = d.regs[NV_PAPU_TVLMP] = END_LIST;
    d.regs[NV_PAPU_SECTL] = NV_PAPU_SECTL_XCNTMODE;
    /* Trapped: an idle voice is not reported, and nobody would take it. */
    d.regs[NV_PAPU_FECTL] = NV_PAPU_FECTL_FEMETHMODE_TRAPPED;
    static const struct { const char *name; void (*run)(void); } cases[] = {
        { "loop", loop }, { "restart", restart }, { "moved", moved }, { "end", end }, { "play", play },
    };
    if (strcmp(argv[1], "play")) CHECK(apu_capture_start(), "no capture");
    for (size_t i = 0; i < ARRAY_SIZE(cases); i++)
        if (!strcmp(argv[1], cases[i].name)) {
            cases[i].run();
            return EXIT_SUCCESS;
        }
    return EXIT_FAILURE;
}
