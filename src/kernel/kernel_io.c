/*
 * kernel_io.c - I/O Manager Stubs
 *
 * Implements IoCreateDevice, IoDeleteDevice, IRP management, and I/O
 * completion stubs.
 *
 * The Xbox I/O manager is used internally by XDK libraries (DSOUND, D3D,
 * storage drivers). Since we replace those libraries entirely with Win32
 * equivalents, most I/O manager functions are stubs that return success.
 *
 * The exports' bridges are here too, each beside the function it calls:
 * kernel_bridge.c routes the game's kernel calls to them, and
 * kernel_bridge.h declares them under this file.
 */

#include "kernel.h"
#include <string.h>
#include "kernel_bridge.h"

/* ============================================================================
 * Device Management
 *
 * IoCreateDevice/IoDeleteDevice create kernel device objects. Since we
 * don't have real kernel drivers, we allocate dummy objects that satisfy
 * the interface without actual device functionality.
 * ============================================================================ */

/* Minimal device object - just enough to not crash if someone reads fields */
typedef struct _XBOX_FAKE_DEVICE {
    ULONG Type;
    ULONG Size;
    PVOID DeviceExtension;
    PVOID DriverObject;
} XBOX_FAKE_DEVICE;

NTSTATUS __stdcall xbox_IoCreateDevice(
    PVOID DriverObject,
    ULONG DeviceExtensionSize,
    PXBOX_ANSI_STRING DeviceName,
    ULONG DeviceType,
    BOOLEAN Exclusive,
    PVOID* DeviceObject)
{
    XBOX_FAKE_DEVICE* device;
    ULONG total_size;

    (void)DriverObject;
    (void)DeviceType;
    (void)Exclusive;

    if (!DeviceObject)
        return STATUS_INVALID_PARAMETER;

    total_size = sizeof(XBOX_FAKE_DEVICE) + DeviceExtensionSize;
    device = (XBOX_FAKE_DEVICE*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, total_size);
    if (!device) {
        *DeviceObject = NULL;
        return STATUS_NO_MEMORY;
    }

    device->Type = DeviceType;
    device->Size = total_size;
    device->DriverObject = DriverObject;
    device->DeviceExtension = (DeviceExtensionSize > 0)
        ? (PVOID)((UCHAR*)device + sizeof(XBOX_FAKE_DEVICE))
        : NULL;

    *DeviceObject = device;

    xbox_log(XBOX_LOG_DEBUG, XBOX_LOG_IO,
        "IoCreateDevice: '%.*s' type=%u ext_size=%u → %p",
        DeviceName ? DeviceName->Length : 0,
        DeviceName ? DeviceName->Buffer : "<null>",
        DeviceType, DeviceExtensionSize, device);

    return STATUS_SUCCESS;
}

VOID __stdcall xbox_IoDeleteDevice(PVOID DeviceObject)
{
    if (DeviceObject) {
        xbox_log(XBOX_LOG_DEBUG, XBOX_LOG_IO,
            "IoDeleteDevice: %p", DeviceObject);
        HeapFree(GetProcessHeap(), 0, DeviceObject);
    }
}

/* ============================================================================
 * IRP Management Stubs
 *
 * IRPs (I/O Request Packets) are the core mechanism for driver I/O on Xbox.
 * Since we don't use real drivers, these are all stubs.
 * ============================================================================ */

VOID __stdcall xbox_IoInitializeIrp(PVOID Irp, USHORT PacketSize, CCHAR StackSize)
{
    (void)StackSize;
    if (Irp)
        memset(Irp, 0, PacketSize);
}

VOID __stdcall xbox_IoStartNextPacket(PVOID DeviceObject)
{
    (void)DeviceObject;
}

VOID __stdcall xbox_IoStartNextPacketByKey(PVOID DeviceObject, ULONG Key)
{
    (void)DeviceObject;
    (void)Key;
}

VOID __stdcall xbox_IoStartPacket(PVOID DeviceObject, PVOID Irp, PULONG Key)
{
    (void)DeviceObject;
    (void)Irp;
    (void)Key;
}

VOID __stdcall xbox_IoMarkIrpMustComplete(PVOID Irp)
{
    (void)Irp;
}

/* ============================================================================
 * I/O Completion Ports
 * ============================================================================ */

