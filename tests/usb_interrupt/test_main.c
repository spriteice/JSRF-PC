/* Run with: python tests/usb_interrupt/run.py
 *
 * The USB controller's interrupt, delivered beside the display's, as in the
 * first second of a start (known bug 16).
 *
 * src/usb/ohci.c's controller thread raises its start-of-frame interrupt
 * every tick, and a timer thread raises the display's interrupt and drains
 * the DPCs once a millisecond, as the kernel's does
 * (src/kernel/kernel_timer.c), both through src/kernel/kernel_interrupt.c.
 * A third thread stands in for the title, holding the guest lock most of
 * the time. Each interrupt routine queues a DPC with
 * KeInsertQueueDpc, as the game's do.
 *
 * Every routine, interrupt or DPC, must run holding the guest lock and marked
 * as an interrupt, with no other routine running at the same time, and every
 * DPC queued must run once, with its own arguments. Before the USB interrupt
 * went through the kernel, its routine ran on the controller's thread without
 * the lock, beside the title and the timer thread, and the first one fails
 * here. A DPC overwritten in the queue by the other thread's shows as one
 * that never ran, or ran with the other's arguments.
 *
 * Last, KeDisconnectInterrupt must take the display's object off its vector,
 * so that its routine is no longer called, say it was connected, and leave
 * all 112 bytes as they were: a host function took them for a host
 * struct, cleared a byte of them, and left the routine connected
 * (code/pass2's Q). And KeInitializeInterrupt and KeInitializeDpc given an
 * object at guest address 0 each say so once ([CHECK]) and write nothing:
 * memset was handed NULL, and the test stopped there.
 *
 * The controller's routine must run on the worker slice the kernel was told
 * the thread is on (xbox_thread_on_worker_stack), for the [MEM] stacks line:
 * untold, the line measured the thread from the main stack's top (b3 row
 * 22).
 *
 * The initializer allocates the controller's TIB before launch and the ISR
 * must run on that TIB (known bug 101).
 *
 * And the rest of the file's calls, as they are today (b3 row 9e): each
 * vector HalGetInterruptVector gives is the level the device models raise,
 * with the IRQL written in the game's byte; KeSynchronizeExecution runs its
 * routine once, holding the guest lock as its caller does, and answers what
 * the routine returned; and a DPC, interrupt or synchronize routine that is
 * not in dispatch is never called, and the call says so: 0, -1 or FALSE,
 * with a line for the DPC's and KeSynchronizeExecution's, which run.py
 * counts.
 */
#include "kernel.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <unistd.h>   /* _exit */
#endif
#ifdef TEST_COVERAGE
/* GCC's, from libgcov: writes the line counts now. tests/run_all.py
 * --coverage defines TEST_COVERAGE, and links libgcov. */
void __gcov_dump(void);
#endif
#include "xbox_memory_layout.h"
#include "kernel_bridge.h"
#include "ohci.h"
#include "usb_gamepad.h"
#include "input/xinput_xbox.h"

#define ENOUGH         40            /* of each interrupt, to test anything */
#define MAX_MS         30000         /* however busy the machine */
#define POLL_MS        10
#define TIMER_MS       1             /* the timer thread's sleep, as kernel_timer.c's */
#define GUEST_BYTES    (16u << 20)   /* past the worker stacks' end */

/* The game's side, in guest memory and in the dispatch table. */
#define USB_INTERRUPT    0x00001000u   /* KINTERRUPTs, 112 bytes */
#define VBLANK_INTERRUPT 0x00001080u
#define USB_DPC          0x00001100u   /* KDPCs, 28 bytes */
#define VBLANK_DPC       0x00001140u
#define HCCA             0x00002000u   /* 256 bytes, 256-aligned */
#define CONTROL_ED       0x00002100u
#define SETUP_TD         0x00002110u
#define DATA_TD          0x00002120u
#define TAIL_TD          0x00002130u
#define SETUP_PACKET     0x00002140u
#define PERIODIC_ED      0x00002150u
#define REPORT_TD        0x00002160u
#define CONTROLLER_TIB   0x00003000u
#define USB_ISR_VA       0x00010000u   /* the routines' guest addresses */
#define VBLANK_ISR_VA    0x00010010u
#define USB_DPC_VA       0x00010020u
#define VBLANK_DPC_VA    0x00010030u
#define SYNC_VA          0x00010040u   /* KeSynchronizeExecution's routine */
#define LOST_DPC_VA      0x00010050u   /* routines not in dispatch */
#define LOST_ISR_VA      0x00010060u
#define LOST_SYNC_VA     0x00010070u
#define LOST_DPC         0x00001180u   /* their KDPC and KINTERRUPT */
#define LOST_INTERRUPT   0x00001200u
#define LOST_VECTOR      5u            /* a vector no device model raises */
#define IRQLS            0x00001280u   /* 8 bytes, the game's IRQL bytes among them */
#define USB_VECTOR       1u            /* ohci.c's OHCI_VECTOR */
#define VBLANK_VECTOR    3u            /* nv2a_intr.c's NV2A_VECTOR */

/* OHCI 1.0a's registers and bits, as the game's driver writes them. */
#define HC_CONTROL           0x04u
#define HC_COMMAND_STATUS    0x08u
#define HC_INTERRUPT_DISABLE 0x14u
#define HC_DONE_HEAD         0x30u
#define HC_RH_DESCRIPTOR_A   0x48u
#define HC_RH_PORT_STATUS    0x54u
#define INTR_RHSC            0x40u
#define HC_INTERRUPT_STATUS  0x0Cu
#define HC_INTERRUPT_ENABLE  0x10u
#define HC_HCCA              0x18u
#define HC_CONTROL_HEAD      0x20u
#define CONTROL_ENABLE       0x10u
#define CONTROL_FILLED       0x02u
#define INTR_WDH             0x02u
#define HC_OPERATIONAL       0x80u     /* HcControl.HCFS = 10b */
#define INTR_SF              0x04u     /* start of frame */
#define INTR_MIE             0x80000000u

/* What the runtime gives a recompiled function: its registers, per thread,
 * and guest memory. */
RECOMP_TLS uint32_t g_eax, g_ecx, g_edx, g_esp, g_ebx, g_esi, g_edi, g_fs_base;
ptrdiff_t g_xbox_mem_offset;
static uint8_t *s_guest;

