/*
 * ohci.c -- OHCI 1.0a host controller registers for the MCPX.
 *
 * HC0 carries the four front sockets on the retail MCPX B1.
 */
#include "ohci.h"
#include "platform/mmio_word.h"
#include "platform/xbox_physical.h"
#include "platform/switches.h"
#include "../kernel/xbox_memory_layout.h"
#include "usb_gamepad.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include "platform/recomp_log.h"

/* The runtime maps guest memory at a fixed host offset. */
extern ptrdiff_t xbox_GetMemoryOffset(void);

/* Calling the title's interrupt service routine.
 *
 * A recompiled function reads its arguments off the guest stack and keeps its
 * registers in thread-local storage, so it can only be called from a thread
 * that has both. xbox_worker_stack_alloc hands out a guest stack slice for
 * exactly this -- a host thread calling recompiled code -- and
 * kernel_raise_interrupt calls the routine connected on a vector, as the
 * kernel does for every interrupt (src/kernel/kernel_interrupt.c).
 */
extern int  xbox_worker_stack_alloc(void);
extern void xbox_worker_stack_free(int slot);
extern void xbox_thread_on_worker_stack(uint32_t top);
extern uint32_t xbox_GetConnectedInterrupt(uint32_t vector);
extern void xbox_guest_lock_acquire(void);
extern void xbox_guest_lock_release(void);
extern int  kernel_raise_interrupt(uint32_t vector);

/* Declared in the generated runtime; thread-local, so the values below are
 * this thread's and not the guest thread's. */
#if defined(_MSC_VER)
#  define OHCI_TLS __declspec(thread)
#else
#  define OHCI_TLS __thread
#endif
extern OHCI_TLS uint32_t g_eax, g_ecx, g_edx, g_esp;
extern OHCI_TLS uint32_t g_ebx, g_esi, g_edi;
extern OHCI_TLS uint32_t g_fs_base;

/* The vector XPP takes for USB0. HalGetInterruptVector(1) returns 1 here, and
 * the bus interrupt level is what the XDK passes. */
#define OHCI_VECTOR  1

/* ---- OHCI 1.0a operational registers, by byte offset ------------------- */
#define HcRevision              0x00
#define HcControl               0x04
#define HcCommandStatus         0x08
#define HcInterruptStatus       0x0C
#define HcInterruptEnable       0x10
#define HcInterruptDisable      0x14
#define HcHCCA                  0x18
#define HcPeriodCurrentED       0x1C
#define HcControlHeadED         0x20
#define HcControlCurrentED      0x24
#define HcBulkHeadED            0x28
#define HcBulkCurrentED         0x2C
#define HcDoneHead              0x30
#define HcFmInterval            0x34
#define HcFmRemaining           0x38
#define HcFmNumber              0x3C
#define HcPeriodicStart         0x40
#define HcLSThreshold           0x44
#define HcRhDescriptorA         0x48
#define HcRhDescriptorB         0x4C
#define HcRhStatus              0x50
#define HcRhPortStatus1         0x54
#define OHCI_REG_MAX            0x64

/* HcCommandStatus */
#define CS_CLF                  0x00000002u   /* control list filled         */
#define CS_HCR                  0x00000001u   /* host controller reset       */

/* HcInterruptStatus / Enable */
#define INTR_SO                 0x00000001u   /* scheduling overrun          */
#define INTR_WDH                0x00000002u   /* writeback done head         */
#define INTR_RD                 0x00000008u   /* resume detected             */
#define INTR_UE                 0x00000010u   /* unrecoverable error         */
#define INTR_RHSC               0x00000040u   /* root hub status change      */
#define INTR_MIE                0x80000000u   /* master interrupt enable     */

/* HcRhPortStatus */
#define PORT_CCS                0x00000001u   /* current connect status      */
#define PORT_PES                0x00000002u   /* port enable status          */
#define PORT_PSS                0x00000004u   /* port suspend status         */
#define PORT_PPS                0x00000100u   /* port power status           */
#define PORT_LSDA               0x00000200u   /* low speed device attached   */
#define PORT_CSC                0x00010000u   /* connect status change       */
#define PORT_PESC               0x00020000u   /* enable status change        */
#define PORT_PRSC               0x00100000u   /* reset status change         */

/* Writes to HcRhPortStatus set/clear by bit position rather than by value. */
#define PORT_W_CCS_CLEAR_ENABLE 0x00000001u   /* ClearPortEnable             */
#define PORT_W_PES_SET_ENABLE   0x00000002u   /* SetPortEnable               */
#define PORT_W_PRS_SET_RESET    0x00000010u   /* SetPortReset                */
#define PORT_W_PPS_SET_POWER    0x00000100u   /* SetPortPower                */
#define PORT_W_CLEAR_POWER      0x00000200u   /* ClearPortPower              */

#define OHCI_PORTS 4
#define PORT_REG(i) (HcRhPortStatus1 + (i) * 4u)

