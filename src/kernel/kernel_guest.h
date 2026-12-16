/*
 * kernel_guest.h - 32-bit Xbox kernel records visible to the guest.
 *
 * Layouts from XboxDev/nxdk fafbe41, lib/xboxkrnl/xboxkrnl.h (CC0-1.0,
 * see NOTICE). Processor fields also reflect JSRF's fs-relative accesses.
 * Pointer members are Xbox VAs. Translate them only at the host boundary.
 * Use offsets for bridge accesses to preserve their width and volatility.
 */
#ifndef XBOX_KERNEL_GUEST_H
#define XBOX_KERNEL_GUEST_H

#include <stddef.h>
#include <stdint.h>
#include "platform/xbox_winnt.h"

typedef uint32_t XBOX_GUEST_PTR;

/* Keep address arithmetic in the guest's 32-bit address space. */
#define GUEST_OFFSET(type, field) ((uint32_t)offsetof(type, field))

typedef struct {
    XBOX_GUEST_PTR Flink, Blink;
} XBOX_LIST_ENTRY;

typedef struct {
    uint8_t Type, Absolute, Size, Inserted;
    int32_t SignalState;
    XBOX_LIST_ENTRY WaitListHead;
} XBOX_DISPATCHER_HEADER;

typedef struct _XBOX_KDPC {
    int16_t Type;
    uint8_t Inserted, Padding;
    XBOX_LIST_ENTRY DpcListEntry;
    XBOX_GUEST_PTR DeferredRoutine, DeferredContext;
    XBOX_GUEST_PTR SystemArgument1, SystemArgument2;
} XBOX_KDPC, *PXBOX_KDPC;

typedef struct {
    XBOX_DISPATCHER_HEADER Header;
    uint64_t DueTime;
    XBOX_LIST_ENTRY TimerListEntry;
    XBOX_GUEST_PTR Dpc;
    int32_t Period;
} XBOX_KTIMER;

typedef struct {
    XBOX_GUEST_PTR ServiceRoutine, ServiceContext;
    uint32_t BusInterruptLevel, Irql;
    uint8_t Connected, ShareVector, Mode, Padding7;
    uint32_t ServiceCount;
    uint32_t DispatchCode[22];
} XBOX_KINTERRUPT;

/* Prefixes only. The loader reserves separate backing for the KPRCB
 * reached via Prcb and the start of the inline PrcbData at fs:[0x28]. */
typedef struct {
    XBOX_GUEST_PTR ExceptionList, StackBase, StackLimit;
    XBOX_GUEST_PTR SubSystemTib, FiberData, ArbitraryUserPointer, Self;
} XBOX_NT_TIB;

typedef struct {
    XBOX_GUEST_PTR CurrentThread;
    uint8_t Unused[0x250 - sizeof(XBOX_GUEST_PTR)];
    XBOX_GUEST_PTR DebugMonitorData;
} XBOX_KPRCB_PREFIX;

typedef struct {
    XBOX_NT_TIB NtTib;
    XBOX_GUEST_PTR SelfPcr, Prcb;
    uint8_t Irql, Padding[3];
    struct { XBOX_GUEST_PTR CurrentThread; } PrcbData;
} XBOX_KPCR_PREFIX;

typedef struct {
    XBOX_DISPATCHER_HEADER Header;
    XBOX_LIST_ENTRY MutantListHead;
    uint32_t KernelTime;
    XBOX_GUEST_PTR StackBase, StackLimit, KernelStack, TlsData;
} XBOX_KTHREAD_PREFIX;

/* kernel.h also has native helper records with translated pointers. */
typedef struct {
    uint16_t Length, MaximumLength;
    XBOX_GUEST_PTR Buffer;
} XBOX_ANSI_STRING32;
typedef XBOX_ANSI_STRING32 XBOX_UNICODE_STRING32;

typedef struct {
    uint32_t RootDirectory;
    XBOX_GUEST_PTR ObjectName;
    uint32_t Attributes;
} XBOX_OBJECT_ATTRIBUTES32;