ptrdiff_t xbox_GetMemoryOffset(void) { return g_xbox_mem_offset; }
size_t xbox_GetMappedSize(void) { return GUEST_BYTES; }
static DWORD s_initializer;
static int s_tib_taken;
uint32_t xbox_AllocThreadTib(void)
{
    if (GetCurrentThreadId() != s_initializer || s_tib_taken) {
        fprintf(stderr, "usb_interrupt: expected one TIB on the initializing thread\n");
        _exit(1);
    }
    s_tib_taken = 1;
    return CONTROLLER_TIB;
}
void xbox_FreeThreadTib(uint32_t va)
{
    (void)va;
    fprintf(stderr, "usb_interrupt: controller thread creation failed\n");
    _exit(1);
}

/* The worker stack slices, as xbox_memory_layout.c hands them out. */
static volatile LONG s_slots;
int xbox_worker_stack_alloc(void)
{
    int i;
    for (i = 0; i < XBOX_WORKER_STACK_COUNT; i++) {
        LONG bit = 1L << i;
        if (!(__atomic_fetch_or(&s_slots, bit, __ATOMIC_ACQ_REL) & bit))
            return i;
    }
    return -1;
}
void xbox_worker_stack_free(int slot)
{
    __atomic_fetch_and(&s_slots, ~(1L << slot), __ATOMIC_RELEASE);
}
/* The slice the calling thread tells the kernel it runs on (kernel_thread.c's,
 * for the [MEM] stacks line), checked by the USB routine. */
static RECOMP_TLS uint32_t s_on_worker_stack;
void xbox_thread_on_worker_stack(uint32_t top) { s_on_worker_stack = top; }

/* The guest lock: one thread runs the title's code at a time. How many
 * threads are queueing for it, and every take, for the title's hand-over
 * (title_thread). */
static CRITICAL_SECTION s_lock;
static RECOMP_TLS int s_holds;
static volatile LONG s_queueing, s_takes;
void xbox_guest_lock_acquire(void)
{
    if (s_holds) return;
    __atomic_add_fetch(&s_queueing, 1, __ATOMIC_ACQ_REL);
    EnterCriticalSection(&s_lock);
    __atomic_sub_fetch(&s_queueing, 1, __ATOMIC_ACQ_REL);
    __atomic_add_fetch(&s_takes, 1, __ATOMIC_RELEASE);
    s_holds = 1;
}
void xbox_guest_lock_release(void)
{
    if (!s_holds) return;
    s_holds = 0;
    LeaveCriticalSection(&s_lock);
}

/* Only the SDL side is synthetic. The first pad is present even without
 * hardware. Drive four different inputs, then unplug player two. */
static unsigned host_mask = 7, motors;
static unsigned removed;
static void unplugged(unsigned slot) { removed |= 1u << slot; }
static int s_claimed_list;
void xbox_InputInit(void) {}
BOOL xbox_InputIsConnected(DWORD slot) { return (host_mask >> slot) & 1; }
DWORD xbox_InputSetState(DWORD slot, const XBOX_VIBRATION *v)
{
    if (v->wLeftMotorSpeed == 0x1234 && v->wRightMotorSpeed == 0xABCD)
        motors |= 1u << slot;
    return 0;
}
DWORD xbox_InputGetState(DWORD slot, XBOX_INPUT_STATE *state)
{
    /* Reposting during a transfer must survive the list walk. */
    if (!s_claimed_list) {
        s_claimed_list = !(xbox_OhciRead(XBOX_OHCI0_BASE + HC_COMMAND_STATUS, 4) & CONTROL_FILLED);
        xbox_OhciWrite(XBOX_OHCI0_BASE + HC_COMMAND_STATUS, CONTROL_FILLED, 4);
    }
    memset(state, 0, sizeof *state);
    if (!xbox_InputIsConnected(slot)) return 1;
    state->Gamepad.wButtons = 1u << slot;
    state->Gamepad.bAnalogButtons[0] = 31 + slot;
    state->Gamepad.sThumbLX = 0x1230 + slot;
    return 0;
}

/* ---- what the routines check ------------------------------------------- */

static volatile LONG s_inside, s_failures, s_stop;
static volatile LONG s_usb_raised, s_vblank_raised;
static volatile LONG s_usb_queued, s_vblank_queued, s_usb_run, s_vblank_run;

static void fail(const char *what)
{
    if (__atomic_fetch_add(&s_failures, 1, __ATOMIC_RELAXED) < 5)
        printf("usb_interrupt: %s\n", what);
    fflush(stdout);
}

static void enter(const char *who)
{
    char line[160];
    if (!s_holds) {
        snprintf(line, sizeof line, "%s ran without the guest lock", who);
        fail(line);
    }
    if (!t_in_callback) {
        snprintf(line, sizeof line, "%s ran unmarked as an interrupt", who);
        fail(line);
    }
    if (__atomic_add_fetch(&s_inside, 1, __ATOMIC_ACQ_REL) != 1) {
        snprintf(line, sizeof line, "%s ran beside another routine", who);
        fail(line);
    }
}

static void leave(void)
{
    __atomic_sub_fetch(&s_inside, 1, __ATOMIC_ACQ_REL);
}

/* A routine's work, long enough for another thread to arrive in it. */
static void work(void)
{
    volatile unsigned i;
    for (i = 0; i < 20000; i++) { }
}

/* KeInsertQueueDpc(Dpc, SystemArgument1, SystemArgument2), called as the
 * dispatcher calls a bridge: its arguments on the guest stack. */
static void queue_dpc(uint32_t dpc, uint32_t arg1, volatile LONG *queued)
{
    uint32_t esp = g_esp;
    g_esp -= 12;
    BRIDGE_MEM32(g_esp + 0) = dpc;
    BRIDGE_MEM32(g_esp + 4) = arg1;
    BRIDGE_MEM32(g_esp + 8) = arg1 + 1;
    bridge_KeInsertQueueDpc();
    if (g_eax == 1)
        __atomic_add_fetch(queued, 1, __ATOMIC_RELAXED);
    g_esp = esp;
}