NTSTATUS __stdcall xbox_IoSetIoCompletion(
    PVOID IoCompletion,
    PVOID KeyContext,
    PVOID ApcContext,
    NTSTATUS IoStatus,
    ULONG_PTR IoStatusInformation)
{
    (void)IoCompletion;
    (void)KeyContext;
    (void)ApcContext;
    (void)IoStatus;
    (void)IoStatusInformation;

    xbox_log(XBOX_LOG_TRACE, XBOX_LOG_IO,
        "IoSetIoCompletion: completion=%p status=0x%08X (stubbed)",
        IoCompletion, IoStatus);

    return STATUS_SUCCESS;
}

/* ============================================================================
 * Synchronous Device I/O
 *
 * These functions perform synchronous I/O through the driver stack.
 * Stubbed since we replace all Xbox drivers.
 * ============================================================================ */

NTSTATUS __stdcall xbox_IoSynchronousDeviceIoControlRequest(
    ULONG IoControlCode,
    PVOID DeviceObject,
    PVOID InputBuffer,
    ULONG InputBufferLength,
    PVOID OutputBuffer,
    ULONG OutputBufferLength,
    PULONG ReturnedOutputBufferLength,
    BOOLEAN InternalDeviceIoControl)
{
    (void)IoControlCode;
    (void)DeviceObject;
    (void)InputBuffer;
    (void)InputBufferLength;
    (void)OutputBuffer;
    (void)OutputBufferLength;
    (void)InternalDeviceIoControl;

    if (ReturnedOutputBufferLength)
        *ReturnedOutputBufferLength = 0;

    xbox_log(XBOX_LOG_TRACE, XBOX_LOG_IO,
        "IoSynchronousDeviceIoControlRequest: ioctl=0x%08X device=%p (stubbed)",
        IoControlCode, DeviceObject);

    return STATUS_SUCCESS;
}

NTSTATUS __stdcall xbox_IoBuildDeviceIoControlRequest(
    ULONG IoControlCode,
    PVOID DeviceObject,
    PVOID InputBuffer,
    ULONG InputBufferLength,
    PVOID OutputBuffer,
    ULONG OutputBufferLength,
    BOOLEAN InternalDeviceIoControl,
    HANDLE Event,
    PXBOX_IO_STATUS_BLOCK IoStatusBlock)
{
    (void)IoControlCode;
    (void)DeviceObject;
    (void)InputBuffer;
    (void)InputBufferLength;
    (void)OutputBuffer;
    (void)OutputBufferLength;
    (void)InternalDeviceIoControl;
    (void)Event;

    if (IoStatusBlock) {
        IoStatusBlock->Status = STATUS_SUCCESS;
        IoStatusBlock->Information = 0;
    }

    return STATUS_SUCCESS;
}

NTSTATUS __stdcall xbox_IoSynchronousFsdRequest(
    ULONG MajorFunction,
    PVOID DeviceObject,
    PVOID Buffer,
    ULONG Length,
    PLARGE_INTEGER StartingOffset)
{
    (void)MajorFunction;
    (void)DeviceObject;
    (void)Buffer;
    (void)Length;
    (void)StartingOffset;

    xbox_log(XBOX_LOG_TRACE, XBOX_LOG_IO,
        "IoSynchronousFsdRequest: major=%u device=%p (stubbed)",
        MajorFunction, DeviceObject);

    return STATUS_SUCCESS;
}

PVOID __stdcall xbox_IoBuildSynchronousFsdRequest(
    ULONG MajorFunction,
    PVOID DeviceObject,
    PVOID Buffer,
    ULONG Length,
    PLARGE_INTEGER StartingOffset,
    HANDLE Event,
    PXBOX_IO_STATUS_BLOCK IoStatusBlock)
{
    (void)DeviceObject;
    (void)Buffer;
    (void)Length;
    (void)StartingOffset;
    (void)Event;

    /*
     * Returns a built IRP for the caller to hand to IofCallDriver. We have no
     * driver stack, so there is nothing meaningful to build. Returning NULL is
     * the documented allocation-failure path, which callers already handle;
     * inventing a fake IRP would only push the failure to whoever dereferences
     * it. IoStatusBlock is filled in so a caller that reads it without checking
     * the return sees a coherent result.
     */
    if (IoStatusBlock) {
        IoStatusBlock->Status = STATUS_SUCCESS;
        IoStatusBlock->Information = 0;
    }

    xbox_log(XBOX_LOG_WARN, XBOX_LOG_IO,
        "IoBuildSynchronousFsdRequest: major=%u len=%u - no driver stack, returning NULL",
        MajorFunction, Length);

    return NULL;
}

