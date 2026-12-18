/**
 * kernel_bridge.h - What the kernel files share
 *
 * The guest's registers and memory as a bridge sees them, then a block for
 * each kernel file, headed by its name: what it gives the others, and its
 * bridges, for kernel_bridge.c's ordinal table. Among them, the interrupt
 * and DPC code in kernel_interrupt.c, the file APCs in kernel_apc.c, the
 * timers and timer thread in kernel_timer.c, the guest lock in
 * kernel_sched.c, the handle table in kernel_handle.c, and the NV2A's
 * interrupts in nv2a_intr.c.
 */
#ifndef XBOX_KERNEL_BRIDGE_H
#define XBOX_KERNEL_BRIDGE_H

#include <stddef.h>
#include <stdint.h>
#include "kernel_guest.h"
#include "xbox_memory_layout.h"   /* RECOMP_TLS */

void xbox_guest_lock_acquire(void);
void xbox_guest_lock_release(void);
/* Give the lock up, if held, and take it back after (1 if it was given up). */
int  xbox_guest_lock_drop(void);
void xbox_guest_lock_retake(int held);
/* Take the lock, if not held, and give it back after (1 if it was taken). */
int  xbox_guest_lock_take(void);
uint32_t xbox_GetConnectedInterrupt(uint32_t vector);

/* Access to recompiled code registers. Per-thread: RECOMP_TLS comes from
 * xbox_memory_layout.h and must match the definitions there -- a plain extern
 * here binds to the TLS template rather than the calling thread's copy, which
 * reads as every register being zero. */
extern RECOMP_TLS uint32_t g_eax, g_ecx, g_edx, g_esp;
extern RECOMP_TLS uint32_t g_ebx, g_esi, g_edi;
extern uint32_t g_xbox_code_lo, g_xbox_code_hi;
extern RECOMP_TLS uint32_t g_seh_ebp;
extern ptrdiff_t g_xbox_mem_offset;

/* Dispatch table lookup (for function pointer args) */
typedef void (*recomp_func_t)(void);
recomp_func_t recomp_lookup(uint32_t xbox_va);
recomp_func_t recomp_lookup_manual(uint32_t xbox_va);
recomp_func_t recomp_lookup_kernel(uint32_t xbox_va);

/* ── Synthetic VA range (for function exports) ─────────── */

#define KERNEL_VA_BASE  0xFE000000u
#define KERNEL_VA_END   (KERNEL_VA_BASE + XBOX_KERNEL_THUNK_TABLE_SIZE * 4)

/* Ordinal for each slot (read from Xbox memory during init) */
extern ULONG g_slot_ordinals[];

/* Memory access - same as recomp_types.h MEM32 but without the #define guard */
#define BRIDGE_MEM32(addr) (*(volatile uint32_t *)((uintptr_t)(addr) + g_xbox_mem_offset))

/* Translate Xbox VA to native pointer (NULL-safe: 0 → NULL) */
#define XBOX_TO_NATIVE(va) ((va) ? (void*)((uintptr_t)(va) + g_xbox_mem_offset) : NULL)
/* The same for an address that isn't 0, made here or checked first: with no
 * NULL arm, as memset and memcpy are never to be handed NULL (-Wnonnull). */
#define XBOX_TO_NATIVE_NONNULL(va) ((void *)((uintptr_t)(va) + g_xbox_mem_offset))

#define BRIDGE_MEM16(addr) (*(volatile uint16_t *)((uintptr_t)(addr) + g_xbox_mem_offset))
#define BRIDGE_MEM8(addr)  (*(volatile uint8_t  *)((uintptr_t)(addr) + g_xbox_mem_offset))

/* Keep the bridge's volatile scalar accesses, including split 64-bit values. */
#define BRIDGE_FIELD8(va, type, field)  BRIDGE_MEM8((va) + GUEST_OFFSET(type, field))
#define BRIDGE_FIELD16(va, type, field) BRIDGE_MEM16((va) + GUEST_OFFSET(type, field))
#define BRIDGE_FIELD32(va, type, field) BRIDGE_MEM32((va) + GUEST_OFFSET(type, field))

/* Read Xbox stack arg as uint32_t.
 * After kernel_thunk_dispatch pops the dummy return address (g_esp += 4),
 * arg0 is at g_esp+0, arg1 at g_esp+4, etc. */
#define STACK_ARG(n) ((uint32_t)BRIDGE_MEM32(g_esp + (n) * 4))

/* kernel_interrupt.c */

