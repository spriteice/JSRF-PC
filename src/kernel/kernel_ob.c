/*
 * kernel_ob.c - Object Manager
 *
 * Implements object reference counting and handle-to-object resolution.
 *
 * The Xbox kernel uses a simplified NT object manager. Objects have reference
 * counts and can be looked up by handle or name. Since we use Win32 HANDLEs
 * directly, most of these are thin wrappers.
 *
 * ObfReferenceObject/ObfDereferenceObject use __fastcall on Xbox (parameter
 * in ECX register).
 *
 * The exports' bridges are here too, each beside the function it calls:
 * kernel_bridge.c routes the game's kernel calls to them, and
 * kernel_bridge.h declares them under this file.
 */

#include "kernel.h"
#include "platform/recomp_log.h"
#include "kernel_bridge.h"

/* ============================================================================
 * Reference Counting
 *
 * On Xbox, kernel objects have embedded reference counts. On Windows,
 * HANDLEs manage their own lifetime, so we track references loosely.
 *
 * ObfDereferenceObject: Decrements ref count. If it reaches zero on Xbox,
 * the object is freed. We approximate by closing the handle on deref.
 * However, since game code may hold multiple references, we only close
 * when explicitly told via NtClose. These become approximate no-ops.
 * ============================================================================ */

VOID __fastcall xbox_ObfReferenceObject(PVOID Object)
{
    /*
     * Increment reference count. With Win32 handles, the OS manages
     * the underlying reference count via DuplicateHandle/CloseHandle.
     * We don't need to track this separately for correctness.
     */
    (void)Object;
    XBOX_TRACE(XBOX_LOG_OB, "ObfReferenceObject: %p", Object);
}

VOID __fastcall xbox_ObfDereferenceObject(PVOID Object)
{
    /*
     * Decrement reference count. We don't close the handle here because
     * game code may still use it. The handle is closed via NtClose.
     */
    (void)Object;
    XBOX_TRACE(XBOX_LOG_OB, "ObfDereferenceObject: %p", Object);
}

/* ============================================================================
 * ObReferenceObjectByName
 *
 * Looks up a named kernel object. On Xbox, named objects include devices,
 * symbolic links, etc. Since we don't maintain a kernel object namespace,
 * this is stubbed to return not-found for most cases.
 * ============================================================================ */

NTSTATUS __stdcall xbox_ObReferenceObjectByName(
    PXBOX_ANSI_STRING ObjectName,
    ULONG Attributes,
    PVOID ObjectType,
    PVOID ParseContext,
    PVOID* Object)
{
    (void)Attributes;
    (void)ObjectType;
    (void)ParseContext;

    if (!Object)
        return STATUS_INVALID_PARAMETER;

    *Object = NULL;

    xbox_log(XBOX_LOG_WARN, XBOX_LOG_OB,
        "ObReferenceObjectByName: '%.*s' (not found - stubbed)",
        ObjectName ? ObjectName->Length : 0,
        ObjectName ? ObjectName->Buffer : "<null>");

    return STATUS_OBJECT_NAME_NOT_FOUND;
}

/* ── NtClose (ordinal 187) ───────────────────────────────
 * NTSTATUS NtClose(HANDLE Handle)
 * Handle is a value (not a pointer), so safe for generic call.
 */
/* Handle-table helpers; defined further below. Xbox memory slots are 32-bit
 * but native HANDLEs are 64-bit pointers, so handles are kept in a table and
 * referenced by tagged 32-bit tokens. */

void bridge_NtClose(void)
{
    uint32_t raw_handle = STACK_ARG(0);

    if (KERNEL_LOG_ON()) {
        recomp_log_i(RL_INFO, KERNEL, " NtClose: handle=0x%08X\n", raw_handle);
    }

    /* Close real handles but skip fake/synthetic ones */
    if (raw_handle && raw_handle != 0xDEAD0001u && raw_handle != 0xBEEF0010u) {
        HANDLE h = bridge_take_handle(raw_handle);
        if (h && h != INVALID_HANDLE_VALUE) {
            xbox_dir_context_release(h);
            CloseHandle(h);
        }
    }
    g_eax = 0; /* STATUS_SUCCESS */
}

/* ── ObReferenceObjectByHandle (ordinal 246) ─────────────── */
void bridge_ObReferenceObjectByHandle(void)
{
    /* Xbox: NTSTATUS ObReferenceObjectByHandle(HANDLE Handle, PVOID ObjectType, PVOID* Object)
     * 3 args (not 6 like Windows NT) */
    uint32_t handle = STACK_ARG(0);
    uint32_t obj_type = STACK_ARG(1);
    uint32_t object_ptr = STACK_ARG(2);
    (void)obj_type;
    /* Hand the handle back as the "object": the bridges that take a thread
     * object (KeQuery/SetBasePriorityThread) resolve it the same way they
     * resolve a handle, and -2 (NtCurrentThread) is recognised by both. A
     * NULL object made XAPI's GetThreadPriority dereference KTHREAD+0x16 of
     * address zero from the title's first worker thread. */
    if (object_ptr) {
        if (!bridge_out_ok(object_ptr, 4, "ObReferenceObjectByHandle")) {
            g_eax = 0xC0000005u;  /* STATUS_ACCESS_VIOLATION */
            return;
        }
        BRIDGE_MEM32(object_ptr) = handle;
    }
    g_eax = 0;  /* STATUS_SUCCESS */
}

