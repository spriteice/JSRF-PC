/* The same production units as apu_backend_line, with no audio output. */
#include <stdio.h>
#include "apu_state.h"
#include "apu.h"

int mcpx_apu_irq_pending(MCPXAPUState *d);
int xa2_lost(void) { return 0; }
static int opens, closes;
int xa2_init(void) { opens++; return 1; }
void xa2_shutdown(void) { closes++; }
int xa2_is_active(void) { return opens != closes; }
int xa2_submit_samples(const int16_t *samples, int count) { (void)samples; return count; }
int xa2_target_frames(void) { return 0; }
int xa2_fill_error(void) { return 0; }
int xa2_get_buffer_size(void) { return 0; }
int xa2_ring_level(void) { return 0; }
int xa2_ms_since_pull(void) { return 0; }
int xa2_muted(void) { return 0; }

static MCPXAPUState d;
static uint32_t ram[65536];
#define RD(off) ((uint32_t)mcpx_apu_mmio_read(&d, (off), 4))
#define WR(off, bits) mcpx_apu_mmio_write(&d, (off), (bits), 4)
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 1; } } while (0)

/* Race acknowledgement against another source, then check both bits.
 * Neither operation can legally change the other's bit. */
static void *notify(void *opaque)
{
    MCPXAPUState *state = opaque;
    for (int i = 0; i < 4096; ++i) {
        mcpx_apu_mmio_write(state, NV_PAPU_FEMEMADDR + 1, 0xAB, 1);
        qatomic_or(&state->regs[NV_PAPU_ISTS], NV_PAPU_ISTS_FENINTSTS);
    }
    return NULL;
}

/* A frame may change the envelope and NEW bit in the same word as
 * ACTIVE. Race it against OFF under TSan, then retire two voices while
 * the first stays linked. No sleep or particular interleaving needed. */
static void *mix(void *arg)
{
    MCPXAPUState *state = arg;
    for (int i = 0; i < 512; i++) {
        float bins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME] = {0};
        qemu_mutex_lock(&state->lock);
        mcpx_apu_vp_frame(state, bins);
        qemu_mutex_unlock(&state->lock);
    }
    return NULL;
}

#define PIO(m) (0x20000u + NV1BA0_PIO_##m)
static int voice_cases(void)
{
    QemuThread thread;
    const uint32_t voices = 0x10000;
    const uint32_t active = NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE;
    uint32_t *state = &ram[(voices + 68 * NV_PAVS_SIZE + NV_PAVS_VOICE_PAR_STATE) / 4];
    g_apu_window_only = 1;
    WR(NV_PAPU_VPVADDR, voices);
    WR(NV_PAPU_FENADDR, 0x20000);
    WR(NV_PAPU_TVL2D, 0xffff);
    WR(NV_PAPU_TVL3D, 0xffff);
    WR(NV_PAPU_TVLMP, 0xffff);
    WR(PIO(SET_ANTECEDENT_VOICE), NV1BA0_PIO_SET_ANTECEDENT_VOICE_LIST_2D_TOP << 16);
    ram[(voices + 68 * NV_PAVS_SIZE + NV_PAVS_VOICE_CFG_FMT) / 4] = NV_PAVS_VOICE_CFG_FMT_LOOP;
    WR(PIO(VOICE_ON), 68);
    CHECK((*state & active) && RD(NV_PAPU_TVL2D) == 68);
    qemu_thread_create(&thread, "vp", mix, &d, QEMU_THREAD_JOINABLE);
    WR(PIO(VOICE_OFF), 68);
    qemu_thread_join(&thread);
    CHECK(!(*state & active));
    WR(PIO(VOICE_ON), 69);
    WR(PIO(VOICE_OFF), 69);
    WR(NV_PAPU_FETFORCE1, NV_PAPU_FETFORCE1_SE2FE_IDLE_VOICE);
    mix(&d);
    CHECK(RD(NV_PAPU_FEDECMETH) == SE2FE_IDLE_VOICE && RD(NV_PAPU_FEDECPARAM) == 69);
    WR(PIO(SET_CURRENT_VOICE), 68);
    WR(PIO(VOICE_LOCK), 1);
    CHECK(!d.vp.voice_locked[1] && RD(PIO(FREE)) == 0x1000 - 8);
    WR(NV_PAPU_FECTL, NV_PAPU_FECTL_FEMETHMODE_HALTED);
    CHECK(!d.vp.voice_locked[1]);
    WR(NV_PAPU_FECTL, NV_PAPU_FECTL_FEMETHMODE_FREE_RUNNING);
    CHECK(d.vp.voice_locked[1] == (1u << 4) && RD(PIO(FREE)) == 0x1000);
    WR(PIO(VOICE_LOCK), 0);
    mix(&d);
    CHECK(RD(NV_PAPU_FEDECPARAM) == 68);
    WR(NV_PAPU_FECTL, NV_PAPU_FECTL_FEMETHMODE_FREE_RUNNING);
    mix(&d);
    CHECK(!(RD(NV_PAPU_FECTL) & NV_PAPU_FECTL_FEMETHMODE));
    WR(NV_PAPU_TVL2D, 0xffff);
    WR(PIO(VOICE_ON), 68);
    WR(PIO(VOICE_OFF), 68);
    mix(&d);
    CHECK((RD(NV_PAPU_FECTL) & NV_PAPU_FECTL_FEMETHMODE) == NV_PAPU_FECTL_FEMETHMODE_TRAPPED);
    return 0;
}