#define ROOT(i) (XBOX_OHCI0_BASE + HC_RH_PORT_STATUS + 4u * (i))
#define INPUT_BUFFER 0x2400u
#define OUT_ED 0x2500u
#define OUT_TD 0x2510u
#define OUT_DATA 0x2520u
#define CONTROL_BUFFER 0x2600u

static void control_request(unsigned address, unsigned request, unsigned value)
{
    BRIDGE_MEM32(CONTROL_ED) = address;
    BRIDGE_MEM32(CONTROL_ED + 4) = TAIL_TD;
    BRIDGE_MEM32(CONTROL_ED + 8) = SETUP_TD;
    BRIDGE_MEM32(SETUP_PACKET) = (value << 16) | (request << 8);
    BRIDGE_MEM32(SETUP_PACKET + 4) = 0;
    BRIDGE_MEM32(SETUP_TD) = 0;
    BRIDGE_MEM32(SETUP_TD + 4) = SETUP_PACKET;
    BRIDGE_MEM32(SETUP_TD + 8) = DATA_TD;
    BRIDGE_MEM32(SETUP_TD + 12) = SETUP_PACKET + 7;
    BRIDGE_MEM32(DATA_TD) = 2u << 19;
    BRIDGE_MEM32(DATA_TD + 4) = 0;
    BRIDGE_MEM32(DATA_TD + 8) = TAIL_TD;
    xbox_OhciWrite(XBOX_OHCI0_BASE + HC_COMMAND_STATUS, CONTROL_FILLED, 4);
}

static void report_request(unsigned port)
{
    unsigned ed = PERIODIC_ED + port * 32, td = ed + 16;
    unsigned buf = INPUT_BUFFER + port * 32;
    BRIDGE_MEM32(ed) = (port + 7) | (1u << 7) | (2u << 11);
    BRIDGE_MEM32(ed + 4) = TAIL_TD;
    BRIDGE_MEM32(ed + 8) = td;
    BRIDGE_MEM32(td) = 0;
    BRIDGE_MEM32(td + 4) = buf;
    BRIDGE_MEM32(td + 8) = TAIL_TD;
    BRIDGE_MEM32(td + 12) = buf + 19;
    BRIDGE_MEM32(HCCA + port * 4) = ed;
}

/* Drive each step from the preceding interrupt, with no timing assumptions.
 * The retail USB tree maps physical ports 1,2,3,4 to players 3,4,1,2. */
static void drive_pads(unsigned frame)
{
    static const unsigned slots[] = { 2, 3, 0, 1 };
    const uint32_t b = XBOX_OHCI0_BASE;
    unsigned pending = xbox_OhciRead(b + HC_INTERRUPT_STATUS, 4);
    xbox_OhciWrite(b + HC_INTERRUPT_STATUS, INTR_SF, 1);
    if (xbox_OhciRead(b + HC_INTERRUPT_STATUS, 4) != (pending & ~INTR_SF))
        fail("a frame acknowledgement cleared another source");
    xbox_OhciWrite(b + HC_INTERRUPT_STATUS, INTR_RHSC | INTR_WDH, 1);
    if (frame == 0) {
        if (!(pending & INTR_RHSC) || xbox_OhciRead(b + HC_RH_DESCRIPTOR_A, 1) != 4)
            fail("expected four root ports and an arrival interrupt");
        for (unsigned i = 0; i < 4; ++i) {
            unsigned expected = i == 1 ? 0x10001 : 1;
            if ((xbox_OhciRead(ROOT(i), 4) & 0x10001) != expected)
                fail("only player four should arrive after the initial scan");
            xbox_OhciWrite(ROOT(i) + 2, 1, 1);
        }
    }
    if (frame >= 1 && frame <= 9 &&
        (!(pending & INTR_WDH) || BRIDGE_MEM32(CONTROL_ED + 8) != TAIL_TD))
        fail("control transfer did not complete");
    if (frame < 8) {
        unsigned i = frame / 2;
        if (!(frame & 1)) {
            xbox_OhciWrite(ROOT(i), 0x10, 1);
            control_request(0, 5, i + 7);
        } else {
            xbox_OhciWrite(ROOT(i) + 2, 0x10, 1);
            control_request(i + 7, 9, 1);
        }
    } else if (frame == 8) {
        control_request(7, 6, 0x4200);
        BRIDGE_MEM8(SETUP_PACKET) = 0xC1;
        BRIDGE_MEM32(SETUP_PACKET + 4) = 16u << 16;
        BRIDGE_MEM32(DATA_TD + 4) = CONTROL_BUFFER;
        BRIDGE_MEM32(DATA_TD + 12) = CONTROL_BUFFER + 7;
        BRIDGE_MEM32(DATA_TD + 8) = 0x2700;
        BRIDGE_MEM32(0x2700) = 2u << 19;
        BRIDGE_MEM32(0x2704) = CONTROL_BUFFER + 8;
        BRIDGE_MEM32(0x2708) = TAIL_TD;
        BRIDGE_MEM32(0x270C) = CONTROL_BUFFER + 15;
        for (unsigned i = 0; i < 4; ++i) report_request(i);
        BRIDGE_MEM32(OUT_ED) = 8 | (2u << 7) | (1u << 11);
        BRIDGE_MEM32(OUT_ED + 4) = TAIL_TD;
        BRIDGE_MEM32(OUT_ED + 8) = OUT_TD;
        BRIDGE_MEM32(OUT_TD + 4) = OUT_DATA;
        BRIDGE_MEM32(OUT_TD + 8) = TAIL_TD;
        BRIDGE_MEM32(OUT_TD + 12) = OUT_DATA + 5;
        BRIDGE_MEM32(OUT_DATA) = 0x12340600;
        BRIDGE_MEM32(OUT_DATA + 4) = 0xABCD;
        BRIDGE_MEM32(HCCA + 16) = OUT_ED;
    } else if (frame == 9) {
        if (!s_claimed_list || !(xbox_OhciRead(b + HC_COMMAND_STATUS, 4) & CONTROL_FILLED))
            fail("request posted during transfer was lost");
        if (xbox_OhciRead(b + HC_DONE_HEAD, 4) != OUT_TD ||
            BRIDGE_MEM32(HCCA + 0x84) != OUT_TD ||
            BRIDGE_MEM32(REPORT_TD + 8) != 0x2700 || BRIDGE_MEM32(0x2708) != DATA_TD ||
            BRIDGE_MEM32(DATA_TD + 8) != SETUP_TD)
            fail("control and periodic transfers need one done chain");
        if (BRIDGE_MEM32(CONTROL_BUFFER + 4) != 0x06140101 ||
            BRIDGE_MEM32(CONTROL_BUFFER + 8) != UINT32_MAX || motors != 8)
            fail("XID descriptor or player four rumble");
        for (unsigned i = 0; i < 4; ++i) {
            unsigned buf = INPUT_BUFFER + i * 32, slot = slots[i];
            if (BRIDGE_MEM8(buf + 1) != 20 || BRIDGE_MEM8(buf + 2) != (1u << slot) ||
                BRIDGE_MEM8(buf + 4) != 31 + slot || BRIDGE_MEM8(buf + 12) != 0x30 + slot)
                fail("reports crossed ports");
        }
        host_mask = 12;
        report_request(3);
        report_request(2);
    } else if (frame == 10) {
        if (!(pending & INTR_RHSC) || (xbox_OhciRead(ROOT(3), 4) & 0x10003) != 0x10000 ||
            removed != 2 || !(xbox_OhciRead(ROOT(2), 4) & 1) || BRIDGE_MEM8(INPUT_BUFFER + 66) ||
            (BRIDGE_MEM32(REPORT_TD + 96) >> 28) != 5)
            fail("pull-out, keyboard fallback or stale address");
        xbox_OhciWrite(ROOT(3) + 2, 3, 1);
        host_mask = 14;
        report_request(3);
    } else if (frame == 11) {
        if (!(pending & INTR_RHSC) || (xbox_OhciRead(ROOT(3), 4) & 0x10003) != 0x10001 ||
            (BRIDGE_MEM32(REPORT_TD + 96) >> 28) != 5)
            fail("reinsertion must require fresh enumeration");
        xbox_OhciWrite(ROOT(3), 0x10010, 4);
        control_request(0, 5, 11);
    } else if (frame == 12) {
        control_request(11, 9, 1);
    } else if (frame == 13) {
        report_request(3);
        BRIDGE_MEM32(PERIODIC_ED + 96) = 11 | (1u << 7) | (2u << 11);
        BRIDGE_MEM32(INPUT_BUFFER + 96) = 0;
    } else if (frame == 14) {
        if (BRIDGE_MEM8(INPUT_BUFFER + 98) != 2)
            fail("player two did not resume on the new address");
        xbox_OhciWrite(b + HC_CONTROL, HC_OPERATIONAL, 4);
    }
}