typedef struct {
    union { int32_t Status; XBOX_GUEST_PTR Pointer; };
    uint32_t Information;
} XBOX_IO_STATUS_BLOCK32;

typedef struct {
    XBOX_GUEST_PTR BaseAddress, AllocationBase;
    uint32_t AllocationProtect, RegionSize, State, Protect, Type;
} XBOX_MEMORY_BASIC_INFORMATION;

typedef struct {
    XBOX_GUEST_PTR Next, Handler;
} XBOX_EXCEPTION_REGISTRATION;

typedef struct {
    uint32_t ExceptionCode, ExceptionFlags;
    XBOX_GUEST_PTR ExceptionRecord, ExceptionAddress;
    uint32_t NumberParameters, ExceptionInformation[15];
} XBOX_EXCEPTION_RECORD;

/* IoCreateDevice exposes a truncated allocation. Describe only its
 * prefix here. The backing size is a port detail, not sizeof(DEVICE_OBJECT). */
typedef struct {
    int16_t Type;
    uint16_t Size;
    int32_t ReferenceCount;
    XBOX_GUEST_PTR DriverObject, MountedOrSelfDevice, CurrentIrp;
    uint32_t Flags;
    XBOX_GUEST_PTR DeviceExtension;
    uint8_t DeviceType, StartIoFlags;
    int8_t StackSize;
    uint8_t DeletePending;
} XBOX_DEVICE_OBJECT_PREFIX;

typedef struct {
    LARGE_INTEGER Cylinders;
    uint32_t MediaType, TracksPerCylinder, SectorsPerTrack, BytesPerSector;
} XBOX_DISK_GEOMETRY;

typedef struct {
    LARGE_INTEGER StartingOffset, PartitionLength;
    uint32_t HiddenSectors, PartitionNumber;
    uint8_t PartitionType, BootIndicator, RecognizedPartition, RewritePartition;
    uint32_t Padding;
} XBOX_PARTITION_INFORMATION;

/* FILE_BASIC_INFORMATION */
typedef struct _XBOX_FILE_BASIC_INFORMATION {
    LARGE_INTEGER CreationTime;
    LARGE_INTEGER LastAccessTime;
    LARGE_INTEGER LastWriteTime;
    LARGE_INTEGER ChangeTime;
    ULONG         FileAttributes;
} XBOX_FILE_BASIC_INFORMATION, *PXBOX_FILE_BASIC_INFORMATION;

/* FILE_STANDARD_INFORMATION */
typedef struct _XBOX_FILE_STANDARD_INFORMATION {
    LARGE_INTEGER AllocationSize;
    LARGE_INTEGER EndOfFile;
    ULONG         NumberOfLinks;
    BOOLEAN       DeletePending;
    BOOLEAN       Directory;
} XBOX_FILE_STANDARD_INFORMATION, *PXBOX_FILE_STANDARD_INFORMATION;

/* FILE_POSITION_INFORMATION */
typedef struct _XBOX_FILE_POSITION_INFORMATION {
    LARGE_INTEGER CurrentByteOffset;
} XBOX_FILE_POSITION_INFORMATION, *PXBOX_FILE_POSITION_INFORMATION;

/* FILE_END_OF_FILE_INFORMATION */
typedef struct _XBOX_FILE_END_OF_FILE_INFORMATION {
    LARGE_INTEGER EndOfFile;
} XBOX_FILE_END_OF_FILE_INFORMATION, *PXBOX_FILE_END_OF_FILE_INFORMATION;

/* FILE_DISPOSITION_INFORMATION */
typedef struct _XBOX_FILE_DISPOSITION_INFORMATION {
    BOOLEAN DeleteFile;
} XBOX_FILE_DISPOSITION_INFORMATION, *PXBOX_FILE_DISPOSITION_INFORMATION;

