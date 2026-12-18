#include <stdlib.h>
/* Race JSRF-style start and stop batches with real VP frames. The third
 * thread reads the trap around a queued restart, then unlinks and resumes
 * through HALTED. No frame between the two idle walks sees an active slot. */
#include <stdio.h>
#include "apu.h"
#include "apu_state.h"

int xa2_lost(void) { return 0; }
int xa2_init(void) { return 0; }
void xa2_shutdown(void) {}
int xa2_is_active(void) { return 0; }
int xa2_submit_samples(const int16_t *samples, int count) { (void)samples; return count; }
int xa2_target_frames(void) { return 0; }
int xa2_fill_error(void) { return 0; }
int xa2_get_buffer_size(void) { return 0; }
int xa2_ring_level(void) { return 0; }
int xa2_ms_since_pull(void) { return 0; }
int xa2_muted(void) { return 0; }

extern MCPXAPUState *g_apu_state;
static MCPXAPUState d;
static uint32_t ram[65536];
enum { VOICES = 0x10000, SLOT = 5, CYCLES = 32 };
#define STATE ram[(VOICES + SLOT * NV_PAVS_SIZE + NV_PAVS_VOICE_PAR_STATE) / 4]
#define ACTIVE NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE
#define RD(off) ((uint32_t)mcpx_apu_mmio_read(&d, (off), 4))
#define WR(off, value) mcpx_apu_mmio_write(&d, (off), (value), 4)
#define PIO(m) (0x20000u + NV1BA0_PIO_##m)
#define REQUIRE(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static void start(void)
{
    WR(PIO(SET_CURRENT_VOICE), SLOT);
    WR(PIO(VOICE_LOCK), 1);
    WR(PIO(SET_VOICE_CFG_FMT), 0xA200E000); /* looping mono ADPCM */
    WR(PIO(SET_VOICE_CFG_BUF_EBO), 4095);
    WR(PIO(SET_ANTECEDENT_VOICE), NV1BA0_PIO_SET_ANTECEDENT_VOICE_LIST_3D_TOP << 16);
    WR(PIO(VOICE_ON), SLOT);
    WR(PIO(VOICE_PAUSE), SLOT);
    WR(PIO(VOICE_LOCK), 0);
}

static void frame(void)
{
    float bins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME] = {0};
    qemu_mutex_lock(&d.lock);
    mcpx_apu_vp_frame(&d, bins);
    qemu_mutex_unlock(&d.lock);
}

/* Coordinate batches without holding the frame lock. */
static QemuMutex gate;
static QemuCond changed;
static unsigned command, completed;
static void advance(unsigned *counter, unsigned value)
{
    qemu_mutex_lock(&gate);
    *counter = value;
    qemu_cond_broadcast(&changed);
    qemu_mutex_unlock(&gate);
}
static void wait_for(unsigned *counter, unsigned value)
{
    qemu_mutex_lock(&gate);
    while (*counter < value) qemu_cond_wait(&changed, &gate);
    qemu_mutex_unlock(&gate);
}
static void *processor(void *arg)
{
    (void)arg;
    for (unsigned i = 1; i <= 2 * CYCLES; i++) {
        wait_for(&command, i);
        for (unsigned j = 0; j < 8; j++) frame();
        advance(&completed, i);
    }
    return NULL;
}

static unsigned trapped, queued, resumed;
static void acknowledge(void)
{
    WR(NV_PAPU_TVL3D, 0xffff);
    WR(NV_PAPU_FECTL, NV_PAPU_FECTL_FEMETHMODE_HALTED);
    REQUIRE(!(STATE & ACTIVE));
    WR(NV_PAPU_FECTL, NV_PAPU_FECTL_FEMETHMODE_FREE_RUNNING);
}
static void *handler(void *arg)
{
    (void)arg;
    for (unsigned i = 1; i <= CYCLES; i++) {
        wait_for(&trapped, i);
        REQUIRE(RD(NV_PAPU_FEDECMETH) == SE2FE_IDLE_VOICE);
        wait_for(&queued, i);
        REQUIRE(RD(NV_PAPU_FEDECPARAM) == SLOT);
        REQUIRE(d.vp.generation[SLOT] == 2 * i - 1);
        mcpx_apu_voice_owner(SLOT, 0x80001234);
        acknowledge();
        advance(&resumed, i);
    }
    return NULL;
}