/* BOOLEAN ServiceRoutine(PKINTERRUPT, PVOID), stdcall: its `ret 8` takes the
 * return address and both arguments. */
static void usb_isr(void)
{
    enter("the USB interrupt's routine");
    /* On the slice it was given, and the kernel told of it: untold, the
     * [MEM] stacks line measured the controller's thread from the main
     * stack's top, and gave where its slice sits as how deep it went. */
    if (!s_on_worker_stack || g_esp > s_on_worker_stack
            || s_on_worker_stack - g_esp >= XBOX_WORKER_STACK_SIZE)
        fail("the USB interrupt's routine ran on a stack the kernel wasn't told of");
    if (g_fs_base != CONTROLLER_TIB)
        fail("the USB interrupt's routine ran without the controller thread's TIB");
    work();
    if (!(xbox_OhciRead(XBOX_OHCI0_BASE + HC_INTERRUPT_STATUS, 1) & INTR_SF))
        fail("the controller delivered an unlatched frame interrupt");
    drive_pads((unsigned)__atomic_load_n(&s_usb_raised, __ATOMIC_RELAXED));
    queue_dpc(USB_DPC, 0x11, &s_usb_queued);
    __atomic_add_fetch(&s_usb_raised, 1, __ATOMIC_RELAXED);
    leave();
    g_eax = 1;
    g_esp += 12;
}

static void vblank_isr(void)
{
    enter("the display interrupt's routine");
    work();
    queue_dpc(VBLANK_DPC, 0x21, &s_vblank_queued);
    __atomic_add_fetch(&s_vblank_raised, 1, __ATOMIC_RELAXED);
    leave();
    g_eax = 1;
    g_esp += 12;
}

/* VOID DeferredRoutine(PKDPC, PVOID Context, PVOID Arg1, PVOID Arg2),
 * stdcall: its `ret 16` takes the return address and all four. */
static void dpc_routine(uint32_t dpc, uint32_t arg1, volatile LONG *run, const char *who)
{
    uint32_t got_dpc  = BRIDGE_MEM32(g_esp + 4);
    uint32_t got_arg1 = BRIDGE_MEM32(g_esp + 12);
    uint32_t got_arg2 = BRIDGE_MEM32(g_esp + 16);
    enter(who);
    if (got_dpc != dpc || got_arg1 != arg1 || got_arg2 != arg1 + 1)
        fail("a DPC ran with another DPC's arguments: its slot was overwritten");
    __atomic_add_fetch(run, 1, __ATOMIC_RELAXED);
    leave();
    g_esp += 20;
}
static void usb_dpc(void)    { dpc_routine(USB_DPC, 0x11, &s_usb_run, "the USB interrupt's DPC"); }
static void vblank_dpc(void) { dpc_routine(VBLANK_DPC, 0x21, &s_vblank_run, "the display interrupt's DPC"); }

/* BOOLEAN SynchronizeRoutine(PVOID Context), stdcall: its `ret 4` takes the
 * return address and the context. It answers s_sync_answer. */
static volatile LONG s_sync_runs;
static uint32_t s_sync_context, s_sync_answer;
static void sync_routine(void)
{
    enter("KeSynchronizeExecution's routine");
    s_sync_context = BRIDGE_MEM32(g_esp + 4);
    __atomic_add_fetch(&s_sync_runs, 1, __ATOMIC_RELAXED);
    leave();
    g_eax = s_sync_answer;
    g_esp += 8;
}

recomp_func_t recomp_lookup(uint32_t va)
{
    switch (va) {
    case USB_ISR_VA:    return usb_isr;
    case VBLANK_ISR_VA: return vblank_isr;
    case USB_DPC_VA:    return usb_dpc;
    case VBLANK_DPC_VA: return vblank_dpc;
    case SYNC_VA:       return sync_routine;
    default:            return NULL;
    }
}
recomp_func_t recomp_lookup_manual(uint32_t va) { (void)va; return NULL; }