/* FILE_NETWORK_OPEN_INFORMATION (used by NtQueryFullAttributesFile) */
typedef struct _XBOX_FILE_NETWORK_OPEN_INFORMATION {
    LARGE_INTEGER CreationTime;
    LARGE_INTEGER LastAccessTime;
    LARGE_INTEGER LastWriteTime;
    LARGE_INTEGER ChangeTime;
    LARGE_INTEGER AllocationSize;
    LARGE_INTEGER EndOfFile;
    ULONG         FileAttributes;
} XBOX_FILE_NETWORK_OPEN_INFORMATION, *PXBOX_FILE_NETWORK_OPEN_INFORMATION;

/* FILE_DIRECTORY_INFORMATION (NtQueryDirectoryFile) */
typedef struct _XBOX_FILE_DIRECTORY_INFORMATION {
    ULONG         NextEntryOffset;
    ULONG         FileIndex;
    LARGE_INTEGER CreationTime;
    LARGE_INTEGER LastAccessTime;
    LARGE_INTEGER LastWriteTime;
    LARGE_INTEGER ChangeTime;
    LARGE_INTEGER EndOfFile;
    LARGE_INTEGER AllocationSize;
    ULONG         FileAttributes;
    ULONG         FileNameLength;
    CHAR          FileName[1]; /* Variable length */
} XBOX_FILE_DIRECTORY_INFORMATION, *PXBOX_FILE_DIRECTORY_INFORMATION;

/* FS_SIZE_INFORMATION */
typedef struct _XBOX_FILE_FS_SIZE_INFORMATION {
    LARGE_INTEGER TotalAllocationUnits;
    LARGE_INTEGER AvailableAllocationUnits;
    ULONG         SectorsPerAllocationUnit;
    ULONG         BytesPerSector;
} XBOX_FILE_FS_SIZE_INFORMATION, *PXBOX_FILE_FS_SIZE_INFORMATION;

/* Memory statistics */
typedef struct _XBOX_MM_STATISTICS {
    ULONG Length;
    ULONG TotalPhysicalPages;
    ULONG AvailablePages;
    ULONG VirtualMemoryBytesCommitted;
    ULONG VirtualMemoryBytesReserved;
    ULONG CachePagesCommitted;
    ULONG PoolPagesCommitted;
    ULONG StackPagesCommitted;
    ULONG ImagePagesCommitted;
} XBOX_MM_STATISTICS, *PXBOX_MM_STATISTICS;

/* Xbox TIME_FIELDS (same as Windows) */
typedef struct _XBOX_TIME_FIELDS {
    SHORT Year;
    SHORT Month;
    SHORT Day;
    SHORT Hour;
    SHORT Minute;
    SHORT Second;
    SHORT Milliseconds;
    SHORT Weekday;
} XBOX_TIME_FIELDS, *PXBOX_TIME_FIELDS;

/* Xbox hardware info */
typedef struct _XBOX_HARDWARE_INFO {
    ULONG Flags;
    UCHAR GpuRevision;
    UCHAR McpRevision;
    UCHAR Reserved[2];
} XBOX_HARDWARE_INFO;

/* Xbox kernel version */
typedef struct _XBOX_KRNL_VERSION {
    USHORT Major;
    USHORT Minor;
    USHORT Build;
    USHORT Qfe;
} XBOX_KRNL_VERSION;

/* Launch data page */
typedef struct _XBOX_LAUNCH_DATA_PAGE {
    ULONG LaunchDataType;
    ULONG TitleId;
    CHAR  LaunchPath[520];
    ULONG Flags;
    UCHAR Pad[492];
    UCHAR LaunchData[3072];
} XBOX_LAUNCH_DATA_PAGE, *PXBOX_LAUNCH_DATA_PAGE;