/* ============================================================================
 * Driver Dispatch
 *
 * IofCallDriver/IofCompleteRequest are __fastcall on Xbox (the 'f' suffix).
 * Getting the convention wrong here corrupts the stack at every call site.
 * ============================================================================ */

NTSTATUS __fastcall xbox_IofCallDriver(PVOID DeviceObject, PVOID Irp)
{
    (void)DeviceObject;
    (void)Irp;

    xbox_log(XBOX_LOG_TRACE, XBOX_LOG_IO,
        "IofCallDriver: device=%p irp=%p (stubbed)", DeviceObject, Irp);

    return STATUS_SUCCESS;
}

VOID __fastcall xbox_IofCompleteRequest(PVOID Irp, CCHAR PriorityBoost)
{
    (void)Irp;
    (void)PriorityBoost;
}

NTSTATUS __stdcall xbox_IoInvalidDeviceRequest(PVOID DeviceObject, PVOID Irp)
{
    (void)DeviceObject;
    (void)Irp;

    /*
     * The default dispatch entry for major functions a driver does not handle.
     * Its whole contract is to reject, so this is a real implementation rather
     * than a stub.
     */
    return STATUS_INVALID_DEVICE_REQUEST;
}

/* ============================================================================
 * Symbolic Links
 *
 * Games create links like \??\D: -> \Device\Cdrom0. Actual path translation is
 * table-driven in kernel_path.c, which already knows the standard Xbox drive
 * letters, so these only need to record the mapping and stay consistent:
 * creating a duplicate must collide, and deleting an unknown link must fail.
 * ============================================================================ */

#define XBOX_MAX_SYMLINKS 32

typedef struct _XBOX_SYMLINK {
    char link[64];
    char target[128];
    BOOL used;
} XBOX_SYMLINK;

static XBOX_SYMLINK g_symlinks[XBOX_MAX_SYMLINKS];

/* Copy a counted, non-NUL-terminated ANSI_STRING into a C buffer. */
static void xbox_copy_ansi(char* dst, size_t dst_size, PXBOX_ANSI_STRING src)
{
    size_t n;

    if (!dst || dst_size == 0)
        return;
    dst[0] = '\0';
    if (!src || !src->Buffer)
        return;

    n = (size_t)src->Length;
    if (n >= dst_size)
        n = dst_size - 1;
    memcpy(dst, src->Buffer, n);
    dst[n] = '\0';
}

static XBOX_SYMLINK* xbox_find_symlink(const char* name)
{
    int i;
    for (i = 0; i < XBOX_MAX_SYMLINKS; i++) {
        if (g_symlinks[i].used && strcmp(g_symlinks[i].link, name) == 0)
            return &g_symlinks[i];
    }
    return NULL;
}

const char* xbox_LookupSymbolicLink(const char* link)
{
    XBOX_SYMLINK* entry;

    if (!link)
        return NULL;
    entry = xbox_find_symlink(link);
    return entry ? entry->target : NULL;
}

NTSTATUS __stdcall xbox_IoCreateSymbolicLink(
    PXBOX_ANSI_STRING SymbolicLinkName,
    PXBOX_ANSI_STRING DeviceName)
{
    char link[64], target[128];
    int i;

    if (!SymbolicLinkName)
        return STATUS_INVALID_PARAMETER;

    xbox_copy_ansi(link, sizeof(link), SymbolicLinkName);
    xbox_copy_ansi(target, sizeof(target), DeviceName);

    if (link[0] == '\0')
        return STATUS_INVALID_PARAMETER;

    if (xbox_find_symlink(link)) {
        xbox_log(XBOX_LOG_WARN, XBOX_LOG_IO,
            "IoCreateSymbolicLink: '%s' already exists", link);
        return STATUS_OBJECT_NAME_COLLISION;
    }

    for (i = 0; i < XBOX_MAX_SYMLINKS; i++) {
        if (!g_symlinks[i].used) {
            g_symlinks[i].used = TRUE;
            strcpy(g_symlinks[i].link, link);
            strcpy(g_symlinks[i].target, target);
            xbox_log(XBOX_LOG_DEBUG, XBOX_LOG_IO,
                "IoCreateSymbolicLink: '%s' -> '%s'", link, target);
            return STATUS_SUCCESS;
        }
    }

    xbox_log(XBOX_LOG_ERROR, XBOX_LOG_IO,
        "IoCreateSymbolicLink: table full (%d), dropping '%s'",
        XBOX_MAX_SYMLINKS, link);
    return STATUS_INSUFFICIENT_RESOURCES;
}