static void cycles(void)
{
    QemuThread vp, isr;
    qemu_thread_create(&vp, "vp", processor, NULL, QEMU_THREAD_JOINABLE);
    qemu_thread_create(&isr, "handler", handler, NULL, QEMU_THREAD_JOINABLE);
    for (unsigned i = 1; i <= CYCLES; i++) {
        advance(&command, 2 * i - 1);
        start();
        wait_for(&completed, 2 * i - 1);
        frame();
        REQUIRE(STATE & ACTIVE);
        REQUIRE(!(RD(NV_PAPU_FECTL) & NV_PAPU_FECTL_FEMETHMODE));
        advance(&command, 2 * i);
        WR(PIO(VOICE_OFF), SLOT);
        wait_for(&completed, 2 * i);
        frame();
        REQUIRE(!(STATE & ACTIVE));
        REQUIRE((RD(NV_PAPU_FECTL) & NV_PAPU_FECTL_FEMETHMODE) == NV_PAPU_FECTL_FEMETHMODE_TRAPPED);
        advance(&trapped, i);
        mcpx_apu_voice_request(73);
        start();
        WR(PIO(VOICE_OFF), SLOT);
        mcpx_apu_voice_request(0);
        REQUIRE(RD(PIO(FREE)) == 4096 - 9 * 4);
        advance(&queued, i);
        wait_for(&resumed, i);
        REQUIRE(RD(PIO(FREE)) == 4096 && !(STATE & ACTIVE));
        REQUIRE(d.vp.generation[SLOT] == 2 * i);
        frame();
        REQUIRE(RD(NV_PAPU_FEDECMETH) == SE2FE_IDLE_VOICE);
        REQUIRE(RD(NV_PAPU_FEDECPARAM) == SLOT);
        acknowledge();
        frame();
        REQUIRE(!(RD(NV_PAPU_FECTL) & NV_PAPU_FECTL_FEMETHMODE));
    }
    qemu_thread_join(&isr);
    qemu_thread_join(&vp);
}

int main(int argc, char **argv)
{
    (void)argv;
    g_apu_state = &d;
    g_apu_ram_ptr = (uint8_t *)ram;
    g_apu_window_only = 1;
    qemu_mutex_init(&d.lock);
    qemu_cond_init(&d.cond);
    qemu_mutex_init(&gate);
    qemu_cond_init(&changed);
    mcpx_apu_vp_init(&d);
    WR(NV_PAPU_VPVADDR, VOICES);
    WR(NV_PAPU_FENADDR, 0x20000);
    WR(NV_PAPU_TVL2D, 0xffff);
    WR(NV_PAPU_TVL3D, 0xffff);
    WR(NV_PAPU_TVLMP, 0xffff);
    WR(NV_PAPU_FETFORCE1, NV_PAPU_FETFORCE1_SE2FE_IDLE_VOICE);
    if (argc == 1) {
        cycles();
    } else {
        start();
        WR(PIO(VOICE_OFF), SLOT);
        frame();
        REQUIRE(RD(NV_PAPU_FEDECPARAM) == SLOT);
        STATE |= ACTIVE; /* inject the impossible state after a genuine trap */
        fprintf(stderr, "injected\n");
        REQUIRE(RD(NV_PAPU_FEDECPARAM) == SLOT);
        REQUIRE(RD(NV_PAPU_FEDECPARAM) == SLOT);
        REQUIRE(STATE & ACTIVE);
    }
    mcpx_apu_vp_finalize(&d);
    qemu_cond_destroy(&changed);
    qemu_mutex_destroy(&gate);
    qemu_cond_destroy(&d.cond);
    qemu_mutex_destroy(&d.lock);
    return 0;
}