/* ---- the threads ------------------------------------------------------- */

/* The title: holds the guest lock most of the time, as its main thread does,
 * and hands it over to a thread queueing for it, as the engine's guest lock
 * does (guest_lock_hand_over, kernel_sched.c): it stands back until a take
 * is seen, for a millisecond at most. The lock isn't FIFO, and the thread
 * that drops it wins it back almost every time: the waiter it wakes is
 * still being scheduled. Taking it straight back, the title left the
 * controller's thread and the timer thread so little that GitHub's run 124,
 * the build for coverage, saw 26 USB and 29 display interrupts in the 30 s
 * the test allows. */
static DWORD WINAPI title_thread(LPVOID unused)
{
    LARGE_INTEGER freq, t0, t;
    (void)unused;
    QueryPerformanceFrequency(&freq);
    while (!__atomic_load_n(&s_stop, __ATOMIC_ACQUIRE)) {
        LONG taken;
        xbox_guest_lock_acquire();
        work();
        taken = __atomic_load_n(&s_takes, __ATOMIC_RELAXED);
        xbox_guest_lock_release();
        if (!__atomic_load_n(&s_queueing, __ATOMIC_ACQUIRE)) {
            Sleep(0);
            continue;
        }
        QueryPerformanceCounter(&t0);
        do {
            SwitchToThread();
            QueryPerformanceCounter(&t);
        } while (__atomic_load_n(&s_takes, __ATOMIC_ACQUIRE) == taken
                 && t.QuadPart - t0.QuadPart < freq.QuadPart / 1000);
    }
    __atomic_add_fetch(&s_stop, 1, __ATOMIC_RELEASE);
    return 0;
}

/* The timer thread: the display's interrupt, then the DPCs, every turn,
 * with a millisecond's sleep between turns, as the kernel's timer thread
 * has (kernel_timer.c). Turning again at once, it took the guest lock back
 * to back with the title, and on a busy machine the controller's thread,
 * waking once a tick, seldom got it: GitHub's run 72 saw 39456 display
 * interrupts and 36 USB ones in the 30 s the test allows. */
static DWORD WINAPI timer_thread(LPVOID unused)
{
    int slot = xbox_worker_stack_alloc();
    (void)unused;
    g_esp = XBOX_WORKER_STACK_TOP(slot);
    while (!__atomic_load_n(&s_stop, __ATOMIC_ACQUIRE)) {
        kernel_raise_interrupt(VBLANK_VECTOR);
        kernel_drain_dpcs();
        Sleep(TIMER_MS);
    }
    __atomic_add_fetch(&s_stop, 1, __ATOMIC_RELEASE);
    return 0;
}

/* A bridge called from here, as the game's code would. */
static void call_bridge(void (*bridge)(void), const uint32_t *args, int n)
{
    int i;
    g_esp -= (uint32_t)n * 4;
    for (i = 0; i < n; i++) BRIDGE_MEM32(g_esp + (uint32_t)i * 4) = args[i];
    bridge();
    g_esp += (uint32_t)n * 4;
}

/* Use independent Xbox byte positions here. Start with dirty storage and
 * check the whole record, including the four bytes following each one. */
static void check_initializers(void)
{
    const uint32_t dpc[] = { USB_DPC, USB_DPC_VA, 0x12345678u };
    const uint32_t expected_dpc[7] = { 0x13, 0, 0, USB_DPC_VA, 0x12345678u, 0, 0 };
    const uint32_t guard = 0xDEADBEEFu;
    unsigned mode;

    memset(s_guest + USB_DPC, 0xA5, 28);
    BRIDGE_MEM32(USB_DPC + 28) = guard;
    call_bridge(bridge_KeInitializeDpc, dpc, 3);
    if (memcmp(s_guest + USB_DPC, expected_dpc, 28))
        fail("KeInitializeDpc wrote the wrong 28-byte record");
    if (BRIDGE_MEM32(USB_DPC + 28) != guard)
        fail("KeInitializeDpc overwrote the four bytes following the KDPC");

    /* Distinguish Mode from ShareVector in both directions. Unused bits
     * in the stack slots for byte arguments must never reach the object. */
    for (mode = 0; mode < 2; mode++) {
        uint32_t share = 1 - mode;
        const uint32_t args[] = { USB_INTERRUPT, USB_ISR_VA, 0x12345678u,
                                  USB_VECTOR, 0xABCDEF0Bu, mode, 0xFFFFFF00u | share };
        uint32_t expected[28] = { USB_ISR_VA, 0x12345678u, USB_VECTOR, 11 };
        uint8_t *bytes = (uint8_t *)expected;
        bytes[17] = (uint8_t)share;
        bytes[18] = (uint8_t)mode;
        memset(s_guest + USB_INTERRUPT, 0xA5, 112);
        BRIDGE_MEM32(USB_INTERRUPT + 112) = guard;
        call_bridge(bridge_KeInitializeInterrupt, args, 7);
        if (memcmp(s_guest + USB_INTERRUPT, expected, 112))
            fail("KeInitializeInterrupt wrote the wrong Irql, ShareVector, Mode or object bytes");
        if (BRIDGE_MEM32(USB_INTERRUPT + 112) != guard)
            fail("KeInitializeInterrupt wrote beyond the KINTERRUPT");
    }
}

/* ULONG HalGetInterruptVector(ULONG BusInterruptLevel, PKIRQL Irql), as the
 * game asks before it makes each interrupt object: the vector is the level,
 * which is what the device models raise (ohci.c's OHCI_VECTOR, and
 * nv2a_intr.c's NV2A_VECTOR), and the IRQL, the level too, is written in
 * the one byte the game gave; given no byte, it writes nothing. */