/* An interrupt, DPC or synchronize routine is running on this thread. */
extern RECOMP_TLS int t_in_callback;

/* Call the routine connected on a vector, taking the guest lock around it
 * (or with it already held), on the calling thread's guest stack. -1 if
 * nothing callable is connected, else what the routine returned. */
int  kernel_raise_interrupt(uint32_t vector);
int  kernel_raise_interrupt_locked(uint32_t vector);
/* Run a DPC's routine now, under the guest lock; 1 if it was called. */
int  kernel_run_dpc(uint32_t dpc_va, uint32_t arg1, uint32_t arg2);
/* Run every queued DPC. */
void kernel_drain_dpcs(void);
/* DPCs queued, run, and waiting now. */
void kernel_dpc_counts(unsigned long *queued, unsigned long *run, long *waiting);
/* The DPCs run since the last call and the longest wait from queued to run,
 * in microseconds (kernel_interrupt.c), for the [LOCK] report. */
void kernel_dpc_waits(unsigned long *run, long long *longest_us);
/* An interrupt's raise and its wait for the guest lock, and each vector's
 * since the last call: raises, how many waited over 1 ms, the longest
 * (kernel_interrupt.c), for the [LOCK] report. */
void kernel_interrupt_latency_note(uint32_t vector, long long waited_us);
void kernel_interrupt_latency(uint32_t vector, unsigned long *raises,
                              unsigned long *over_1ms, long long *longest_us);
/* The timer thread's passes since the last call, the longest gap between
 * two, and the latest a timer fired after its due tick (kernel_timer.c);
 * and the latest the vblank tick fired after its due tick (nv2a_intr.c). */
void kernel_timer_lateness(unsigned long *passes, long long *gap_max_us,
                           long long *timer_late_ms);
long long kernel_vblank_lateness(void);
/* The display's interrupt vector, for kernel_interrupt_latency (nv2a_intr.c). */
uint32_t kernel_vblank_vector(void);
/* The guest return address of the calling thread's kernel call in progress,
 * or 0: the caller on the heap's [MMTRACE] lines. */
uint32_t kernel_guest_caller(void);

/* Bridges, for the ordinal table. */
void bridge_HalGetInterruptVector(void);
void bridge_KeInitializeInterrupt(void);
void bridge_KeConnectInterrupt(void);
void bridge_KeDisconnectInterrupt(void);
void bridge_KeSynchronizeExecution(void);
void bridge_KeInitializeDpc(void);
void bridge_KeInsertQueueDpc(void);
void bridge_KeRemoveQueueDpc(void);

/* kernel_apc.c */

/* Run one file APC now, on this thread. */
void deliver_one_apc(uint32_t apc_routine, uint32_t apc_context,
                     uint32_t iostatus);
/* Queue a file APC for this thread's next alertable wait. */
void bridge_queue_apc(uint32_t apc_routine, uint32_t apc_context, uint32_t iostatus);
int bridge_deliver_pending_apcs(void);

/* kernel_timer.c */

/* Start the kernel's timer thread, once. */
void kernel_timer_start(void);
/* Drop a timer so it stops firing. Returns whether it was armed. */
int  xbox_kernel_cancel_timer(uint32_t timer_va);
/* Bridges, for the ordinal table. */
void bridge_KeInitializeTimerEx(void);
void bridge_KeSetTimer(void);
void bridge_KeSetTimerEx(void);
void bridge_KeCancelTimer(void);

/* kernel_bridge.c, for the timer thread */

/* The devices' periodic work, on every pass of the timer thread. */
void kernel_apu_tick(void);       /* the APU's interrupt line */
void kernel_cvfs_watch(void);     /* CRI's streaming file device */

/* nv2a_intr.c */

/* Set bits in one of the NV2A's interrupt status registers (its offset in
 * the NV2A's registers), as the unit does; the title's write clears them. */
void xbox_nv2a_intr_raise(uint32_t status, uint32_t bits);
/* The NV2A's interrupts, on every pass of the timer thread. */
void kernel_vblank_tick(void);    /* the GPU's frame clock */
void kernel_pgraph_tick(void);    /* the GPU's software methods */
/* The display interrupt: raised, claimed by the title's routine, declined
 * since the last claim, and PMC_INTR_EN_0 now. */
void kernel_vblank_counts(unsigned long *raised, unsigned long *claimed,
                          unsigned long *declined_since_claim, uint32_t *enabled);
/* The software methods: raised, waiting behind the one in flight, whether one
 * is and its parameter, and PGRAPH_INTR and PGRAPH_FIFO now. */