/* Fail the production build if the host ABI changes a guest boundary. */
#ifdef __cplusplus
#define XBOX_LAYOUT_ASSERT static_assert
#else
#define XBOX_LAYOUT_ASSERT _Static_assert
#endif
#define XBOX_CHECK_SIZE(type, bytes) XBOX_LAYOUT_ASSERT(sizeof(type) == (bytes), #type " size")
#define XBOX_CHECK_OFFSET(type, field, offset) \
    XBOX_LAYOUT_ASSERT(offsetof(type, field) == (offset), #type "." #field)

XBOX_CHECK_SIZE(XBOX_GUEST_PTR, 4);
XBOX_CHECK_SIZE(XBOX_DISPATCHER_HEADER, 16);
XBOX_CHECK_SIZE(XBOX_KDPC, 28);
XBOX_CHECK_SIZE(XBOX_KTIMER, 40);
XBOX_CHECK_SIZE(XBOX_KINTERRUPT, 112);
XBOX_CHECK_OFFSET(XBOX_KDPC, DeferredRoutine, 12);
XBOX_CHECK_OFFSET(XBOX_KINTERRUPT, Irql, 12);
XBOX_CHECK_OFFSET(XBOX_KINTERRUPT, ShareVector, 17);
XBOX_CHECK_OFFSET(XBOX_KINTERRUPT, Mode, 18);
XBOX_CHECK_OFFSET(XBOX_KPCR_PREFIX, Prcb, 0x20);
XBOX_CHECK_OFFSET(XBOX_KPCR_PREFIX, Irql, 0x24);
XBOX_CHECK_OFFSET(XBOX_KPCR_PREFIX, PrcbData.CurrentThread, 0x28);
XBOX_CHECK_OFFSET(XBOX_KPRCB_PREFIX, DebugMonitorData, 0x250);
XBOX_CHECK_OFFSET(XBOX_KTHREAD_PREFIX, TlsData, 0x28);
XBOX_CHECK_SIZE(XBOX_ANSI_STRING32, 8);
XBOX_CHECK_SIZE(XBOX_OBJECT_ATTRIBUTES32, 12);
XBOX_CHECK_SIZE(XBOX_IO_STATUS_BLOCK32, 8);
XBOX_CHECK_SIZE(XBOX_MEMORY_BASIC_INFORMATION, 28);
XBOX_CHECK_SIZE(XBOX_EXCEPTION_RECORD, 80);
XBOX_CHECK_SIZE(XBOX_EXCEPTION_REGISTRATION, 8);
XBOX_CHECK_OFFSET(XBOX_DEVICE_OBJECT_PREFIX, DeviceExtension, 0x18);
XBOX_CHECK_SIZE(XBOX_DISK_GEOMETRY, 24);
XBOX_CHECK_SIZE(XBOX_PARTITION_INFORMATION, 32);
XBOX_CHECK_SIZE(XBOX_FILE_BASIC_INFORMATION, 40);
XBOX_CHECK_SIZE(XBOX_FILE_STANDARD_INFORMATION, 24);
XBOX_CHECK_SIZE(XBOX_FILE_POSITION_INFORMATION, 8);
XBOX_CHECK_SIZE(XBOX_FILE_END_OF_FILE_INFORMATION, 8);
XBOX_CHECK_SIZE(XBOX_FILE_DISPOSITION_INFORMATION, 1);
XBOX_CHECK_SIZE(XBOX_FILE_NETWORK_OPEN_INFORMATION, 56);
XBOX_CHECK_SIZE(XBOX_FILE_DIRECTORY_INFORMATION, 72);
XBOX_CHECK_OFFSET(XBOX_FILE_DIRECTORY_INFORMATION, FileName, 64);
XBOX_CHECK_SIZE(XBOX_FILE_FS_SIZE_INFORMATION, 24);
XBOX_CHECK_SIZE(XBOX_MM_STATISTICS, 36);
XBOX_CHECK_SIZE(XBOX_TIME_FIELDS, 16);
XBOX_CHECK_SIZE(XBOX_HARDWARE_INFO, 8);
XBOX_CHECK_SIZE(XBOX_KRNL_VERSION, 8);
XBOX_CHECK_SIZE(XBOX_LAUNCH_DATA_PAGE, 4096);
XBOX_CHECK_OFFSET(XBOX_LAUNCH_DATA_PAGE, LaunchData, 1024);

#undef XBOX_CHECK_OFFSET
#undef XBOX_CHECK_SIZE
#undef XBOX_LAYOUT_ASSERT
#endif