static void the_vectors_are_the_levels(void)
{
    const uint32_t usb[] = { USB_VECTOR, IRQLS + 2 }, vblank[] = { VBLANK_VECTOR, IRQLS + 5 };
    const uint32_t no_irql[] = { VBLANK_VECTOR, 0 };
    uint32_t usb_vector, vblank_vector, nothing_vector;
    uint8_t want[8], at_zero;
    int i;

    for (i = 0; i < 8; i++) {
        BRIDGE_MEM8(IRQLS + (uint32_t)i) = 0xEE;
        want[i] = 0xEE;
    }
    want[2] = USB_VECTOR;
    want[5] = VBLANK_VECTOR;
    call_bridge(bridge_HalGetInterruptVector, usb, 2);
    usb_vector = g_eax;
    call_bridge(bridge_HalGetInterruptVector, vblank, 2);
    vblank_vector = g_eax;
    at_zero = s_guest[0];
    call_bridge(bridge_HalGetInterruptVector, no_irql, 2);
    nothing_vector = g_eax;
    printf("usb_interrupt: HalGetInterruptVector gave vectors %u and %u for levels "
           "%u and %u, IRQLs %u and %u\n", usb_vector, vblank_vector, USB_VECTOR,
           VBLANK_VECTOR, BRIDGE_MEM8(IRQLS + 2), BRIDGE_MEM8(IRQLS + 5));
    if (usb_vector != USB_VECTOR || vblank_vector != VBLANK_VECTOR || nothing_vector != VBLANK_VECTOR)
        fail("HalGetInterruptVector gave a vector the device models don't raise");
    if (memcmp(want, XBOX_TO_NATIVE(IRQLS), sizeof want))
        fail("HalGetInterruptVector didn't write the IRQL in the game's byte alone");
    if (s_guest[0] != at_zero)
        fail("HalGetInterruptVector given no IRQL byte wrote at guest address 0");
}

/* BOOLEAN KeSynchronizeExecution(Interrupt, SynchronizeRoutine, Context),
 * called holding the guest lock, as every caller is (a bridge, on a thread
 * running the title's code): the routine runs once, on this thread, holding
 * it, marked as an interrupt and beside no other routine, with its context,
 * and what it answers is the call's answer. */
static void a_routine_synchronises(void)
{
    uint32_t answer;

    for (answer = 0; answer < 2; answer++) {
        const uint32_t args[] = { USB_INTERRUPT, SYNC_VA, 0x5100u + answer };
        uint32_t esp = g_esp;
        LONG runs = s_sync_runs;

        s_sync_answer = answer;
        g_eax = 0xDEADu;
        call_bridge(bridge_KeSynchronizeExecution, args, 3);
        printf("usb_interrupt: KeSynchronizeExecution ran its routine %ld times, "
               "with context 0x%X, and said %u for its %u\n",
               (long)(s_sync_runs - runs), s_sync_context, g_eax, answer);
        if (s_sync_runs - runs != 1)
            fail("KeSynchronizeExecution did not run its routine once");
        if (s_sync_context != 0x5100u + answer)
            fail("KeSynchronizeExecution's routine was not given its context");
        if (g_eax != answer)
            fail("KeSynchronizeExecution did not answer what its routine returned");
        if (g_esp != esp)
            fail("KeSynchronizeExecution moved the caller's stack");
    }
}

/* Routines not in dispatch, a lifted function missing: none is called, and
 * the stack is as it was. An interrupt's: kernel_raise_interrupt_locked says
 * -1. KeSynchronizeExecution's: it says FALSE, with a line. A DPC's:
 * kernel_run_dpc says 0, with a line. kernel_run_dpc takes the guest lock
 * and gives it back, as the timer thread's drain calls it, so the lock is
 * given up first. run.py counts the lines. */
static void routines_not_in_dispatch(void)
{
    const uint32_t interrupt[] = { LOST_INTERRUPT, LOST_ISR_VA, 0, LOST_VECTOR, LOST_VECTOR, 0, 0 };
    const uint32_t connect[] = { LOST_INTERRUPT };
    const uint32_t sync[] = { USB_INTERRUPT, LOST_SYNC_VA, 0 };
    const uint32_t dpc[] = { LOST_DPC, LOST_DPC_VA, 0 };
    uint32_t esp = g_esp;
    int raised, ran;

    call_bridge(bridge_KeInitializeInterrupt, interrupt, 7);
    call_bridge(bridge_KeConnectInterrupt, connect, 1);
    raised = kernel_raise_interrupt_locked(LOST_VECTOR);
    if (raised != -1 || g_esp != esp)
        fail("an interrupt whose routine is not in dispatch was delivered");
    g_eax = 0xDEADu;
    call_bridge(bridge_KeSynchronizeExecution, sync, 3);
    if (g_eax != 0 || g_esp != esp)
        fail("KeSynchronizeExecution with a routine not in dispatch did not say FALSE");
    call_bridge(bridge_KeInitializeDpc, dpc, 3);
    xbox_guest_lock_release();
    ran = kernel_run_dpc(LOST_DPC, 0x31, 0x32);
    if (ran != 0 || g_esp != esp)
        fail("a DPC whose routine is not in dispatch was run");
    printf("usb_interrupt: routines not in dispatch: the interrupt's said %d, "
           "the DPC's %d\n", raised, ran);
}

/* Exercise a controller independently of bus-master scheduling. The
 * other controller must still be at reset when the driver starts it. */
