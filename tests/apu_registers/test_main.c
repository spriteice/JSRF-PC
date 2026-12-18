/* The same production units as apu_backend_line, with no audio output. */
#include <stdio.h>
#include "apu_state.h"
#include "apu.h"

int mcpx_apu_irq_pending(MCPXAPUState *d);
int xa2_init(void) { return 0; }
void xa2_shutdown(void) {}
int xa2_is_active(void) { return 0; }
int xa2_submit_samples(const int16_t *samples, int count) { (void)samples; return count; }
int xa2_get_buffer_size(void) { return 0; }
int xa2_ring_level(void) { return 0; }
int xa2_ms_since_pull(void) { return 0; }
int xa2_muted(void) { return 0; }

static MCPXAPUState d;
static uint32_t ram[16];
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
    WR(NV_PAPU_XGSCNT, UINT32_MAX);
    CHECK(!d.regs[NV_PAPU_XGSCNT]);
    WR(select_voice, 5);
    WR(NV_PAPU_FEDECPARAM, 9);
    WR(0x20000 + NV1BA0_PIO_FREE, 0);
    CHECK(RD(NV_PAPU_FEDECPARAM) == 5 && RD(NV_PAPU_FECV) == 5);
    CHECK(mcpx_apu_mmio_read(&d, 0x20000 + NV1BA0_PIO_FREE + 1, 1) == 0x10);
    WR(NV_PAPU_FECTL, NV_PAPU_FECTL_FEMETHMODE_TRAPPED);
    WR(select_voice, 7);
    CHECK(RD(NV_PAPU_FEDECPARAM) == 5 && RD(NV_PAPU_FECV) == 7);
    CHECK(!mcpx_apu_mmio_read(&d, 0x30000, 4));
    mcpx_apu_vp_finalize(&d);
    qemu_cond_destroy(&d.cond);
    qemu_mutex_destroy(&d.lock);
    puts("apu_registers: all cases pass");
    return 0;
}