void kernel_swm_counts(unsigned long *raised, unsigned long *waiting, int *in_flight,
                       uint32_t *param, uint32_t *pgraph_intr, uint32_t *pgraph_fifo);

/* kernel_bridge.c */

#ifndef MAXIMUM_WAIT_OBJECTS
#define MAXIMUM_WAIT_OBJECTS 64
#endif

#define STATUS_USER_APC_VALUE 0x000000C0u

#define KERNEL_LOG_ON()      (kernel_call_count() <= kernel_log_budget())
/* Some sites logged at a tighter cap than the rest; keep them proportional. */
#define KERNEL_LOG_ON_HALF() (kernel_call_count() <= kernel_log_budget() / 2)

#define APU_VECTOR 5u

/* Kernel calls since the start. */
int kernel_call_count(void);
long kernel_log_budget(void);
int kernel_io_on(void);
extern RECOMP_TLS uint32_t g_xbox_kernel_caller;
/* The APU's interrupts since the start: raised, and claimed by the title's
 * ISR. */
void kernel_apu_counts(unsigned *raised, unsigned *claimed);

/* kernel_sched.c */

typedef struct {
    volatile unsigned long long tid;
    volatile uint32_t ordinal;
    volatile uint32_t caller;      /* guest return address of the call site */
    volatile long long entered_ms; /* when the call began */
    volatile long long left_ms;    /* when it returned; 0 while inside */
    volatile unsigned long long calls;
    /* For the [LOCK] report, while this thread is inside a call that gives
     * the guest lock up: whether another guest thread took the lock in the
     * meantime, and that thread's guest priority (kernel_call_take_over).
     * Kept here, not on the caller's stack, so a thread that never comes
     * back from the call leaves nothing behind that a taker could write. */
    volatile int lock_taken;
    volatile int lock_taker_prio;
    /* A spawned thread's first context, for its row while it starts: a
     * title's threads can share one start routine (JSRF's four CRI threads
     * all start at 0x00147EBB), and the context says which one it is. */
    volatile uint32_t start_ctx;
    /* The deepest its stack has been at a kernel call, and that stack's top
     * and size, for the minute's [MEM] line: a floor on what it uses, as a
     * call is where its esp is seen. */
    volatile uint32_t low_esp;
    volatile uint32_t stack_top;
    volatile uint32_t stack_size;
} KThreadState;

/* What a call on the list replaces while it is out, put back when it
 * returns: a call can be made inside another, from an APC routine an
 * alertable wait runs, and the outer call's state is then still pending. */
typedef struct {
    KThreadState *given_up;
    int wait, taken, taker_prio;
} KernelCallGiveUp;

int lock_watch(void);
int xbox_guest_lock_idle_takes_lock(void);
/* Whether this thread holds the guest lock. */
int xbox_guest_lock_held(void);
int guest_lock_on(void);
DWORD WINAPI kernel_report_thread(LPVOID unused);
void guest_lock_hand_over_to_resumed(void);
void xbox_guest_lock_mark_idle(void);
int waitlog_on(void);
int waitlog_is_wait(ULONG o);
int waitlog_is_signal(ULONG o);
long long waitlog_timeout_ms(ULONG ordinal);
uint32_t waitlog_grandparent(ULONG ordinal);
void waitlog_record(ULONG ordinal, uint32_t object, uint32_t caller, uint32_t caller2, long long ms, long long asked_ms, uint32_t status);
void waitlog_signal_record(ULONG ordinal, uint32_t object, uint32_t caller);
void xbox_waitlog_report(void);
int kernel_call_blocks(ULONG ordinal);
uint32_t gcs_caller(void);
KThreadState *kthread_slot(void);
/* This thread's slot, or NULL before it has one: kthread_slot without
 * taking one. */
KThreadState *kthread_current(void);
void kthread_starting(uint32_t routine, uint32_t ctx1);
void kthread_note_stack(KThreadState *k);
void kthread_report(void);
int kthread_all_stuck_ms(void);
void kernel_call_unlocked(ULONG ordinal, uint32_t caller);
/* This thread runs the title's code: it made a kernel call outside an
 * interrupt, DPC or synchronize routine. */
void kernel_sched_note_guest_thread(void);
void xbox_kernel_call_waited(int waited);
int kernel_call_give_up(KernelCallGiveUp *up);
void kernel_call_back(ULONG ordinal, const KernelCallGiveUp *up);