NTSTATUS __stdcall xbox_IoDeleteSymbolicLink(PXBOX_ANSI_STRING SymbolicLinkName)
{
    char link[64];
    XBOX_SYMLINK* entry;

    if (!SymbolicLinkName)
        return STATUS_INVALID_PARAMETER;

    xbox_copy_ansi(link, sizeof(link), SymbolicLinkName);
    entry = xbox_find_symlink(link);
    if (!entry) {
        xbox_log(XBOX_LOG_WARN, XBOX_LOG_IO,
            "IoDeleteSymbolicLink: '%s' not found", link);
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }

    xbox_log(XBOX_LOG_DEBUG, XBOX_LOG_IO, "IoDeleteSymbolicLink: '%s'", link);
    entry->used = FALSE;
    entry->link[0] = '\0';
    entry->target[0] = '\0';
    return STATUS_SUCCESS;
}

/* IoCreateSymbolicLink (ordinal 67, 2 args)
 *
 * Was a bare "return STATUS_SUCCESS": the title was told its link existed and
 * nothing recorded it. Titles mount their own drive letters this way --
 * Wreckless links \??\Z: to \Device\Harddisk0\Partition1\ and then loads
 * every asset through z:\ -- so dropping the link left xbox_translate_path
 * applying the generic "Z: is the cache partition" rule, and every asset open
 * failed with ERROR_FILE_NOT_FOUND a whole boot later.
 *
 * Both arguments are guest ANSI_STRINGs whose Buffer field holds a guest VA,
 * so passing the structs straight through would have xbox_copy_ansi read a
 * 32-bit guest address as a 64-bit host pointer. Rebuild them by hand, the way
 * bridge_RtlEqualString does.
 */
void bridge_IoCreateSymbolicLink(void)
{
    uint32_t link_va   = STACK_ARG(0);
    uint32_t target_va = STACK_ARG(1);
    XBOX_ANSI_STRING link, target;

    if (!link_va) {
        g_eax = 0xC000000Du;  /* STATUS_INVALID_PARAMETER */
        return;
    }
    link.Length        = BRIDGE_FIELD16(link_va, XBOX_ANSI_STRING32, Length);
    link.MaximumLength = BRIDGE_FIELD16(link_va, XBOX_ANSI_STRING32, MaximumLength);
    link.Buffer        = (PCHAR)XBOX_TO_NATIVE(BRIDGE_FIELD32(link_va, XBOX_ANSI_STRING32, Buffer));

    if (target_va) {
        target.Length        = BRIDGE_FIELD16(target_va, XBOX_ANSI_STRING32, Length);
        target.MaximumLength = BRIDGE_FIELD16(target_va, XBOX_ANSI_STRING32, MaximumLength);
        target.Buffer        = (PCHAR)XBOX_TO_NATIVE(BRIDGE_FIELD32(target_va, XBOX_ANSI_STRING32, Buffer));
    } else {
        target.Length = target.MaximumLength = 0;
        target.Buffer = NULL;
    }

    g_eax = (uint32_t)xbox_IoCreateSymbolicLink(&link,
                                                target_va ? &target : NULL);
}

/* ── IoCreateDevice (ordinal 65, 6 args) ────────────────
 *
 * NTSTATUS IoCreateDevice(PDRIVER_OBJECT DriverObject,
 *                         ULONG DeviceExtensionSize,
 *                         PANSI_STRING DeviceName,
 *                         DEVICE_TYPE DeviceType,
 *                         BOOLEAN Exclusive,
 *                         PDEVICE_OBJECT *DeviceObject);
 *
 * Deliberately does NOT call xbox_IoCreateDevice. That one allocates from the
 * host heap and writes a 64-bit native pointer through this 4-byte guest
 * out-parameter -- the memory-model mismatch the NOT ROUTED note below
 * describes. The object has to live in guest memory because the caller
 * immediately walks it, so allocate it there.
 *
 * Leaving the ordinal unbridged was not the safe option it looked like: the
 * unresolved thunk returns 0, which is STATUS_SUCCESS, so the title proceeds
 * with a NULL device. Wreckless reads DeviceExtension from it and `rep stosd`s
 * DeviceExtensionSize bytes through the NULL, erasing the fake TIB at guest
 * VA 0. The crash surfaced in SetLastError, thousands of calls later.
 *
 * Keep the existing reservation and extension address. The bridge writes
 * only a prefix of the console's DEVICE_OBJECT.
 */