int main(void)
{
    QemuThread thread;
    const uint32_t global = NV_PAPU_ISTS_GINTSTS;
    const uint32_t trap = NV_PAPU_ISTS_FETINTSTS;
    const uint32_t notify_bit = NV_PAPU_ISTS_FENINTSTS;
    const uint32_t select_voice = 0x20000 + NV1BA0_PIO_SET_CURRENT_VOICE;
    g_apu_ram_ptr = (uint8_t *)ram;
    qemu_mutex_init(&d.lock);
    qemu_cond_init(&d.cond);
    mcpx_apu_vp_init(&d);
    d.pause_requested = true;
    WR(NV_PAPU_IEN, global | trap);
    WR(NV_PAPU_FECTL, NV_PAPU_FECTL_FEMETHMODE_HALTED);
    WR(NV_PAPU_SECTL, NV_PAPU_SECTL_XCNTMODE);
    CHECK(!mcpx_apu_irq_pending(&d) && !RD(NV_PAPU_ISTS) && d.pause_requested);
    mcpx_apu_mmio_write(&d, NV_PAPU_FECTL, NV_PAPU_FECTL_FEMETHMODE_TRAPPED, 1);
    CHECK(!d.pause_requested && mcpx_apu_irq_pending(&d));
    WR(NV_PAPU_ISTS, UINT32_MAX);
    CHECK(RD(NV_PAPU_ISTS) == (global | trap));
    WR(NV_PAPU_IEN, trap);
    CHECK(!mcpx_apu_irq_pending(&d) && RD(NV_PAPU_ISTS) == trap);
    WR(NV_PAPU_FECTL, NV_PAPU_FECTL_FEMETHMODE_FREE_RUNNING);
    CHECK(!RD(NV_PAPU_ISTS));

    /* A single store can acknowledge one byte and change the enable
     * byte next door. Only the enabled source contributes to GINTSTS. */
    qatomic_or(&d.regs[NV_PAPU_ISTS], 0x40000000u | notify_bit);
    mcpx_apu_mmio_write(&d, NV_PAPU_ISTS + 3, ((global | notify_bit) << 8) | 0x40, 2);
    CHECK(RD(NV_PAPU_ISTS) == (global | notify_bit) && mcpx_apu_irq_pending(&d));
    WR(NV_PAPU_ISTS, global);
    CHECK(mcpx_apu_irq_pending(&d));
    WR(NV_PAPU_ISTS, notify_bit);
    CHECK(!mcpx_apu_irq_pending(&d));
    qatomic_or(&d.regs[NV_PAPU_ISTS], NV_PAPU_ISTS_FEVINTSTS);
    qemu_thread_create(&thread, "notify", notify, &d, QEMU_THREAD_JOINABLE);
    for (int i = 0; i < 4096; ++i) {
        mcpx_apu_mmio_write(&d, NV_PAPU_FEMEMADDR, 0xCD, 1);
        WR(NV_PAPU_ISTS, NV_PAPU_ISTS_FEVINTSTS);
    }
    qemu_thread_join(&thread);
    CHECK(RD(NV_PAPU_FEMEMADDR) == 0xABCD);
    CHECK(RD(NV_PAPU_ISTS) == (global | notify_bit));

    WR(NV_PAPU_FEMEMADDR, 0x80000004u);
    WR(NV_PAPU_FEMEMDATA, 0x12345678u);
    mcpx_apu_mmio_write(&d, NV_PAPU_FEMEMDATA + 1, 0xABCD, 2);
    CHECK(ram[1] == 0x12ABCD78u && RD(NV_PAPU_FEMEMDATA) == ram[1]);
    for (unsigned i = 0; i < 6; i++) WR(NV_PAPU_XGSLIM, 2048);
    CHECK(RD(NV_PAPU_XGSLIM) == 2048);
    WR(NV_PAPU_XGSCNT, 0);
    WR(NV_PAPU_XGSCNT, UINT32_MAX);
    CHECK(!d.regs[NV_PAPU_XGSCNT]);
    WR(select_voice, 5);
    WR(NV_PAPU_FEDECPARAM, 9);
    WR(0x20000 + NV1BA0_PIO_FREE, 0);
    CHECK(RD(NV_PAPU_FEDECPARAM) == 5 && RD(NV_PAPU_FECV) == 5);
    CHECK(mcpx_apu_mmio_read(&d, 0x20000 + NV1BA0_PIO_FREE + 1, 1) == 0x10);
    WR(NV_PAPU_FECTL, NV_PAPU_FECTL_FEMETHMODE_TRAPPED);
    WR(select_voice, 7);
    CHECK(RD(NV_PAPU_FEDECPARAM) == 5 && RD(NV_PAPU_FECV) == 5);
    WR(NV_PAPU_FECTL, NV_PAPU_FECTL_FEMETHMODE_FREE_RUNNING);
    CHECK(RD(NV_PAPU_FECV) == 7);
    CHECK(voice_cases() == 0);
    /* Both table and page are physical window addresses. Do not cache
     * the first mapping or mistake the table for the scratch page. */
    d.ram_ptr = (uint8_t *)ram;
    WR(NV_PAPU_GPSADDR, 0x80001000);
    ram[0x1810/4] = ram[0x3810/4] = ram[0x5810/4] = 1;
    ram[0x1000/4] = 0x80003000;
    mcpx_apu_dsp_ack_tick(&d);
    CHECK(!ram[0x3810/4] && ram[0x1810/4] && ram[0x5810/4]);
    ram[0x1000/4] = 0x90005000;
    mcpx_apu_dsp_ack_tick(&d);
    CHECK(ram[0x5810/4]);
    ram[0x1000/4] = 0x80005000;
    mcpx_apu_dsp_ack_tick(&d);
    CHECK(!ram[0x5810/4]);
    CHECK(!mcpx_apu_mmio_read(&d, 0x30000, 4));
    mcpx_apu_vp_finalize(&d);
    qemu_cond_destroy(&d.cond);
    qemu_mutex_destroy(&d.lock);
    MCPXAPUState *live = mcpx_apu_init_standalone((uint8_t *)ram);
    CHECK(live && opens == 1);
    mcpx_apu_stop_output();
    mcpx_apu_stop_output();
    CHECK(closes == 1);
    mcpx_apu_restore_output();
    CHECK(opens == 2);
    mcpx_apu_shutdown(live);
    CHECK(closes == 2);
    puts("apu_registers: all cases pass");
    return 0;
}