static void check_ohci_registers(void)
{
    if (ohci_frame_interrupts(0x7fff) != INTR_SF ||
        ohci_frame_interrupts(0x8000) != (INTR_SF | 0x20) ||
        ohci_frame_interrupts(0xffff) != INTR_SF ||
        ohci_frame_interrupts(0) != (INTR_SF | 0x20))
        fail("XPP frame extension needs both transitions of bit 15");
    xbox_OhciWrite(XBOX_OHCI0_BASE + HC_COMMAND_STATUS, 1, 4);
    for (unsigned i = 0; i < 4; ++i)
        if (xbox_OhciRead(ROOT(i), 4) != (i == 1 ? 0x100u : 0x101u))
            fail("startup pads must survive reset without a hotplug change");
    host_mask = 15;
    UsbGamepad pad = { .slot = 2 };
    UsbSetup request = { 0xC1, 1, 0x0100, 0, 20 };
    uint8_t reply[20];
    if (usb_gamepad_control(&pad, &request, reply, sizeof reply) != 20 ||
        reply[1] != 20 || reply[2] != 0xff || reply[3] || reply[11] != 0xff)
        fail("XID input capabilities");
    request.wValue = 0x0200;
    if (usb_gamepad_control(&pad, &request, reply, sizeof reply) != 6 ||
        reply[1] != 6 || reply[2] != 0xff || reply[5] != 0xff)
        fail("XID motor capabilities");
    request = (UsbSetup){ 0x80, 6, 0x0200, 0, 9 };
    if (usb_gamepad_control(&pad, &request, reply, sizeof reply) != 9 ||
        reply[2] != 32 || reply[4] != 1)
        fail("short configuration descriptor read");
    const uint32_t b = XBOX_OHCI1_BASE;
    xbox_OhciWrite(b, UINT32_MAX, 4);
    xbox_OhciWrite(b + HC_DONE_HEAD, UINT32_MAX, 4);
    if (xbox_OhciRead(b, 4) != 0x10 || xbox_OhciRead(b + HC_DONE_HEAD, 4))
        fail("the driver overwrote a controller-owned word");

    xbox_OhciWrite(b + HC_INTERRUPT_ENABLE + 3, 0x80, 1);
    xbox_OhciWrite(b + HC_INTERRUPT_ENABLE, INTR_SF | INTR_RHSC, 1);
    xbox_OhciWrite(b + HC_INTERRUPT_DISABLE, INTR_SF, 1);
    if (xbox_OhciRead(b + HC_INTERRUPT_DISABLE, 4) != (INTR_MIE | INTR_RHSC) ||
        xbox_OhciRead(XBOX_OHCI0_BASE + HC_INTERRUPT_ENABLE, 4))
        fail("enable and disable did not share one mask per controller");
    xbox_OhciWrite(b + HC_INTERRUPT_DISABLE + 3, 0x80, 1);
    if (xbox_OhciRead(b + HC_INTERRUPT_ENABLE, 4) != INTR_RHSC)
        fail("a high-byte disable changed the source mask");

    xbox_OhciWrite(b + HC_RH_DESCRIPTOR_A + 1, 0xA5, 1);
    xbox_OhciWrite(b + HC_RH_DESCRIPTOR_A, 0, 1);
    if (xbox_OhciRead(b + HC_RH_DESCRIPTOR_A, 2) != 0xA502)
        fail("the root hub lost its port count or policy");
    xbox_OhciWrite(b + HC_RH_PORT_STATUS, 0x10, 1);
    if (xbox_OhciRead(b + HC_RH_PORT_STATUS, 4) != 0x00100100 ||
        xbox_OhciRead(b + HC_INTERRUPT_STATUS, 4) != INTR_RHSC)
        fail("a port reset failed to latch both changes");
    xbox_OhciWrite(b + HC_RH_PORT_STATUS + 2, 0x10, 1);
    xbox_OhciWrite(b + HC_INTERRUPT_STATUS + 1, INTR_RHSC, 1);
    if (xbox_OhciRead(b + HC_RH_PORT_STATUS, 4) != 0x100 ||
        xbox_OhciRead(b + HC_INTERRUPT_STATUS, 4) != INTR_RHSC)
        fail("a port acknowledgement issued a second reset or cleared another lane");
    xbox_OhciWrite(b + HC_INTERRUPT_STATUS, INTR_RHSC, 1);
    if (xbox_OhciRead(b + HC_INTERRUPT_STATUS, 4))
        fail("write-1-to-clear left the hub interrupt pending");

    /* Cross from the command word into status. Only the written lanes
     * can issue a command or acknowledge a pending source. */
    xbox_OhciWrite(b + HC_RH_PORT_STATUS, 0x10, 1);
    xbox_OhciWrite(b + HC_COMMAND_STATUS, 2, 1);
    xbox_OhciWrite(b + HC_COMMAND_STATUS, 4, 1);
    xbox_OhciWrite(b + HC_COMMAND_STATUS + 3, INTR_RHSC << 8, 2);
    if (xbox_OhciRead(b + HC_COMMAND_STATUS, 4) != 6 ||
        xbox_OhciRead(b + HC_INTERRUPT_STATUS, 4))
        fail("a crossing write dropped a list request or missed its acknowledgement");
    xbox_OhciWrite(b + HC_CONTROL, HC_OPERATIONAL, 4);
    xbox_OhciWrite(b + HC_COMMAND_STATUS, 1, 1);
    if (xbox_OhciRead(b + HC_COMMAND_STATUS, 4) ||
        xbox_OhciRead(b + HC_INTERRUPT_ENABLE, 4) ||
        xbox_OhciRead(b + HC_CONTROL, 4))
        fail("controller reset did not complete");
}

