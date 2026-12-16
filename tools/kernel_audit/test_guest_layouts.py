"""Compile the production guest records against independent Xbox ABI values."""

from pathlib import Path
import subprocess
import sys

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tools.recomp import c_fixture  # noqa: E402

SRC = ROOT / "src"

# XboxDev/nxdk fafbe41 lib/xboxkrnl/xboxkrnl.h, CC0-1.0 (see NOTICE).
# Sizes and offsets assume the console's 32-bit pointers and 8-byte
# LARGE_INTEGER alignment. Also check the fs paths JSRF reads directly.
LAYOUTS = r"""
#include "kernel/kernel_guest.h"

#define SIZE(t, n) _Static_assert(sizeof(t) == n, #t)
#define FIELD(t, f, pos, bytes) \
    _Static_assert(offsetof(t, f) == pos && sizeof(((t *)0)->f) == bytes, #t "." #f)

SIZE(XBOX_GUEST_PTR, 4);
SIZE(XBOX_DISPATCHER_HEADER, 16);
FIELD(XBOX_DISPATCHER_HEADER, Type, 0, 1);
FIELD(XBOX_DISPATCHER_HEADER, SignalState, 4, 4);
FIELD(XBOX_DISPATCHER_HEADER, WaitListHead, 8, 8);
SIZE(XBOX_KTIMER, 40);
FIELD(XBOX_KTIMER, Header, 0, 16);
FIELD(XBOX_KTIMER, DueTime, 16, 8);
FIELD(XBOX_KTIMER, TimerListEntry, 24, 8);
FIELD(XBOX_KTIMER, Dpc, 32, 4);
FIELD(XBOX_KTIMER, Period, 36, 4);

SIZE(XBOX_KDPC, 28);
FIELD(XBOX_KDPC, Type, 0, 2);
FIELD(XBOX_KDPC, Inserted, 2, 1);
FIELD(XBOX_KDPC, DpcListEntry, 4, 8);
FIELD(XBOX_KDPC, DeferredRoutine, 12, 4);
FIELD(XBOX_KDPC, DeferredContext, 16, 4);
FIELD(XBOX_KDPC, SystemArgument1, 20, 4);
FIELD(XBOX_KDPC, SystemArgument2, 24, 4);
SIZE(XBOX_KINTERRUPT, 112);
FIELD(XBOX_KINTERRUPT, ServiceRoutine, 0, 4);
FIELD(XBOX_KINTERRUPT, ServiceContext, 4, 4);
FIELD(XBOX_KINTERRUPT, BusInterruptLevel, 8, 4);
FIELD(XBOX_KINTERRUPT, Irql, 12, 4);
FIELD(XBOX_KINTERRUPT, Connected, 16, 1);
FIELD(XBOX_KINTERRUPT, ShareVector, 17, 1);
FIELD(XBOX_KINTERRUPT, Mode, 18, 1);
FIELD(XBOX_KINTERRUPT, ServiceCount, 20, 4);
FIELD(XBOX_KINTERRUPT, DispatchCode, 24, 88);

FIELD(XBOX_KPCR_PREFIX, NtTib.ExceptionList, 0, 4);
FIELD(XBOX_KPCR_PREFIX, NtTib.StackBase, 4, 4);
FIELD(XBOX_KPCR_PREFIX, NtTib.StackLimit, 8, 4);
FIELD(XBOX_KPCR_PREFIX, NtTib.Self, 0x18, 4);
FIELD(XBOX_KPCR_PREFIX, Prcb, 0x20, 4);
FIELD(XBOX_KPCR_PREFIX, Irql, 0x24, 1);
FIELD(XBOX_KPCR_PREFIX, PrcbData.CurrentThread, 0x28, 4);
FIELD(XBOX_KPRCB_PREFIX, CurrentThread, 0, 4);
FIELD(XBOX_KPRCB_PREFIX, DebugMonitorData, 0x250, 4);
FIELD(XBOX_KTHREAD_PREFIX, TlsData, 0x28, 4);

SIZE(XBOX_ANSI_STRING32, 8);
FIELD(XBOX_ANSI_STRING32, Length, 0, 2);
FIELD(XBOX_ANSI_STRING32, MaximumLength, 2, 2);
FIELD(XBOX_ANSI_STRING32, Buffer, 4, 4);
SIZE(XBOX_UNICODE_STRING32, 8);
FIELD(XBOX_UNICODE_STRING32, Buffer, 4, 4);
SIZE(XBOX_OBJECT_ATTRIBUTES32, 12);
FIELD(XBOX_OBJECT_ATTRIBUTES32, RootDirectory, 0, 4);
FIELD(XBOX_OBJECT_ATTRIBUTES32, ObjectName, 4, 4);
FIELD(XBOX_OBJECT_ATTRIBUTES32, Attributes, 8, 4);
SIZE(XBOX_IO_STATUS_BLOCK32, 8);
FIELD(XBOX_IO_STATUS_BLOCK32, Status, 0, 4);
FIELD(XBOX_IO_STATUS_BLOCK32, Information, 4, 4);
SIZE(XBOX_MEMORY_BASIC_INFORMATION, 28);
FIELD(XBOX_MEMORY_BASIC_INFORMATION, BaseAddress, 0, 4);
FIELD(XBOX_MEMORY_BASIC_INFORMATION, AllocationBase, 4, 4);
FIELD(XBOX_MEMORY_BASIC_INFORMATION, AllocationProtect, 8, 4);
FIELD(XBOX_MEMORY_BASIC_INFORMATION, RegionSize, 12, 4);
FIELD(XBOX_MEMORY_BASIC_INFORMATION, State, 16, 4);
FIELD(XBOX_MEMORY_BASIC_INFORMATION, Protect, 20, 4);
FIELD(XBOX_MEMORY_BASIC_INFORMATION, Type, 24, 4);
SIZE(XBOX_MM_STATISTICS, 36);
FIELD(XBOX_MM_STATISTICS, ImagePagesCommitted, 32, 4);
SIZE(XBOX_TIME_FIELDS, 16);
FIELD(XBOX_TIME_FIELDS, Weekday, 14, 2);

SIZE(XBOX_FILE_BASIC_INFORMATION, 40);
FIELD(XBOX_FILE_BASIC_INFORMATION, FileAttributes, 32, 4);
SIZE(XBOX_FILE_STANDARD_INFORMATION, 24);
FIELD(XBOX_FILE_STANDARD_INFORMATION, EndOfFile, 8, 8);
FIELD(XBOX_FILE_STANDARD_INFORMATION, Directory, 21, 1);
SIZE(XBOX_FILE_POSITION_INFORMATION, 8);
SIZE(XBOX_FILE_END_OF_FILE_INFORMATION, 8);
SIZE(XBOX_FILE_DISPOSITION_INFORMATION, 1);
SIZE(XBOX_FILE_NETWORK_OPEN_INFORMATION, 56);
FIELD(XBOX_FILE_NETWORK_OPEN_INFORMATION, FileAttributes, 48, 4);
SIZE(XBOX_FILE_DIRECTORY_INFORMATION, 72);
FIELD(XBOX_FILE_DIRECTORY_INFORMATION, EndOfFile, 40, 8);
FIELD(XBOX_FILE_DIRECTORY_INFORMATION, FileNameLength, 60, 4);
FIELD(XBOX_FILE_DIRECTORY_INFORMATION, FileName, 64, 1);
SIZE(XBOX_FILE_FS_SIZE_INFORMATION, 24);
FIELD(XBOX_FILE_FS_SIZE_INFORMATION, BytesPerSector, 20, 4);
FIELD(XBOX_DEVICE_OBJECT_PREFIX, DeviceExtension, 0x18, 4);
FIELD(XBOX_DEVICE_OBJECT_PREFIX, StartIoFlags, 0x1D, 1);
FIELD(XBOX_DEVICE_OBJECT_PREFIX, StackSize, 0x1E, 1);
SIZE(XBOX_DISK_GEOMETRY, 24);
FIELD(XBOX_DISK_GEOMETRY, TracksPerCylinder, 12, 4);
SIZE(XBOX_PARTITION_INFORMATION, 32);
FIELD(XBOX_PARTITION_INFORMATION, PartitionType, 24, 1);
SIZE(XBOX_LAUNCH_DATA_PAGE, 4096);
FIELD(XBOX_LAUNCH_DATA_PAGE, LaunchDataType, 0, 4);
FIELD(XBOX_LAUNCH_DATA_PAGE, TitleId, 4, 4);
FIELD(XBOX_LAUNCH_DATA_PAGE, LaunchPath, 8, 520);
FIELD(XBOX_LAUNCH_DATA_PAGE, Flags, 528, 4);
FIELD(XBOX_LAUNCH_DATA_PAGE, LaunchData, 1024, 3072);
SIZE(XBOX_HARDWARE_INFO, 8);
FIELD(XBOX_HARDWARE_INFO, Flags, 0, 4);
FIELD(XBOX_HARDWARE_INFO, GpuRevision, 4, 1);
FIELD(XBOX_HARDWARE_INFO, McpRevision, 5, 1);
SIZE(XBOX_KRNL_VERSION, 8);
FIELD(XBOX_KRNL_VERSION, Qfe, 6, 2);
"""


def test_guest_layouts(tmp_path):
    cc = c_fixture.compiler()
    if not cc:
        pytest.skip("C compiler unavailable")
    source = tmp_path / "layouts.c"
    source.write_text(LAYOUTS, encoding="utf-8")
    command = c_fixture.command(cc, [source], tmp_path / "layouts.o",
                                include_dirs=[SRC], compile_only=True)
    result = subprocess.run(command, cwd=tmp_path, capture_output=True, text=True)
    assert result.returncode == 0, result.stdout + result.stderr
