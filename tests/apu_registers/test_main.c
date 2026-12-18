/* The same production units as apu_backend_line, with no audio output. */
#include <stdio.h>
#include "apu_state.h"
#include "apu.h"
#include "apu_pacing.h"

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

static enum apu_frame_path step(struct apu_sequencer *seq, int64_t now, bool tone, bool mixer)
{
    qemu_mutex_lock(&d.lock);
    enum apu_frame_path path = apu_sequencer_step(&d, seq, now, tone, mixer);
    qemu_mutex_unlock(&d.lock);
    return path;
}

static int sequencer_cases(bool irq, bool hold)
{
    struct apu_sequencer seq = {0};
    const uint32_t sample = NV_PAPU_ISTS_SSLINTSTS;
    const uint32_t notify_bit = NV_PAPU_ISTS_FENINTSTS;
    const uint32_t global = NV_PAPU_ISTS_GINTSTS;
    WR(NV_PAPU_ISTS, UINT32_MAX);
    WR(NV_PAPU_SECTL, 0);
    for (unsigned i = 0; i < 6; i++) WR(NV_PAPU_XGSLIM, 2048);
    CHECK(RD(NV_PAPU_XGSLIM) == 2048);
    WR(NV_PAPU_XGSCNT, 0);
    CHECK(step(&seq, 0, false, false) == APU_FRAME_OUTPUT);
    CHECK(!RD(NV_PAPU_XGSCNT));

    /* The observed 2048 samples take exactly 64 full VP frames. */
    WR(NV_PAPU_SECTL, 0xf);
    WR(NV_PAPU_IEN, global);
    for (int i = 1; i <= 63; ++i)
        CHECK(step(&seq, i * 2000 / 3, false, false) == APU_FRAME_RUN);
    CHECK(RD(NV_PAPU_XGSCNT) == 2016 && !RD(NV_PAPU_ISTS));
    CHECK(step(&seq, 42667, false, false) == APU_FRAME_RUN);
    CHECK(!RD(NV_PAPU_XGSCNT) && seq.wraps == 1);
    CHECK(RD(NV_PAPU_ISTS) == (irq ? sample : 0) && !mcpx_apu_irq_pending(&d));
    WR(NV_PAPU_IEN, sample);
    CHECK(!mcpx_apu_irq_pending(&d));
    WR(NV_PAPU_IEN, 0xafb);
    CHECK(mcpx_apu_irq_pending(&d) == irq);
    CHECK(RD(NV_PAPU_ISTS) == (irq ? global | sample : 0));
    qatomic_or(&d.regs[NV_PAPU_ISTS], notify_bit);
    mcpx_apu_mmio_write(&d, NV_PAPU_ISTS, sample, 1);
    CHECK(RD(NV_PAPU_ISTS) == (global | notify_bit));
    WR(NV_PAPU_ISTS, notify_bit);

    /* OFF takes effect immediately unless the hold experiment is set.
     * Enabling the sample IRQ alone must never introduce a wait. */
    enum apu_frame_path off = hold ? APU_FRAME_WAIT : APU_FRAME_OUTPUT;
    CHECK(seq.hold_until_us == (hold ? 47667 : 0));
    WR(NV_PAPU_SECTL, 0);
    CHECK(step(&seq, 43333, false, false) == off);
    CHECK(step(&seq, 43500, false, false) == off);
    CHECK(!RD(NV_PAPU_XGSCNT) && !RD(NV_PAPU_ISTS));
    WR(NV_PAPU_SECTL, 0xf);
    WR(NV_PAPU_FECTL, NV_PAPU_FECTL_FEMETHMODE_TRAPPED);
    CHECK(step(&seq, 43600, false, false) == APU_FRAME_RUN);
    WR(NV_PAPU_FECTL, NV_PAPU_FECTL_FEMETHMODE_HALTED);
    CHECK(step(&seq, 44300, false, false) == APU_FRAME_WAIT);
    WR(NV_PAPU_SECTL, 0);
    CHECK(step(&seq, 48599, false, false) == off);
    CHECK(step(&seq, 48600, false, false) == APU_FRAME_OUTPUT);
    CHECK(seq.off_waits == (hold ? 3u : 0u) && RD(NV_PAPU_XGSCNT) == 32);
    WR(NV_PAPU_FECTL, NV_PAPU_FECTL_FEMETHMODE_FREE_RUNNING);
    WR(NV_PAPU_SECTL, 0xf);
    CHECK(step(&seq, 49000, true, false) == APU_FRAME_OUTPUT);
    CHECK(RD(NV_PAPU_XGSCNT) == 32);
    CHECK(step(&seq, 50000, false, false) == APU_FRAME_RUN);
    WR(NV_PAPU_SECTL, 0);
    CHECK(step(&seq, 50666, false, true) == APU_FRAME_OUTPUT);
    CHECK(RD(NV_PAPU_XGSCNT) == 64);

    /* Partial resets, residual samples, and a disabled limit at rollover. */
    WR(NV_PAPU_XGSCNT, 0x7ff);
    mcpx_apu_mmio_write(&d, NV_PAPU_XGSCNT, 0xf1, 1);
    CHECK(RD(NV_PAPU_XGSCNT) == 0x7f1);
    WR(NV_PAPU_SECTL, 0xf);
    CHECK(step(&seq, 52000, false, false) == APU_FRAME_RUN);
    CHECK(RD(NV_PAPU_XGSCNT) == 17 && mcpx_apu_irq_pending(&d) == irq);
    WR(NV_PAPU_XGSCNT, 0);
    CHECK(!RD(NV_PAPU_XGSCNT) && mcpx_apu_irq_pending(&d) == irq);
    WR(NV_PAPU_ISTS, sample);
    mcpx_apu_mmio_write(&d, NV_PAPU_XGSLIM + 1, 0, 1);
    WR(NV_PAPU_XGSCNT, UINT32_MAX);
    CHECK(step(&seq, 53000, false, false) == APU_FRAME_RUN);
    CHECK(!RD(NV_PAPU_XGSLIM) && RD(NV_PAPU_XGSCNT) == 31 && !RD(NV_PAPU_ISTS));

    /* Stop and resume entirely between frames. Ignore redundant writes,
     * unrelated lanes and transitions between two enabled modes. */
    unsigned starts = d.sequencer_stats.starts, stops = d.sequencer_stats.stops;
    CHECK(d.sequencer_stats.count_writes == 5);
    WR(NV_PAPU_SECTL, 0x17);
    mcpx_apu_mmio_write(&d, NV_PAPU_SECTL, 7, 1);
    WR(NV_PAPU_SECTL, 7);
    mcpx_apu_mmio_write(&d, NV_PAPU_SECTL + 1, 0, 1);
    WR(NV_PAPU_SECTL, 0xf);
    CHECK(d.sequencer_stats.starts == starts + 1 && d.sequencer_stats.stops == stops + 1);
    CHECK(RD(NV_PAPU_XGSCNT) == 31);

    WR(NV_PAPU_FECTL, NV_PAPU_FECTL_FEMETHMODE_TRAPPED);
    WR(0x2010c, 0);
    WR(0x20104, 2);
    WR(0x2010c, 1);
    CHECK(d.sequencer_stats.pio104 == 1 && d.sequencer_stats.pio10c == 2);
    WR(NV_PAPU_FECTL, NV_PAPU_FECTL_FEMETHMODE_FREE_RUNNING);
    CHECK(d.sequencer_stats.pio104 == 1 && d.sequencer_stats.pio10c == 2);
    CHECK(d.sequencer_stats.starts == starts + 1 && d.sequencer_stats.stops == stops + 1);
    return 0;
}

int main(int argc, char **argv)
{
    CHECK(argc == 3);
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
    CHECK(sequencer_cases(argv[1][0] == '1', argv[2][0] == '1') == 0);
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