int main(void)
{
    const uint32_t usb_int[]    = { USB_INTERRUPT, USB_ISR_VA, 0, USB_VECTOR, USB_VECTOR, 0, 0 };
    const uint32_t vblank_int[] = { VBLANK_INTERRUPT, VBLANK_ISR_VA, 0, VBLANK_VECTOR, VBLANK_VECTOR, 0, 0 };
    const uint32_t usb_dpc_init[]    = { USB_DPC, USB_DPC_VA, 0 };
    const uint32_t vblank_dpc_init[] = { VBLANK_DPC, VBLANK_DPC_VA, 0 };
    const uint32_t connect_usb[] = { USB_INTERRUPT }, connect_vblank[] = { VBLANK_INTERRUPT };
    unsigned long queued, run;
    long waiting;
    int slot, waited;

    s_guest = calloc(1, GUEST_BYTES);
    if (!s_guest) return 2;
    g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)s_guest;
    InitializeCriticalSection(&s_lock);
    slot = xbox_worker_stack_alloc();
    g_esp = XBOX_WORKER_STACK_TOP(slot);

    /* The game's set-up: its vectors asked for, its interrupts connected,
     * its DPCs made. */
    check_initializers();
    the_vectors_are_the_levels();
    call_bridge(bridge_KeInitializeInterrupt, usb_int, 7);
    call_bridge(bridge_KeInitializeInterrupt, vblank_int, 7);
    call_bridge(bridge_KeInitializeDpc, usb_dpc_init, 3);
    call_bridge(bridge_KeInitializeDpc, vblank_dpc_init, 3);
    call_bridge(bridge_KeConnectInterrupt, connect_usb, 1);
    call_bridge(bridge_KeConnectInterrupt, connect_vblank, 1);

    /* The driver starts the controller with its frame interrupt on. The
     * controller's thread waits a tick before it first looks, and the
     * registers are written under the guest lock, as the driver does. */
    s_initializer = GetCurrentThreadId();
    xbox_OhciInit(unplugged);
    if (s_tib_taken != 1)
        fail("xbox_OhciInit did not allocate the controller TIB before returning");
    xbox_guest_lock_acquire();
    check_ohci_registers();
    xbox_OhciWrite(XBOX_OHCI0_BASE + HC_HCCA, HCCA, 4);
    xbox_OhciWrite(XBOX_OHCI0_BASE + HC_CONTROL_HEAD, CONTROL_ED, 4);
    xbox_OhciWrite(XBOX_OHCI0_BASE + HC_COMMAND_STATUS, CONTROL_FILLED, 4);
    xbox_OhciWrite(XBOX_OHCI0_BASE + HC_INTERRUPT_ENABLE, INTR_MIE | INTR_SF | INTR_RHSC, 4);
    xbox_OhciWrite(XBOX_OHCI0_BASE + HC_CONTROL, HC_OPERATIONAL | CONTROL_ENABLE | 0x04u, 4);
    xbox_guest_lock_release();

    CloseHandle(CreateThread(NULL, 0, title_thread, NULL, 0, NULL));
    CloseHandle(CreateThread(NULL, 0, timer_thread, NULL, 0, NULL));
    /* Run until each interrupt has been raised often enough to test
     * anything, not for a fixed time: the controller raises one a tick
     * (ohci.c, every 4 ms), and each waits for the guest lock, which the
     * title and the timer thread take back to back. How many a second
     * brings depends on the machine and how busy it is. */
    for (waited = 0; waited < MAX_MS; waited += POLL_MS) {
        if (__atomic_load_n(&s_usb_raised, __ATOMIC_RELAXED) >= ENOUGH &&
            __atomic_load_n(&s_vblank_raised, __ATOMIC_RELAXED) >= ENOUGH)
            break;
        Sleep(POLL_MS);
    }
    __atomic_store_n(&s_stop, 1, __ATOMIC_RELEASE);
    while (__atomic_load_n(&s_stop, __ATOMIC_ACQUIRE) < 3)
        Sleep(1);

    /* Run what the timer thread left queued, then read the counts holding
     * the guest lock, so the controller's routine stays out while they are
     * read. The drain runs without the lock, as each DPC takes it and gives
     * it back (kernel_run_dpc), and again if the controller's routine queued
     * one in between. */
    for (;;) {
        kernel_drain_dpcs();
        xbox_guest_lock_acquire();
        kernel_dpc_counts(&queued, &run, &waiting);
        if (!waiting) break;
        xbox_guest_lock_release();
    }

    printf("usb_interrupt: %ld USB and %ld display interrupts; DPCs %ld and %ld "
           "queued, %ld and %ld run (%lu queued, %lu run, %ld waiting in all)\n",
           (long)s_usb_raised, (long)s_vblank_raised, (long)s_usb_queued,
           (long)s_vblank_queued, (long)s_usb_run, (long)s_vblank_run,
           queued, run, waiting);
    if (s_usb_raised < ENOUGH || s_vblank_raised < ENOUGH)
        fail("too few interrupts to test anything");
    if (s_usb_run != s_usb_queued || s_vblank_run != s_vblank_queued || waiting)
        fail("a DPC queued did not run once: it was lost in the queue");

    /* Disconnect must leave even the guest's Connected byte at +16 alone.
     * Mark the whole tail so a stray store anywhere in it shows up. */
    {
        const uint32_t disconnect[] = { VBLANK_INTERRUPT };
        uint8_t before[112];
        uint32_t first, second;
        int i;

        for (i = 12; i < 112; i++)
            BRIDGE_MEM8(VBLANK_INTERRUPT + (uint32_t)i) = (uint8_t)(0xA0 + i);
        memcpy(before, XBOX_TO_NATIVE(VBLANK_INTERRUPT), sizeof before);
        call_bridge(bridge_KeDisconnectInterrupt, disconnect, 1);
        first = g_eax;
        call_bridge(bridge_KeDisconnectInterrupt, disconnect, 1);
        second = g_eax;
        printf("usb_interrupt: KeDisconnectInterrupt said %u for the display's "
               "object, then %u; its vector now has %s\n", first, second,
               xbox_GetConnectedInterrupt(VBLANK_VECTOR) ? "it still" : "nothing");
        if (first != 1)
            fail("KeDisconnectInterrupt did not say a connected object was connected");
        if (second != 0)
            fail("KeDisconnectInterrupt said a disconnected object was still connected");
        if (xbox_GetConnectedInterrupt(VBLANK_VECTOR)
                || kernel_raise_interrupt_locked(VBLANK_VECTOR) != -1)
            fail("a disconnected object's routine is still called");
        if (memcmp(before, XBOX_TO_NATIVE(VBLANK_INTERRUPT), sizeof before))
            fail("KeDisconnectInterrupt changed the game's KINTERRUPT");
    }
    {
        /* Objects at guest address 0, pointers gone wrong in the game, are
         * turned away, and nothing is written there. run.py looks for the
         * [CHECK] lines. */
        const uint32_t null_int[] = { 0, USB_ISR_VA, 0, USB_VECTOR, USB_VECTOR, 0, 0 };
        const uint32_t null_dpc[] = { 0, USB_DPC_VA, 0 };
        uint8_t before[112];
        int i;

        for (i = 0; i < 112; i++) s_guest[i] = (uint8_t)(0x50 + i);
        memcpy(before, s_guest, sizeof before);
        call_bridge(bridge_KeInitializeInterrupt, null_int, 7);
        call_bridge(bridge_KeInitializeDpc, null_dpc, 3);
        if (memcmp(before, s_guest, sizeof before))
            fail("an interrupt object or DPC was written at guest address 0");
    }
    a_routine_synchronises();
    routines_not_in_dispatch();
#ifdef TEST_COVERAGE
    /* _exit() skips the exit handlers, and GCC writes the line counts from
     * one, so they are written first. */
    __gcov_dump();
#endif
    if (s_failures) {
        printf("usb_interrupt: %ld failures\n", (long)s_failures);
        fflush(stdout);
        _exit(1);
    }
    printf("usb_interrupt: all cases pass\n");
    fflush(stdout);
    _exit(0);
}