/* Bridges, for the ordinal table. */
void bridge_RtlInitializeCriticalSection(void);
void bridge_RtlEnterCriticalSection(void);
void bridge_RtlLeaveCriticalSection(void);

/* kernel_handle.c */

#ifndef BRIDGE_HANDLE_TAG
#define BRIDGE_HANDLE_TAG  0x48000000u
#endif

int bridge_out_ok(uint32_t va, uint32_t bytes, const char *who);
uint32_t bridge_truncate_ptr(void *p, const char *what);
void bridge_write_handle(uint32_t handle_va, HANDLE h);
HANDLE bridge_resolve_handle(uint32_t token);
HANDLE bridge_take_handle(uint32_t token);

/* kernel_thread.c */

uint32_t thread_guest_stack(uint32_t *size);

/* Bridges, for the ordinal table. */
void bridge_PsCreateSystemThreadEx(void);
void bridge_NtUserIoApcDispatcher(void);
void bridge_KeDelayExecutionThread(void);
void bridge_NtYieldExecution(void);
void bridge_PsTerminateSystemThread(void);
void bridge_KeQueryBasePriorityThread(void);
void bridge_KeSetBasePriorityThread(void);
void bridge_KeSetDisableBoostThread(void);
void bridge_NtSuspendThread(void);
void bridge_NtResumeThread(void);
void bridge_KeAlertThread(void);

/* kernel_ob.c */

/* Bridges, for the ordinal table. */
void bridge_NtClose(void);
void bridge_ObReferenceObjectByHandle(void);
void bridge_ObfDereferenceObject(void);
void bridge_ObfReferenceObject(void);
void bridge_ObReferenceObjectByName(void);
void bridge_NtDuplicateObject(void);

/* kernel_memory.c and xbox_virtual.c */

/* Bridges, for the ordinal table. */
void bridge_MmAllocateContiguousMemory(void);
void bridge_MmAllocateSystemMemory(void);
void bridge_MmAllocateContiguousMemoryEx(void);
void bridge_MmFreeContiguousMemory(void);
void bridge_NtAllocateVirtualMemory(void);
void bridge_NtQueryVirtualMemory(void);
void bridge_NtFreeVirtualMemory(void);
void bridge_NtProtectVirtualMemory(void);
void bridge_FscGetCacheSize(void);
void bridge_FscSetCacheSize(void);
void bridge_ExAllocatePool(void);
void bridge_ExAllocatePoolWithTag(void);
void bridge_MmQueryStatistics(void);
void bridge_MmQueryAddressProtect(void);
void bridge_MmGetPhysicalAddress(void);
void bridge_MmSetAddressProtect(void);
void bridge_MmClaimGpuInstanceMemory(void);
void bridge_ExQueryPoolBlockSize(void);
void bridge_MmMapIoSpace(void);
void bridge_MmPersistContiguousMemory(void);
void bridge_ExFreePool(void);
void bridge_MmLockUnlockBufferPages(void);
void bridge_MmQueryAllocationSize(void);
void bridge_MmUnmapIoSpace(void);
void bridge_MmLockUnlockPhysicalPage(void);
void bridge_MmFreeSystemMemory(void);
void bridge_MmCreateKernelStack(void);
void bridge_MmDeleteKernelStack(void);

/* kernel_rtl.c */

/* Bridges, for the ordinal table. */
void bridge_RtlCompareMemory(void);
void bridge_RtlCompareMemoryUlong(void);
void bridge_RtlNtStatusToDosError(void);
void bridge_RtlEqualString(void);
void bridge_RtlInitAnsiString(void);
void bridge_RtlUnwind(void);
void bridge_RtlRaiseException(void);
void bridge_RtlInitUnicodeString(void);
void bridge_RtlTimeFieldsToTime(void);
void bridge_RtlTimeToTimeFields(void);
void bridge_RtlRip(void);
void bridge_RtlAnsiStringToUnicodeString(void);
void bridge_RtlUnicodeStringToAnsiString(void);

/* kernel_xbox.c */

/* Bridges, for the ordinal table. */
void bridge_ExQueryNonVolatileSetting(void);
void bridge_XeLoadSection(void);
void bridge_XeUnloadSection(void);
void bridge_ExSaveNonVolatileSetting(void);
void bridge_PhyGetLinkState(void);
void bridge_PhyInitialize(void);

/* kernel_hal.c */