/* XPP 001C0757, no internal hub. Both indices are zero-based. */
static unsigned logical_slot(unsigned root) { return root ^ 2u; }

typedef struct {
    uint32_t base;                      /* Xbox VA of the register block   */
    uint32_t reg[OHCI_REG_MAX / 4];
    unsigned reads, writes, decode_fail;
    int      index;
    UsbGamepad pads[OHCI_PORTS];  /* indexed by physical root port */
    unsigned default_port;        /* last port reset, until SET_ADDRESS */
} OhciController;

static OhciController s_hc[2];
static int s_enabled;
static int s_trace;
static void (*s_disconnected)(unsigned slot);

/* Both controllers use the same offset-indexed map. Masks describe the
 * bits a guest write may affect. The bus master uses the same atomic words
 * for status, list pointers and completion. */
enum ohci_kind {
    HC_RW, HC_RO, HC_COMMAND, HC_W1C, HC_ENABLE, HC_DISABLE,
    HC_NUMBER, HC_REMAINING, HC_PORT
};

static const struct ohci_register {
    enum ohci_kind kind;
    uint32_t mask;
} ohci_registers[OHCI_REG_MAX / 4] = {
    [HcRevision / 4]          = { HC_RO, 0 },
    [HcControl / 4]           = { HC_RW, UINT32_MAX },
    [HcCommandStatus / 4]     = { HC_COMMAND, 0xFu },
    [HcInterruptStatus / 4]   = { HC_W1C, 0x7Fu },
    [HcInterruptEnable / 4]   = { HC_ENABLE, INTR_MIE | 0x7Fu },
    [HcInterruptDisable / 4]  = { HC_DISABLE, INTR_MIE | 0x7Fu },
    [HcHCCA / 4]              = { HC_RW, 0xFFFFFF00u },
    [HcPeriodCurrentED / 4]   = { HC_RO, 0 },
    [HcControlHeadED / 4]     = { HC_RW, 0xFFFFFFF0u },
    [HcControlCurrentED / 4]  = { HC_RW, 0xFFFFFFF0u },
    [HcBulkHeadED / 4]        = { HC_RW, 0xFFFFFFF0u },
    [HcBulkCurrentED / 4]     = { HC_RW, 0xFFFFFFF0u },
    [HcDoneHead / 4]          = { HC_RO, 0 },
    [HcFmInterval / 4]        = { HC_RW, UINT32_MAX },
    [HcFmRemaining / 4]       = { HC_REMAINING, 0 },
    [HcFmNumber / 4]          = { HC_NUMBER, 0 },
    [HcPeriodicStart / 4]     = { HC_RW, 0x3FFFu },
    [HcLSThreshold / 4]       = { HC_RW, 0xFFFu },
    [HcRhDescriptorA / 4]     = { HC_RW, 0xFFFFFF00u },
    [HcRhDescriptorB / 4]     = { HC_RW, UINT32_MAX },
    [HcRhStatus / 4]          = { HC_RW, UINT32_MAX },
    [HcRhPortStatus1 / 4]     = { HC_PORT, UINT32_MAX },
    [HcRhPortStatus1 / 4 + 1] = { HC_PORT, UINT32_MAX },
    [HcRhPortStatus1 / 4 + 2] = { HC_PORT, UINT32_MAX },
    [HcRhPortStatus1 / 4 + 3] = { HC_PORT, UINT32_MAX },
};

static uint32_t hc_load(const OhciController *hc, uint32_t off)
{
    return __atomic_load_n(&hc->reg[off / 4], __ATOMIC_ACQUIRE);
}

static void hc_store(OhciController *hc, uint32_t off, uint32_t value)
{
    __atomic_store_n(&hc->reg[off / 4], value, __ATOMIC_RELEASE);
}

static void hc_set(OhciController *hc, uint32_t off, uint32_t bits)
{
    __atomic_fetch_or(&hc->reg[off / 4], bits, __ATOMIC_ACQ_REL);
}

static uint32_t hc_clear(OhciController *hc, uint32_t off, uint32_t bits)
{
    return __atomic_fetch_and(&hc->reg[off / 4], ~bits, __ATOMIC_ACQ_REL);
}

static uint32_t ohci_read_word(void *dev, uint32_t off)
{
    OhciController *hc = dev;
    if (off >= OHCI_REG_MAX) return 0;
    switch (ohci_registers[off / 4].kind) {
    case HC_DISABLE:
        return hc_load(hc, HcInterruptEnable);
    /* Retain the existing polling clock for bring-up, including before
     * the bus master is operating or interrupts are enabled. */
    case HC_NUMBER:
        return (__atomic_load_n(&hc->reads, __ATOMIC_RELAXED) >> 3) & 0xFFFFu;
    case HC_REMAINING:
        return (__atomic_load_n(&hc->reads, __ATOMIC_RELAXED) * 977u) & 0x3FFFu;
    default:
        return hc_load(hc, off);
    }
}