#define DEVICE_OBJECT_RESERVATION 0x38u

void bridge_IoCreateDevice(void)
{
    uint32_t extension_size = STACK_ARG(1);
    uint32_t device_type    = STACK_ARG(3);
    uint32_t out_va         = STACK_ARG(5);
    uint32_t object_va;

    if (!out_va) {
        g_eax = 0xC000000Du;   /* STATUS_INVALID_PARAMETER */
        return;
    }

    object_va = xbox_HeapAlloc(DEVICE_OBJECT_RESERVATION + extension_size, 16, XBOX_HEAP_DEVICE);
    if (!object_va) {
        g_eax = 0xC000009Au;   /* STATUS_INSUFFICIENT_RESOURCES */
        return;
    }

    memset(XBOX_TO_NATIVE_NONNULL(object_va), 0,
           DEVICE_OBJECT_RESERVATION + extension_size);
    BRIDGE_FIELD16(object_va, XBOX_DEVICE_OBJECT_PREFIX, Size) = (uint16_t)DEVICE_OBJECT_RESERVATION;
    BRIDGE_FIELD32(object_va, XBOX_DEVICE_OBJECT_PREFIX, ReferenceCount) = 1;
    BRIDGE_FIELD32(object_va, XBOX_DEVICE_OBJECT_PREFIX, DriverObject) = STACK_ARG(0);
    BRIDGE_FIELD32(object_va, XBOX_DEVICE_OBJECT_PREFIX, DeviceExtension) =
        extension_size ? object_va + DEVICE_OBJECT_RESERVATION : 0;
    BRIDGE_FIELD8(object_va, XBOX_DEVICE_OBJECT_PREFIX, DeviceType)  = (uint8_t)device_type;
    /* Preserve the existing +0x1D write. nxdk puts StackSize one byte later. */
    BRIDGE_FIELD8(object_va, XBOX_DEVICE_OBJECT_PREFIX, StartIoFlags) = 1;

    BRIDGE_MEM32(out_va) = object_va;
    g_eax = 0;                                          /* STATUS_SUCCESS   */
}

/* ── IoDeleteDevice (ordinal 68, 1 arg)
 *
 * Same memory model as MmUnmapIoSpace: bridge_IoCreateDevice allocates the
 * device object on the guest heap, so deletion has to answer there too --
 * HeapFree (what xbox_IoDeleteDevice calls) would free a pointer that heap
 * never saw. */
void bridge_IoDeleteDevice(void)
{
    xbox_HeapFree(STACK_ARG(0), XBOX_HEAP_DEVICE);
    g_eax = 0;
}

/* ── I/O Manager stubs (ordinals 61, 62, 69, 73, 74, 79, 81-87, 359)
 *
 * The Xbox I/O manager is used internally by the XDK libraries we replace, so
 * these are all stubs whose contract is a return value plus occasional writes
 * to caller-supplied guest structures (IRP, IO_STATUS_BLOCK, symlink table).
 * None of them hands back a pointer the title dereferences.
 *
 * IofCallDriver / IofCompleteRequest are __fastcall on Xbox, so their
 * arguments live in ecx/edx, never on the stack -- the arg-size entries are 0
 * and reading STACK_ARG would dereference whatever the caller left there.
 */
void bridge_IoBuildDeviceIoControlRequest(void)
{
    g_eax = (uint32_t)xbox_IoBuildDeviceIoControlRequest(
        STACK_ARG(0), XBOX_TO_NATIVE(STACK_ARG(1)),
        XBOX_TO_NATIVE(STACK_ARG(2)), STACK_ARG(3),
        XBOX_TO_NATIVE(STACK_ARG(4)), STACK_ARG(5),
        (BOOLEAN)STACK_ARG(6), bridge_resolve_handle(STACK_ARG(7)),
        (PXBOX_IO_STATUS_BLOCK)XBOX_TO_NATIVE(STACK_ARG(8)));
}

void bridge_IoBuildSynchronousFsdRequest(void)
{
    g_eax = bridge_truncate_ptr((void *)xbox_IoBuildSynchronousFsdRequest(
        STACK_ARG(0), XBOX_TO_NATIVE(STACK_ARG(1)),
        XBOX_TO_NATIVE(STACK_ARG(2)), STACK_ARG(3),
        XBOX_TO_NATIVE(STACK_ARG(4)), bridge_resolve_handle(STACK_ARG(5)),
        (PXBOX_IO_STATUS_BLOCK)XBOX_TO_NATIVE(STACK_ARG(6))),
        "IoBuildSynchronousFsdRequest");
}

