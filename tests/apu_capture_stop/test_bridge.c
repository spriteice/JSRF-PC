/* run.py supplies the bridge verbatim. Every interrupt lowers IRQL again
 * as DirectSound does when it resumes the front end. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define RECOMP_TLS _Thread_local
typedef unsigned char UCHAR;
static uint32_t g_ecx, g_eax;
static UCHAR level;
static int armed, connected, pending, frames, calls, interrupts, in_handler;

static UCHAR xbox_KeCurrentIrql(void) { return level; }
static void xbox_KfLowerIrql(UCHAR to) { level = to; }
static uint32_t xbox_GetConnectedInterrupt(uint32_t vector);
static int kernel_raise_interrupt_here(uint32_t vector);
int apu_capture_armed(void);
int apu_capture_early_frame(void);
void apu_capture_disarm(void);
int mcpx_apu_irq_pending_global(void);

#include "lower.h"

#define CHECK(test) do { if (!(test)) { \
    fprintf(stderr, "bridge_KfLowerIrql line %d: %s failed\n", __LINE__, #test); \
    exit(EXIT_FAILURE); \
} } while (0)

int apu_capture_armed(void) { return armed; }
void apu_capture_disarm(void) { armed = 0; }
int mcpx_apu_irq_pending_global(void) { return pending; }

int apu_capture_early_frame(void)
{
    CHECK(armed && !in_handler && level < DISPATCH_LEVEL);
    calls++;
    if (!frames) {
        apu_capture_disarm();
        return 0;
    }
    frames--;
    return 1;
}

static uint32_t xbox_GetConnectedInterrupt(uint32_t vector)
{
    CHECK(vector == APU_VECTOR);
    return connected;
}

static void lower(UCHAR from, UCHAR to)
{
    level = from;
    g_ecx = (UINT32_MAX << 8) | to; /* only cl is the level */
    g_eax = UINT32_MAX;
    bridge_KfLowerIrql();
    CHECK(level == to && g_eax == 0);
}

static int kernel_raise_interrupt_here(uint32_t vector)
{
    CHECK(vector == APU_VECTOR && connected && pending && !in_handler);
    CHECK(calls == interrupts + 1);
    interrupts++;
    in_handler = 1;
    lower(DISPATCH_LEVEL, level);
    in_handler = 0;
    return 1;
}

int main(void)
{
    const UCHAR higher = DISPATCH_LEVEL + 1;
    connected = pending = 1;
    lower(DISPATCH_LEVEL, PASSIVE_LEVEL);
    CHECK(!calls && !interrupts);

    armed = 1;
    frames = 2; /* two hardware voices, one report per frame */
    lower(higher, DISPATCH_LEVEL);
    lower(DISPATCH_LEVEL, DISPATCH_LEVEL);
    lower(APC_LEVEL, PASSIVE_LEVEL);
    CHECK(!calls && !interrupts && armed);
    lower(DISPATCH_LEVEL, PASSIVE_LEVEL);
    CHECK(interrupts == 2 && calls == interrupts + 1 && !armed);

    calls = interrupts = 0;
    armed = 1;
    lower(higher, APC_LEVEL);
    CHECK(calls == 1 && !interrupts && !armed);

    /* Neither a masked source nor a disconnected vector can retire a
     * voice. Don't spend another frame on it, even on the next drop. */
    for (connected = 0; connected <= 1; connected++) {
        pending = !connected;
        calls = 0;
        frames = 2;
        armed = 1;
        lower(DISPATCH_LEVEL, PASSIVE_LEVEL);
        lower(DISPATCH_LEVEL, PASSIVE_LEVEL);
        CHECK(calls == 1 && !interrupts && !armed);
    }
    return 0;
}