/* ── ObfDereferenceObject (ordinal 250, fastcall: object in ecx)
 * Not STACK_ARG(0). Xbox uses __fastcall here, so the argument never reaches
 * the stack and the arg-size entry is 0. Reading it off the stack would
 * dereference whatever the caller happened to leave there. */
void bridge_ObfDereferenceObject(void)
{
    xbox_ObfDereferenceObject(XBOX_TO_NATIVE(g_ecx));
    g_eax = 0;
}

/* ══════════════════════════════════════════════════════════════════════════
 * More wrappers for xbox_* implementations that had no route. Same rule as
 * the block above: each one was checked against the memory-model bar --
 * reads/writes only happen at caller-supplied guest addresses, XBOX_TO_NATIVE
 * maps guest NULL to host NULL, and none of them allocates, frees, or hands
 * back a host pointer. Any exception is noted in place.
 * ══════════════════════════════════════════════════════════════════════════ */

/* ── ObfReferenceObject (ordinal 251, fastcall: object in ecx)
 * Mirror of 250. Xbox uses __fastcall here too, so the argument never reaches
 * the stack and the arg-size entry is 0; reading it off the stack would
 * dereference whatever the caller happened to leave there. */
void bridge_ObfReferenceObject(void)
{
    xbox_ObfReferenceObject(XBOX_TO_NATIVE(g_ecx));
    g_eax = 0;
}

/* ── ObReferenceObjectByName (ordinal 247, 5 args)
 *
 * The ANSI_STRING is rebuilt by hand (native struct has a 64-bit Buffer at
 * offset 8, the guest one a 32-bit Buffer at offset 4) and the Object
 * out-parameter is filled through a local so the 8-byte NULL store lands in a
 * local instead of spilling past a 4-byte guest slot. */
void bridge_ObReferenceObjectByName(void)
{
    uint32_t name_va   = STACK_ARG(0);
    uint32_t object_va = STACK_ARG(4);
    XBOX_ANSI_STRING name;
    PVOID object_local = NULL;

    if (!name_va) {
        g_eax = (uint32_t)STATUS_INVALID_PARAMETER;
        return;
    }
    name.Length        = BRIDGE_FIELD16(name_va, XBOX_ANSI_STRING32, Length);
    name.MaximumLength = BRIDGE_FIELD16(name_va, XBOX_ANSI_STRING32, MaximumLength);
    name.Buffer        = (PCHAR)XBOX_TO_NATIVE(BRIDGE_FIELD32(name_va, XBOX_ANSI_STRING32, Buffer));

    g_eax = (uint32_t)xbox_ObReferenceObjectByName(
        &name, STACK_ARG(1), XBOX_TO_NATIVE(STACK_ARG(2)),
        XBOX_TO_NATIVE(STACK_ARG(3)), &object_local);
    if (object_va)
        BRIDGE_MEM32(object_va) =
            bridge_truncate_ptr(object_local, "ObReferenceObjectByName");
}

/* ── NtDuplicateObject (ordinal 197, 3 args)
 *
 * Xbox NtDuplicateObject has one process, and the handle table is ours: a
 * by-value source token in, a 4-byte guest slot for the duplicated target.
 * The source resolves through the table, DuplicateHandle produces a real
 * native handle, and the target lands via bridge_write_handle as a fresh
 * token -- same shape as NtCreateEvent. DUPLICATE_CLOSE_SOURCE also closes
 * the native handle behind the source token, which is why the source token is
 * NOT consumed here (the OS handle it wraps is gone after this call). */
void bridge_NtDuplicateObject(void)
{
    uint32_t target_va = STACK_ARG(1);
    HANDLE src = bridge_resolve_handle(STACK_ARG(0));
    HANDLE dup = NULL;
    DWORD opts = 0;

    if (!target_va) {
        g_eax = 0xC000000Du;   /* STATUS_INVALID_PARAMETER */
        return;
    }
    if (STACK_ARG(2) & 0x1) opts |= DUPLICATE_CLOSE_SOURCE;
    if (STACK_ARG(2) & 0x2) opts |= DUPLICATE_SAME_ACCESS;

    if (!DuplicateHandle(GetCurrentProcess(), src, GetCurrentProcess(),
                         &dup, 0, FALSE, opts)) {
        g_eax = 0xC0000001u;   /* STATUS_UNSUCCESSFUL */
        return;
    }
    bridge_write_handle(target_va, dup);
    g_eax = 0;
}
