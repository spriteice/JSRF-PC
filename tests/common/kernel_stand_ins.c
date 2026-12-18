/* Stand-ins for the kernel units a test does not link.
 *
 * A test links the unit it tests and the units that unit's code needs to
 * run; the rest of the runtime is here, one section per unit, each turned
 * on by its own macro on the test's command line (-DSTAND_IN_KERNEL_SCHED
 * and so on). The bridges in a kernel file name the guest's registers and
 * the units around them, so a test of that file's own functions links
 * these in place of them. None of the functions is meant to be called: each
 * says which stand-in it is and aborts, so a test that does reach one fails
 * at once and names the unit to link instead. The registers and guest
 * memory are plain variables, as in the runtime, and a test may set them.
 *
 * A test that comes to link one of these units drops its section from its
 * command line, and a section no test turns on goes.
 *
 * The declarations are the runtime's own headers, so a stand-in that no
 * longer matches its unit does not compile.
 */
#include <stdio.h>
#include <stdlib.h>
#include "kernel/kernel.h"
#include "kernel/xbox_memory_layout.h"
#include "kernel/kernel_bridge.h"

static void stand_in_called(const char *name)
{
    fprintf(stderr, "kernel_stand_ins: %s is a stand-in and was called; "
                    "link its unit instead\n", name);
    fflush(stderr);
    abort();
}

/* xbox_memory_layout.c: the guest's registers, where guest memory and the
 * game's code are, and the guest threads' stacks. */
#ifdef STAND_IN_XBOX_MEMORY_LAYOUT
#include "kernel/xbox_mirror_probe.h"
XboxMirrorProbe xbox_mirrors[XBOX_NUM_MIRRORS];
/* File tests have no contiguous allocations. */
int xbox_mem_host_write_begin(uint32_t va, uint32_t bytes) { (void)va; (void)bytes; return 1; }
void xbox_mem_host_write_end(uint32_t va, uint32_t bytes) { (void)va; (void)bytes; }
RECOMP_TLS uint32_t g_eax, g_ecx, g_edx, g_esp;
RECOMP_TLS uint32_t g_ebx, g_esi, g_edi;
RECOMP_TLS uint32_t g_fs_base, g_seh_ebp;
ptrdiff_t g_xbox_mem_offset;
uint32_t g_xbox_code_lo, g_xbox_code_hi;
uint32_t xbox_AllocThreadStack(void) { stand_in_called(__func__); return 0; }
uint32_t xbox_ThreadStackSize(void) { stand_in_called(__func__); return 0; }
uint32_t xbox_AllocThreadTib(void) { stand_in_called(__func__); return 0; }
void xbox_FreeThreadTib(uint32_t tib) { (void)tib; stand_in_called(__func__); }
void xbox_FreeThreadStack(uint32_t stack_top)
{
    (void)stack_top;
    stand_in_called(__func__);
}
#endif

/* xbox_heap.c */
#ifdef STAND_IN_XBOX_HEAP
uint32_t xbox_HeapAlloc(uint32_t size, uint32_t alignment, XboxHeapCall call)
{
    (void)size; (void)alignment; (void)call;
    stand_in_called(__func__);
    return 0;
}
#endif

/* The recompiled code's dispatch: the generated table and
 * port/overrides/recomp_manual.c. */
#ifdef STAND_IN_RECOMP_LOOKUP
recomp_func_t recomp_lookup(uint32_t xbox_va)
{
    (void)xbox_va;
    stand_in_called(__func__);
    return NULL;
}
recomp_func_t recomp_lookup_manual(uint32_t xbox_va)
{
    (void)xbox_va;
    stand_in_called(__func__);
    return NULL;
}
#endif

/* kernel_bridge.c: the routing and its log switches. */
#ifdef STAND_IN_KERNEL_BRIDGE
RECOMP_TLS uint32_t g_xbox_kernel_caller;
int kernel_io_on(void) { stand_in_called(__func__); return 0; }
recomp_func_t recomp_lookup_kernel(uint32_t xbox_va)
{
    (void)xbox_va;
    stand_in_called(__func__);
    return NULL;
}
#endif

/* kernel_sched.c: the guest lock and the kernel's threads. */
#ifdef STAND_IN_KERNEL_SCHED
void xbox_guest_lock_acquire(void) { stand_in_called(__func__); }
void xbox_guest_lock_release(void) { stand_in_called(__func__); }
int xbox_guest_lock_drop(void) { stand_in_called(__func__); return 0; }
void xbox_guest_lock_retake(int held)
{
    (void)held;
    stand_in_called(__func__);
}
int xbox_guest_lock_idle_takes_lock(void) { stand_in_called(__func__); return 0; }
void xbox_guest_lock_mark_idle(void) { stand_in_called(__func__); }
void guest_lock_hand_over_to_resumed(void) { stand_in_called(__func__); }
uint32_t gcs_caller(void) { stand_in_called(__func__); return 0; }
void kthread_starting(uint32_t routine, uint32_t ctx1)
{
    (void)routine; (void)ctx1;
    stand_in_called(__func__);
}
#endif

/* kernel_handle.c: the guest's handles. */
#ifdef STAND_IN_KERNEL_HANDLE
void bridge_write_handle(uint32_t handle_va, HANDLE h)
{
    (void)handle_va; (void)h;
    stand_in_called(__func__);
}
HANDLE bridge_resolve_handle(uint32_t token)
{
    (void)token;
    stand_in_called(__func__);
    return NULL;
}
#endif

/* kernel_apc.c: the file APCs. */
#ifdef STAND_IN_KERNEL_APC
void deliver_one_apc(uint32_t apc_routine, uint32_t apc_context, uint32_t iostatus)
{
    (void)apc_routine; (void)apc_context; (void)iostatus;
    stand_in_called(__func__);
}
void bridge_queue_apc(uint32_t apc_routine, uint32_t apc_context, uint32_t iostatus)
{
    (void)apc_routine; (void)apc_context; (void)iostatus;
    stand_in_called(__func__);
}
int bridge_deliver_pending_apcs(void) { stand_in_called(__func__); return 0; }
#endif

/* kernel_file.c: the object attributes a bridge reads from the guest. */
#ifdef STAND_IN_KERNEL_FILE
void bridge_build_oa(uint32_t obj_attrs_va, XBOX_OBJECT_ATTRIBUTES *oa, XBOX_ANSI_STRING *name)
{
    (void)obj_attrs_va; (void)oa; (void)name;
    stand_in_called(__func__);
}
#endif
