/*
 * ohci.h -- the Xbox USB host controllers, enough of them to be found.
 *
 * The statically linked XAPI drives the OHCI registers directly. Zeroed
 * memory at 0xFED00000 reports neither a valid HcRevision nor any root hub
 * ports, so enumeration finds no devices.
 *
 * The two controllers share an offset-indexed register table in ohci.c.
 * Each has independent atomic words. Enable and disable update the same
 * mask. Status bits latch at the producer and clear on a guest write of
 * one. Port requests and change acknowledgements update one word together.
 * The HC0 worker walks control and periodic lists, publishes completions
 * and delivers enabled interrupts. It claims ControlListFilled before
 * walking so a new request during a transfer survives. The polling clock
 * still advances with reads, independent of the worker's frame tick.
 *
 * Written from the OHCI 1.0a specification and guest USB driver code.
 */
#ifndef XBOX_OHCI_H
#define XBOX_OHCI_H

#include <stdint.h>

/* The two MCPX host controllers, as the XDK addresses them. */
#define XBOX_OHCI0_BASE   0xFED00000u
#define XBOX_OHCI1_BASE   0xFED08000u
#define XBOX_OHCI_SIZE    0x00001000u   /* 4 KB, the length XAPI registers */

/* XPP extends the HCCA frame number on both transitions of bit 15.
 * Include StartOfFrame on every tick, even at the two boundaries. */
static inline uint32_t ohci_frame_interrupts(uint16_t frame)
{
    enum { start_of_frame = 0x04u, frame_overflow = 0x20u };
    return start_of_frame | ((frame & 0x7fffu) == 0 ? frame_overflow : 0);
}

/* Start once unless RECOMP_USB=0. The optional removal callback runs
 * under the guest lock with the zero-based logical slot. */
void xbox_OhciInit(void (*disconnected)(unsigned slot));

/* 1 if the address is inside a controller this model owns. */
int  xbox_OhciOwnsAddress(uint32_t xbox_va);

/* Served through the runtime's MMIO function pointers rather than by
 * faulting, which is how the APU is served and is both faster and portable.
 * xbox_OhciEnabled() says whether the model is on at all. */
int      xbox_OhciEnabled(void);
uint32_t xbox_OhciRead(uint32_t xbox_va, int size);
void     xbox_OhciWrite(uint32_t xbox_va, uint32_t val, int size);

/* Report counts at exit, so a run says whether the driver ever looked. */
void xbox_OhciReport(void);

#endif /* XBOX_OHCI_H */