/* Bridges, for the ordinal table. */
void bridge_HalReturnToFirmware(void);
void bridge_KfRaiseIrql(void);
void bridge_KfLowerIrql(void);
void bridge_KeRaiseIrqlToDpcLevel(void);
void bridge_KeQueryPerformanceCounter(void);
void bridge_KeQueryPerformanceFrequency(void);
void bridge_KeQuerySystemTime(void);
void bridge_KeBugCheck(void);
void bridge_KeBugCheckEx(void);
void bridge_AvSetDisplayMode(void);
void bridge_HalReadSMCTrayState(void);
void bridge_HalRegisterShutdownNotification(void);
void bridge_AvGetSavedDataAddress(void);
void bridge_AvSendTVEncoderOption(void);
void bridge_KeStallExecutionProcessor(void);
void bridge_HalReadSMBusValue(void);
void bridge_HalWriteSMBusValue(void);
void bridge_HalReadWritePCISpace(void);
void bridge_HalRequestSoftwareInterrupt(void);
void bridge_HalClearSoftwareInterrupt(void);
void bridge_KeQueryInterruptTime(void);
void bridge_KeSaveFloatingPointState(void);
void bridge_KeRestoreFloatingPointState(void);
void bridge_NtSetSystemTime(void);
void bridge_DbgBreakPoint(void);
void bridge_AvSetSavedDataAddress(void);
void bridge_HalDisableSystemInterrupt(void);
void bridge_HalInitiateShutdown(void);
void bridge_HalIsResetOrShutdownPending(void);
void bridge_WRITE_PORT_BUFFER_ULONG(void);
void bridge_WRITE_PORT_BUFFER_USHORT(void);

/* kernel_sync.c */

/* Signal a guest dispatcher object, for the timer thread. Returns the
 * previous state. */
uint32_t xbox_dispatcher_signal(uint32_t va);
/* Bridges, for the ordinal table. */
void bridge_NtCreateEvent(void);
void bridge_KeSetEvent(void);
void bridge_KeWaitForSingleObject(void);
void bridge_NtWaitForSingleObject(void);
void bridge_NtClearEvent(void);
void bridge_NtSetEvent(void);
void bridge_NtPulseEvent(void);
void bridge_NtWaitForSingleObjectEx(void);
void bridge_NtWaitForMultipleObjectsEx(void);
void bridge_NtCreateMutant(void);
void bridge_NtReleaseMutant(void);
void bridge_NtCreateSemaphore(void);
void bridge_NtReleaseSemaphore(void);
void bridge_KeWaitForMultipleObjects(void);

/* kernel_file.c */

void bridge_build_oa(uint32_t obj_attrs_va, XBOX_OBJECT_ATTRIBUTES* oa, XBOX_ANSI_STRING* name);

/* Bridges, for the ordinal table. */
void bridge_NtCreateFile(void);
void bridge_NtOpenFile(void);
void bridge_NtReadFile(void);
void bridge_NtWriteFile(void);
void bridge_NtQueryInformationFile(void);
void bridge_NtSetInformationFile(void);
void bridge_NtQueryVolumeInformationFile(void);
void bridge_NtQueryFullAttributesFile(void);
void bridge_NtFlushBuffersFile(void);
void bridge_NtDeleteFile(void);
void bridge_NtQueryDirectoryFile(void);
void bridge_NtOpenSymbolicLinkObject(void);
void bridge_NtQuerySymbolicLinkObject(void);
void bridge_IoCreateFile(void);
void bridge_NtDeviceIoControlFile(void);
void bridge_NtFsControlFile(void);
void bridge_NtCreateDirectoryObject(void);

/* kernel_io.c */

/* Bridges, for the ordinal table. */
void bridge_IoCreateSymbolicLink(void);
void bridge_IoCreateDevice(void);
void bridge_IoDeleteDevice(void);
void bridge_IoBuildDeviceIoControlRequest(void);
void bridge_IoBuildSynchronousFsdRequest(void);
void bridge_IoDeleteSymbolicLink(void);
void bridge_IoInitializeIrp(void);
void bridge_IoInvalidDeviceRequest(void);
void bridge_IoMarkIrpMustComplete(void);
void bridge_IoSetIoCompletion(void);
void bridge_IoStartNextPacket(void);
void bridge_IoStartNextPacketByKey(void);
void bridge_IoStartPacket(void);
void bridge_IoSynchronousDeviceIoControlRequest(void);
void bridge_IoSynchronousFsdRequest(void);
void bridge_IofCallDriver(void);
void bridge_IofCompleteRequest(void);

#endif /* XBOX_KERNEL_BRIDGE_H */