void bridge_IoDeleteSymbolicLink(void)
{
    uint32_t name_va = STACK_ARG(0);
    XBOX_ANSI_STRING name;

    if (!name_va) {
        g_eax = 0xC000000Du;   /* STATUS_INVALID_PARAMETER */
        return;
    }
    name.Length        = BRIDGE_FIELD16(name_va, XBOX_ANSI_STRING32, Length);
    name.MaximumLength = BRIDGE_FIELD16(name_va, XBOX_ANSI_STRING32, MaximumLength);
    name.Buffer        = (PCHAR)XBOX_TO_NATIVE(BRIDGE_FIELD32(name_va, XBOX_ANSI_STRING32, Buffer));

    g_eax = (uint32_t)xbox_IoDeleteSymbolicLink(&name);
}

void bridge_IoInitializeIrp(void)
{
    xbox_IoInitializeIrp(XBOX_TO_NATIVE(STACK_ARG(0)),
        (USHORT)STACK_ARG(1), (CCHAR)STACK_ARG(2));
    g_eax = 0;
}

void bridge_IoInvalidDeviceRequest(void)
{
    g_eax = (uint32_t)xbox_IoInvalidDeviceRequest(
        XBOX_TO_NATIVE(STACK_ARG(0)), XBOX_TO_NATIVE(STACK_ARG(1)));
}

void bridge_IoMarkIrpMustComplete(void)
{
    xbox_IoMarkIrpMustComplete(XBOX_TO_NATIVE(STACK_ARG(0)));
    g_eax = 0;
}

void bridge_IoSetIoCompletion(void)
{
    g_eax = (uint32_t)xbox_IoSetIoCompletion(
        XBOX_TO_NATIVE(STACK_ARG(0)), XBOX_TO_NATIVE(STACK_ARG(1)),
        XBOX_TO_NATIVE(STACK_ARG(2)), (NTSTATUS)STACK_ARG(3),
        (ULONG_PTR)STACK_ARG(4));
}

void bridge_IoStartNextPacket(void)
{
    xbox_IoStartNextPacket(XBOX_TO_NATIVE(STACK_ARG(0)));
    g_eax = 0;
}

void bridge_IoStartNextPacketByKey(void)
{
    xbox_IoStartNextPacketByKey(XBOX_TO_NATIVE(STACK_ARG(0)), STACK_ARG(1));
    g_eax = 0;
}

void bridge_IoStartPacket(void)
{
    xbox_IoStartPacket(XBOX_TO_NATIVE(STACK_ARG(0)),
        XBOX_TO_NATIVE(STACK_ARG(1)), (PULONG)XBOX_TO_NATIVE(STACK_ARG(2)));
    g_eax = 0;
}

void bridge_IoSynchronousDeviceIoControlRequest(void)
{
    g_eax = (uint32_t)xbox_IoSynchronousDeviceIoControlRequest(
        STACK_ARG(0), XBOX_TO_NATIVE(STACK_ARG(1)),
        XBOX_TO_NATIVE(STACK_ARG(2)), STACK_ARG(3),
        XBOX_TO_NATIVE(STACK_ARG(4)), STACK_ARG(5),
        (PULONG)XBOX_TO_NATIVE(STACK_ARG(6)), (BOOLEAN)STACK_ARG(7));
}

void bridge_IoSynchronousFsdRequest(void)
{
    g_eax = (uint32_t)xbox_IoSynchronousFsdRequest(
        STACK_ARG(0), XBOX_TO_NATIVE(STACK_ARG(1)),
        XBOX_TO_NATIVE(STACK_ARG(2)), STACK_ARG(3),
        XBOX_TO_NATIVE(STACK_ARG(4)));
}

void bridge_IofCallDriver(void)
{
    g_eax = (uint32_t)xbox_IofCallDriver(XBOX_TO_NATIVE(g_ecx),
                                        XBOX_TO_NATIVE(g_edx));
}

void bridge_IofCompleteRequest(void)
{
    xbox_IofCompleteRequest(XBOX_TO_NATIVE(g_ecx), (CCHAR)g_edx);
    g_eax = 0;
}