static void port_request(OhciController *hc, uint32_t off, uint32_t bits)
{
    /* Retry the entire command against a concurrent device arrival. The
     * high half acknowledges change bits, the low half issues requests. */
    uint32_t old = hc_load(hc, off), next;
    do {
        next = old & ~(bits & 0xFFFF0000u);
        if (bits & PORT_W_CCS_CLEAR_ENABLE) next &= ~PORT_PES;
        if ((bits & PORT_W_PES_SET_ENABLE) && (old & PORT_CCS)) next |= PORT_PES;
        if (bits & PORT_W_PPS_SET_POWER) next |= PORT_PPS;
        if (bits & PORT_W_CLEAR_POWER) next &= ~PORT_PPS;
        if (bits & PORT_W_PRS_SET_RESET) {
            if (old & PORT_CCS) next |= PORT_PES;
            next |= PORT_PRSC;
        }
    } while (!__atomic_compare_exchange_n(&hc->reg[off / 4], &old, next,
                                           0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
    /* XPP serializes resets. Only the newly reset port answers address
     * zero. MMIO from the guest and the list walker share the guest lock. */
    if ((bits & PORT_W_PRS_SET_RESET) && (next & PORT_CCS)) {
        unsigned port = (off - HcRhPortStatus1) / 4;
        hc->pads[port] = (UsbGamepad){ .slot = logical_slot(port) };
        hc->default_port = port;
    }
    /* Only the controller thread may call the guest ISR. */
    if (bits & PORT_W_PRS_SET_RESET) hc_set(hc, HcInterruptStatus, INTR_RHSC);
}

static void ohci_write_word(void *dev, uint32_t off, uint32_t bits, uint32_t lanes)
{
    OhciController *hc = dev;
    if (off >= OHCI_REG_MAX) return;
    const struct ohci_register *r = &ohci_registers[off / 4];
    bits &= r->mask;
    switch (r->kind) {
    case HC_RW:
        mmio_replace(&hc->reg[off / 4], bits, lanes & r->mask);
        break;
    case HC_COMMAND:
        if (bits & CS_HCR) {
            hc_clear(hc, HcControl, 0xC0u);
            /* Reset the bus, keeping physical attachments visible to
             * XPP's initial scan before RHSC is enabled (001BD2F1). */
            for (unsigned i = 0; i < (hc->index ? 2u : OHCI_PORTS); ++i) {
                hc_clear(hc, PORT_REG(i), ~(PORT_PPS | PORT_CCS));
                hc->pads[i] = (UsbGamepad){ .slot = logical_slot(i) };
            }
            hc_store(hc, HcFmNumber, 0);
            hc_store(hc, HcInterruptStatus, 0);
            hc_store(hc, HcInterruptEnable, 0);
            hc_store(hc, off, 0);  /* HCR completes synchronously */
        } else {
            hc_set(hc, off, bits);
        }
        break;
    case HC_W1C:
        hc_clear(hc, off, bits);
        break;
    case HC_ENABLE:
        hc_set(hc, HcInterruptEnable, bits);
        break;
    case HC_DISABLE:
        hc_clear(hc, HcInterruptEnable, bits);
        break;
    case HC_PORT:
        if (!hc->index || off < PORT_REG(2)) port_request(hc, off, bits);
        break;
    case HC_NUMBER:
    case HC_REMAINING:
    case HC_RO:
        break;
    }
}

static uint32_t ohci_read(OhciController *hc, uint32_t off, int size)
{
    __atomic_fetch_add(&hc->reads, 1, __ATOMIC_RELAXED);
    uint32_t v = mmio_load(hc, off, size, ohci_read_word);
    if (s_trace) {
        static unsigned n;
        if (__atomic_fetch_add(&n, 1, __ATOMIC_RELAXED) < 600)
            recomp_log_text(RL_INFO, OHCI, "  [OHCI%d] read  +0x%02X = %08X\n",
                            hc->index, off, v);
    }
    return v;
}

static void ohci_write(OhciController *hc, uint32_t off, uint32_t v, int size)
{
    __atomic_fetch_add(&hc->writes, 1, __ATOMIC_RELAXED);
    if (s_trace) {
        static unsigned n;
        if (__atomic_fetch_add(&n, 1, __ATOMIC_RELAXED) < 600)
            recomp_log_text(RL_INFO, OHCI, "  [OHCI%d] write +0x%02X = %08X\n",
                            hc->index, off, v);
    }
    mmio_store(hc, off, v, size, ohci_write_word);
}

/* ---- the control list -------------------------------------------------- */
/*
 * A host controller is a bus master: the driver builds endpoint and transfer
 * descriptors in RAM, points HcControlHeadED at them and sets ControlListFilled,
 * and the controller walks that list itself. Nothing arrives through MMIO, so
 * none of this is visible to the register trace -- which is why the driver
 * looked idle after the port came up.
 *
 * OHCI 1.0a, section 4. An endpoint descriptor is four dwords:
 *
 *   +0  FA | EN<<7 | D<<11 | S<<13 | K<<14 | F<<15 | MPS<<16
 *   +4  TailP        queue tail, 16-byte aligned
 *   +8  HeadP        queue head, with Halted in bit 0 and toggleCarry in bit 1
 *   +C  NextED
 *
 * and a general transfer descriptor is four more:
 *
 *   +0  ... DP<<19 | DI<<21 | T<<24 | EC<<26 | CC<<28
 *   +4  CBP          current buffer pointer, 0 when the transfer moved nothing
 *   +8  NextTD
 *   +C  BE           last byte of the buffer, inclusive
 *
 * A transfer is done when HeadP reaches TailP. Completed descriptors go on the
 * done queue, newest first, and the controller publishes it in the HCCA and
 * raises WritebackDoneHead.
 */
#define ED_SKIP        (1u << 14)
#define ED_HEAD_HALT   (1u << 0)
#define ED_HEAD_TOGGLE (1u << 1)
#define ED_PTR_MASK    0xFFFFFFF0u

#define TD_DP_SETUP    0u
#define TD_DP_OUT      1u
#define TD_DP_IN       2u
#define TD_CC_NOERROR  0u
#define TD_CC_STALL    4u

#define HCCA_DONE_HEAD 0x84

/* The retail no-hub path in JSRF maps (root port - 1) XOR 2 to
 * the logical XPP port. Only slot zero has a keyboard fallback. */
static void update_ports(OhciController *hc)
{
    for (unsigned i = 0; i < OHCI_PORTS; ++i) {
        unsigned slot = logical_slot(i);
        int present = usb_gamepad_present(slot);
        uint32_t status = hc_load(hc, PORT_REG(i));
        if (!!(status & PORT_CCS) == present) continue;
        hc->pads[i] = (UsbGamepad){ .slot = slot };
        if (present) {
            status |= PORT_CCS;
        } else {
            if (s_disconnected) s_disconnected(slot);
            if (status & PORT_PES) status |= PORT_PESC;
            status &= ~(PORT_CCS | PORT_PES | PORT_PSS);
        }
        hc_store(hc, PORT_REG(i), status | PORT_CSC);
        hc_set(hc, HcInterruptStatus, INTR_RHSC);
        recomp_log_i(RL_INFO, OHCI0, " root port %u, player %u %s\n",
                     i + 1, slot + 1, present ? "connected" : "disconnected");
    }
}

static UsbGamepad *addressed_pad(OhciController *hc, unsigned address)
{
    for (unsigned i = 0; i < OHCI_PORTS; ++i) {
        if (!address && hc->default_port != i) continue;
        if (hc->pads[i].address == address &&
            (hc_load(hc, PORT_REG(i)) & PORT_PES))
            return &hc->pads[i];
    }
    return NULL;
}

/* USB descriptors carry tagged contiguous or ordinary RAM addresses. */
static int guest_ok(uint32_t va, uint32_t bytes)
{
    size_t mapped = xbox_GetMappedSize();
    if (va == 0)
        return 0;
    if (va >= XBOX_CONTIG_BASE)
        return (uint64_t)(va - XBOX_CONTIG_BASE) + bytes <= XBOX_CONTIG_SIZE;
    return mapped != 0 && (uint64_t)va + bytes <= (uint64_t)mapped;
}

static uint32_t rd32(uint32_t va)
{
    if (!guest_ok(va, 4))
        return 0;
    return *(uint32_t *)((uint8_t *)xbox_GetMemoryOffset() + va);
}
static void wr32(uint32_t va, uint32_t v)
{
    if (!guest_ok(va, 4))
        return;
    *(uint32_t *)((uint8_t *)xbox_GetMemoryOffset() + va) = v;
}
static uint8_t *guest_ptr(uint32_t va, uint32_t bytes)
{
    return guest_ok(va, bytes)
         ? (uint8_t *)xbox_GetMemoryOffset() + va : NULL;
}

/* Move one transfer descriptor. Returns the condition code to report. */
static uint32_t ohci_do_td(OhciController *hc, uint32_t ed0, uint32_t td)
{
    uint32_t info = rd32(td);
    uint32_t cbp  = rd32(td + 4);
    uint32_t be   = rd32(td + 12);
    unsigned direction = (ed0 >> 11) & 3u;
    unsigned dp = direction ? direction : (info >> 19) & 3u;
    unsigned endpoint = (ed0 >> 7) & 0xFu;
    UsbGamepad *pad = addressed_pad(hc, ed0 & 0x7Fu);
    if (!pad) return 5; /* DeviceNotResponding */
    uint32_t len = cbp && be >= cbp ? be - cbp + 1 : 0;
    uint8_t *p = guest_ptr(cbp, len);
    if (cbp && (!len || !p || len > 8192)) return TD_CC_STALL;
    uint32_t moved = len;

    if (endpoint) {
        if (!pad->configuration) return TD_CC_STALL;
        if (dp == TD_DP_IN && endpoint == 1) {
            uint8_t report[20];
            int n = usb_gamepad_report(pad->slot, report, sizeof report);
            if (moved > (unsigned)n) moved = (unsigned)n;
            if (moved) memcpy(p, report, moved);
        } else if (dp != TD_DP_OUT || endpoint != 2 ||
                   usb_gamepad_output(pad->slot, p, (int)len)) {
            return TD_CC_STALL;
        }
    } else if (dp == TD_DP_SETUP) {
        if (len != 8) return TD_CC_STALL;
        pad->setup = (UsbSetup){ p[0], p[1], p[2] | p[3] << 8,
                                 p[4] | p[5] << 8, p[6] | p[7] << 8 };
        pad->pending = 1;
        pad->sent = 0;
        pad->length = -1;
    } else if (!pad->pending) {
        return TD_CC_STALL;
    } else if (dp == TD_DP_IN) {
        /* Cache a single response across the eight-byte control packets.
         * SET_ADDRESS takes effect on its zero-length IN status transfer. */
        if (pad->length < 0) {
            pad->length = usb_gamepad_control(pad, &pad->setup, pad->response,
                                              sizeof pad->response);
            if (pad->length < 0) {
                pad->pending = 0;
                return TD_CC_STALL;
            }
        }
        unsigned left = (unsigned)(pad->length - pad->sent);
        if (moved > left) moved = left;
        if (moved) memcpy(p, pad->response + pad->sent, moved);
        pad->sent += (int)moved;
        if (!len) pad->pending = 0;
    } else if (dp == TD_DP_OUT && !len) {
        pad->pending = 0;
    } else if (dp != TD_DP_OUT || pad->setup.bmRequestType != 0x21 ||
               pad->setup.bRequest != 9 || pad->setup.wValue != 0x0200 ||
               usb_gamepad_output(pad->slot, p, (int)len)) {
        return TD_CC_STALL;
    }

    /* CBP is zero when everything asked for moved, and otherwise points past
     * what did. A driver computes the transferred length from it. */
    wr32(td + 4, (moved >= len) ? 0u : cbp + (uint32_t)moved);
    return TD_CC_NOERROR;
}

/* Control and periodic lists share a done queue and one interrupt per tick. */
static void ohci_run_ed_list(OhciController *hc, uint32_t ed,
                             uint32_t *done_head, int *completed)
{
    int guard = 0;

    while (guest_ok(ed, 16) && ++guard < 64) {
        uint32_t ed0  = rd32(ed);
        uint32_t tail = rd32(ed + 4) & ED_PTR_MASK;
        uint32_t head = rd32(ed + 8);
        int tguard = 0;

        if (ed0 & ED_SKIP) { ed = rd32(ed + 12) & ED_PTR_MASK; continue; }
        if (head & ED_HEAD_HALT) { ed = rd32(ed + 12) & ED_PTR_MASK; continue; }

        while ((head & ED_PTR_MASK) != tail
            && guest_ok(head & ED_PTR_MASK, 16) && ++tguard < 64) {
            uint32_t td = head & ED_PTR_MASK;
            uint32_t next = rd32(td + 8) & ED_PTR_MASK;
            uint32_t cc = ohci_do_td(hc, ed0, td);

            /* Report the outcome where the driver reads it, then put the
             * descriptor on the done queue, newest first. */
            wr32(td, (rd32(td) & 0x0FFFFFFFu) | (cc << 28));
            wr32(td + 8, *done_head);
            *done_head = td;
            (*completed)++;

            head = next | (head & ED_HEAD_TOGGLE);
            if (cc != TD_CC_NOERROR) {
                head |= ED_HEAD_HALT;       /* a stall halts the endpoint */
                break;
            }
        }
        wr32(ed + 8, head);
        ed = rd32(ed + 12) & ED_PTR_MASK;
    }
}

static void ohci_finish_lists(OhciController *hc, uint32_t done_head,
                              int completed)
{
    if (completed) {
        uint32_t hcca = hc_load(hc, HcHCCA);
        if (guest_ok(hcca, 0x100))
            wr32(hcca + HCCA_DONE_HEAD, done_head);
        hc_store(hc, HcDoneHead, done_head);
        hc_set(hc, HcInterruptStatus, INTR_WDH);
    }
}


/*
 * The periodic list, which is where the controller finds the pad.
 *
 * This was missing, and its absence is why nothing has ever pressed a button
 * in this port. A gamepad reports on an interrupt endpoint, and an interrupt
 * endpoint is never on the control list: the driver hangs its ED off the
 * thirty-two-entry table at the start of the HCCA and the controller walks
 * one entry per millisecond frame. With only the control list walked, the
 * device enumerated perfectly -- descriptors, address, configuration, all of
 * it over endpoint zero -- and then was never asked for a single report. The
 * diagnostic that was supposed to catch this said "the guest is reading the
 * pad" on the first report and so printed nothing at all, in every log ever
 * captured, which is the quietest possible way for a feature to be absent.
 *
 * All thirty-two entries are walked per tick rather than one, because this
 * ticks at 250 Hz and the hardware at a thousand: taking one entry per
 * tick would poll an endpoint listed in four of them once every sixteen
 * milliseconds. An ED reached through several entries is serviced once --
 * hence `seen` -- so a tick delivers one report per endpoint, and the pad is
 * read as often as this loop runs.
 */
static void ohci_run_periodic_list(OhciController *hc, uint32_t *done_head, int *completed)
{
    uint32_t hcca = hc_load(hc, HcHCCA);
    uint32_t seen[32];
    int nseen = 0, i;

    if (!guest_ok(hcca, 0x100))
        return;

    for (i = 0; i < 32; i++) {
        uint32_t ed = rd32(hcca + (uint32_t)i * 4) & ED_PTR_MASK;
        int j, dup = 0;
        if (!ed) continue;
        for (j = 0; j < nseen; j++) if (seen[j] == ed) { dup = 1; break; }
        if (dup) continue;
        if (nseen < 32) seen[nseen++] = ed;
        ohci_run_ed_list(hc, ed, done_head, completed);
    }
}

/* ---- raising an interrupt --------------------------------------------- */

/* Call the title's ISR on this thread, with a guest stack under it.
 *
 * Through the kernel, as every other interrupt is delivered: under the guest
 * lock, and marked as an interrupt, so no other thread runs the title's code
 * until the routine returns, as on the console's one processor. The
 * controller's registers stay on this thread.
 *
 * Called here without the lock, as it was, the routine ran beside whichever
 * thread held it. It queues a DPC, and when that met the timer thread
 * queueing the vblank's, both took the same slot and the vblank's was lost:
 * the display interrupt stayed masked, and JSRF froze at its first frame on
 * some Windows starts (known bug 16).
 *
 * Returns what the routine returned, or -1 if nothing callable is connected:
 * an ISR that does not claim the interrupt returns FALSE, and that is worth
 * seeing rather than assuming.
 */
static int ohci_call_isr(OhciController *hc)
{
    int slot, claimed;

    if (!xbox_GetConnectedInterrupt(OHCI_VECTOR))
        return -1;                      /* nothing connected yet            */

    /* One slice for the life of the raise. Sixteen exist and this takes one
     * only while the routine runs, so a title using them for its own workers
     * is not starved by a controller that interrupts. */
    slot = xbox_worker_stack_alloc();
    if (slot < 0) {
        recomp_log_text(RL_WARN, OHCI, "  [OHCI%d] no worker stack for the ISR\n", hc->index);
        return -1;
    }

    g_esp = XBOX_WORKER_STACK_TOP(slot);
    xbox_thread_on_worker_stack(g_esp);
    g_eax = g_ecx = g_edx = g_ebx = g_esi = g_edi = 0;
    claimed = kernel_raise_interrupt(OHCI_VECTOR);
    xbox_thread_on_worker_stack(0);
    xbox_worker_stack_free(slot);
    return claimed;
}

/* Producers have already latched each event. Recheck the line at delivery,
 * without reasserting a source that the driver has since acknowledged. */
static void ohci_raise(OhciController *hc, uint32_t source)
{
    uint32_t enable = hc_load(hc, HcInterruptEnable);
    int claimed;
    source &= enable & hc_load(hc, HcInterruptStatus);
    if (!(enable & INTR_MIE) || !source)
        return;

    claimed = ohci_call_isr(hc);
    if (s_trace || claimed >= 0) {
        static unsigned n;
        if (n++ < 20) {
            recomp_log_text(RL_INFO, OHCI, "  [OHCI%d] raised %08X -> ISR %s\n",
                    hc->index, source,
                    claimed < 0 ? "not callable" :
                    claimed ? "claimed it" : "declined it");
        }
    }
}

/* ---- bring-up ---------------------------------------------------------- */

static void ohci_reset(OhciController *hc, uint32_t base, int index)
{
    memset(hc, 0, sizeof *hc);
    hc->base  = base;
    hc->index = index;

    hc->reg[HcRevision / 4]       = 0x00000010u;   /* OHCI 1.0             */
    hc->reg[HcFmInterval / 4]     = 0x27782EDFu;   /* 11999, FSMPS default */
    hc->reg[HcPeriodicStart / 4]  = 0x00003E67u;   /* 90% of the frame     */
    hc->reg[HcLSThreshold / 4]    = 0x00000628u;

    /* Root hub: OHCI_PORTS downstream, ports always powered, no over-current
     * reporting. NoPowerSwitching keeps a driver from waiting on a power-on
     * sequence that has nothing to switch. */
    hc->reg[HcRhDescriptorA / 4]  = (index ? 2u : OHCI_PORTS) | (1u << 9);
    hc->reg[HcRhDescriptorB / 4]  = 0x00000000u;
    hc->reg[HcRhStatus / 4]       = 0x00000000u;

    for (unsigned i = 0; i < (index ? 2u : OHCI_PORTS); ++i) {
        hc->reg[PORT_REG(i) / 4] = PORT_PPS;
        hc->pads[i].slot = logical_slot(i);
        if (!index && usb_gamepad_present(logical_slot(i)))
            hc->reg[PORT_REG(i) / 4] |= PORT_CCS;
    }
}

/* The controller, running on its own thread.
 *
 * It has to be its own thread for a reason that is easy to get wrong: the
 * guest register file is thread-local, so setting g_esp to a worker stack on
 * the guest's thread would overwrite the guest's own stack pointer mid-call.
 * A separate thread has its own copy, and it also happens to be what the
 * hardware does -- an interrupt arrives when the controller decides, not when
 * the driver next reads a register.
 */
static DWORD WINAPI ohci_thread(LPVOID param)
{
    /* This thread calls recompiled code, so it needs what any thread running
     * recompiled code needs: its own TIB. The guest register set is already
     * thread-local and the ISR gets a worker stack, but fs:[0] is the SEH
     * chain head and fs:[4] reaches the CRT's per-thread data -- and a guest
     * function with an SEH prologue on a thread whose g_fs_base is zero
     * dereferences null before it executes a line of its own body. That is
     * what killed the process here, two interrupts in, with no fault report
     * because the fault was in the runtime rather than in the title. */

    g_fs_base = (uint32_t)(uintptr_t)param;

    for (;;) {
        OhciController *hc = &s_hc[0];
        uint32_t control, enable, status;

        /* The XID interrupt endpoint requests a 4 ms polling interval.
         * Serialize descriptor DMA and SDL reads with the guest (including
         * photo mode). Raise the interrupt only after dropping the lock. */
        Sleep(4);
        if ((hc_load(hc, HcControl) & 0xC0u) != 0x80u) continue;
        xbox_guest_lock_acquire();
        control = hc_load(hc, HcControl);
        enable = hc_load(hc, HcInterruptEnable);
        if ((control & 0xC0u) != 0x80u) {
            xbox_guest_lock_release();
            continue;
        }
        update_ports(hc);

        /* Be the bus master. ControlListEnable in HcControl says the driver
         * wants the list walked; ControlListFilled says it has put something
         * on it. Walking on the tick rather than only when CLF is written
         * costs a read of a guest dword and means a descriptor queued without
         * rewriting CLF is still moved -- which is legal, and drivers do it. */
        /* What the driver has actually put in front of the controller.
         *
         * "No transfer ever happened" has three causes that look identical
         * from outside -- the list is not enabled, the head is null, or the
         * head points at an endpoint with nothing queued on it -- and this
         * says which, once a second, without following the walk. */
        if (s_trace) {
            static unsigned n;
            if ((n++ % 250) == 0) {
                uint32_t ch = hc_load(hc, HcControlHeadED) & ED_PTR_MASK;
                uint32_t hcca = hc_load(hc, HcHCCA);
                uint32_t it = 0; int k, live = 0;
                for (k = 0; k < 32; k++)
                    if ((it = rd32(hcca + (uint32_t)k * 4) & ED_PTR_MASK) != 0)
                        live++;
                recomp_log_text(RL_INFO, OHCI, "  [OHCI%d] control=%08X headED=%08X (%s) "
                        "hcca=%08X %d/32 interrupt entries\n",
                        hc->index, control, ch,
                        guest_ok(ch, 16) ? "reachable" : "unreachable",
                        hcca, live);
                if (guest_ok(ch, 16))
                    recomp_log_text(RL_INFO, OHCI, "  [OHCI%d]   ED: %08X %08X %08X %08X\n",
                            hc->index, rd32(ch), rd32(ch + 4), rd32(ch + 8),
                            rd32(ch + 12));
            }
        }

        /* Publish both schedules together. While WDH is pending the
         * driver still owns the previous HCCA done chain. */
        if (!(hc_load(hc, HcInterruptStatus) & INTR_WDH)) {
            uint32_t done = 0;
            int completed = 0;
            if (control & 0x10u) {
                hc_clear(hc, HcCommandStatus, CS_CLF);
                uint32_t head = hc_load(hc, HcControlHeadED) & ED_PTR_MASK;
                ohci_run_ed_list(hc, head, &done, &completed);
            }
            if (control & 0x04u)
                ohci_run_periodic_list(hc, &done, &completed);
            ohci_finish_lists(hc, done, completed);
        }

        /*
         * A frame, and the interrupt that says one started.
         *
         * The driver waits on StartOfFrame to time the pauses the USB
         * specification requires -- two milliseconds of settling after
         * SET_ADDRESS, for one -- and it waits by enabling SF and blocking.
         * A controller that never reports a frame therefore enumerates
         * exactly as far as the first mandatory wait and stops: this port got
         * the device descriptor and the address assigned, and then sat there
         * while the driver waited for a frame that never came.
         *
         * One frame per tick rather than the thousand a second real hardware
         * produces. What the driver does with SF is count it, so a slower
         * clock makes the settling waits longer and nothing else; a thousand
         * interrupts a second into a recompiled ISR would cost more than the
         * whole USB stack is worth.
         */
        {
            uint32_t hcca = hc_load(hc, HcHCCA);
            uint32_t frame = (hc_load(hc, HcFmNumber) + 1) & 0xFFFFu;
            hc_store(hc, HcFmNumber, frame);
            if (guest_ok(hcca, 0x100))
                wr32(hcca + 0x80, frame);
            hc_set(hc, HcInterruptStatus, ohci_frame_interrupts((uint16_t)frame));
        }

        /* Consecutive frames may raise the same source indefinitely.
         * Each tick delivers at most once and rechecks both masks. */
        status = hc_load(hc, HcInterruptStatus) & enable & 0x7Fu;
        xbox_guest_lock_release();
        if (status) ohci_raise(hc, status);
    }
    return 0;
}

void xbox_OhciInit(void (*disconnected)(unsigned slot))
{
    static int done;

    if (done)
        return;
    done = 1;

    /* On unless RECOMP_USB=0: the pad is reached through these controllers,
     * and without them the title finds none. */
    if (sw_int(SW_RECOMP_USB) == 0)
        return;

    s_disconnected = disconnected;
    usb_gamepad_init();
    s_trace   = sw_given(SW_RECOMP_USB_TRACE);
    ohci_reset(&s_hc[0], XBOX_OHCI0_BASE, 0);
    ohci_reset(&s_hc[1], XBOX_OHCI1_BASE, 1);
    __atomic_store_n(&s_enabled, 1, __ATOMIC_RELEASE);

    recomp_log_text(RL_INFO, OHCI, "  OHCI: two controllers at 0x%08X and 0x%08X, "
                    "%d gamepad ports on HC0\n",
            XBOX_OHCI0_BASE, XBOX_OHCI1_BASE, OHCI_PORTS);

    /* The bus master. Nothing else walks the descriptor lists, so without it
     * a driver can find the controller, reset the port, and then wait for a
     * report that never arrives. CreateThread is provided by the platform
     * layer on every host here, so this is not Windows-only.
     *
     * Reserve the controller's runtime TIB before starting its thread. */
    {
        uint32_t tib = xbox_AllocThreadTib();
        HANDLE th;
        if (!tib) {
            recomp_log_i(RL_WARN, OHCI0, " no TIB for the controller thread; "
                            "not delivering interrupts\n");
            return;
        }
        th = CreateThread(NULL, 0, ohci_thread, (LPVOID)(uintptr_t)tib, 0, NULL);
        if (th)
            CloseHandle(th);
        else {
            xbox_FreeThreadTib(tib);
            recomp_log_i(RL_ERROR, OHCI0, " failed to start the controller thread\n");
        }
    }
}

static OhciController *hc_for(uint32_t va)
{
    int i;

    if (!xbox_OhciEnabled())
        return NULL;
    for (i = 0; i < 2; i++)
        if (va >= s_hc[i].base && va < s_hc[i].base + XBOX_OHCI_SIZE)
            return &s_hc[i];
    return NULL;
}


/* ---- the MMIO-hook path -------------------------------------------------
 *
 * The registers could be answered by making the page inaccessible and
 * decoding the faulting instruction, as Windows' Direct3D 11 build did. That
 * works and it is slow, and it needs a structured-exception handler to route
 * the fault back here. This runtime
 * already has a faster and simpler route for exactly this: the recompiled
 * code funnels every access in the MCPX aperture through a function pointer,
 * which is how the APU is served. The USB block sits at the very top of that
 * aperture and was one byte outside the window -- so every register the
 * title's XAPI read came back as zero out of plain RAM, and it concluded
 * there was no host controller. Hence a pad the guest never once read.
 */
int xbox_OhciEnabled(void) { return __atomic_load_n(&s_enabled, __ATOMIC_ACQUIRE); }

uint32_t xbox_OhciRead(uint32_t xbox_va, int size)
{
    OhciController *hc = hc_for(xbox_va);
    if (!hc) return 0;
    return (uint32_t)ohci_read(hc, xbox_va - hc->base, size);
}

void xbox_OhciWrite(uint32_t xbox_va, uint32_t val, int size)
{
    OhciController *hc = hc_for(xbox_va);
    if (!hc) return;
    ohci_write(hc, xbox_va - hc->base, val, size);
}

int xbox_OhciOwnsAddress(uint32_t xbox_va)
{
    return hc_for(xbox_va) != NULL;
}

void xbox_OhciReport(void)
{
    int i;

    if (!xbox_OhciEnabled())
        return;
    for (i = 0; i < 2; i++)
        recomp_log_text(RL_INFO, OHCI, "  [OHCI%d] %u reads, %u writes, %u undecoded; "
                        "HcControl=%08X HcIntStatus=%08X port1=%08X\n",
                i, __atomic_load_n(&s_hc[i].reads, __ATOMIC_RELAXED),
                __atomic_load_n(&s_hc[i].writes, __ATOMIC_RELAXED), s_hc[i].decode_fail,
                hc_load(&s_hc[i], HcControl),
                hc_load(&s_hc[i], HcInterruptStatus),
                hc_load(&s_hc[i], HcRhPortStatus1));
}
