"""
Run kernel bridge bodies, compiled verbatim from the kernel files that hold
them: kernel_handle.c, xbox_virtual.c, kernel_thread.c, kernel_hal.c and kernel_io.c.

Run: python3 -m pytest tools/kernel_audit/test_bridge_bodies.py

test_bridge_ordinals.py checks the routing and stack-size tables; it cannot
see a bridge that reads the wrong argument or never writes its result. Each
body here is cut out of the source with the macros it uses and run against a
small guest memory, so the test follows the bridge as it is edited. Skips
without a C compiler.

NtProtectVirtualMemory (204) and KeSetDisableBoostThread (144) were unbridged
in JSRF. The fallback popped the right number of bytes and returned 0, but
VirtualProtect's *OldProtect was never written.
"""

import os
import re
import subprocess
import sys

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", ".."))

from tools.recomp import c_fixture  # noqa: E402

KERNEL = os.path.join(os.path.dirname(__file__), "..", "..", "src", "kernel")
HANDLE_C = os.path.join(KERNEL, "kernel_handle.c")
MEMORY_C = os.path.join(KERNEL, "xbox_virtual.c")
THREAD_C = os.path.join(KERNEL, "kernel_thread.c")
BRIDGE_H = os.path.join(KERNEL, "kernel_bridge.h")
# The log the bridges write to, and the folder its header is in.
SRC = os.path.join(os.path.dirname(__file__), "..", "..", "src")
RECOMP_LOG_C = os.path.join(SRC, "platform", "recomp_log.c")

_PRELUDE = r"""
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "platform/recomp_log.h"
static uint32_t guest[0x400];
uint32_t g_eax, g_esp;
ptrdiff_t g_xbox_mem_offset;
static size_t xbox_GetMappedSize(void) { return sizeof guest; }
"""

# This audit checks the bridge's arguments and writeback. The full mapping,
# page permissions and guest allocator run together in tests/virtual_memory.
_PAGES = r"""
#define STATUS_INVALID_PARAMETER 0xC000000Du
#define VM_PAGE_BYTES 4096u
#define XBOX_HEAP_BASE 0x10000u
#define XBOX_HEAP_TOP 0x20000u
static void xbox_heap_lock(void) {}
static void xbox_heap_unlock(void) {}
static uint32_t change(uint32_t base, uint32_t bytes, uint32_t protection, uint32_t *old)
{
    if (base != XBOX_HEAP_BASE || bytes != VM_PAGE_BYTES || protection != 2 || !old)
        return STATUS_INVALID_PARAMETER;
    *old = 4;
    return 0;
}
"""

_MAIN = r"""
int main(void)
{
    g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)guest;
    g_esp = 0x100;

    /* VirtualProtect(buf, size, PAGE_READONLY, &old) with old zeroed first */
    BRIDGE_MEM32(0x100) = 0x180;
    BRIDGE_MEM32(0x104) = 0x184;
    BRIDGE_MEM32(0x108) = 0x02;
    BRIDGE_MEM32(0x10C) = 0x188;
    BRIDGE_MEM32(0x180) = XBOX_HEAP_BASE + 12;
    BRIDGE_MEM32(0x184) = 380;
    BRIDGE_MEM32(0x188) = 0;
    bridge_NtProtectVirtualMemory();
    if (g_eax != 0 || BRIDGE_MEM32(0x188) != 0x04) return 1;
    if (BRIDGE_MEM32(0x180) != XBOX_HEAP_BASE || BRIDGE_MEM32(0x184) != VM_PAGE_BYTES) return 4;

    BRIDGE_MEM32(0x10C) = 0;
    bridge_NtProtectVirtualMemory();
    if (g_eax != 0xC0000005u) return 2;

    g_eax = 0xFFFFFFFFu;
    bridge_KeSetDisableBoostThread();
    if (g_eax != 0) return 3;
    return 0;
}
"""

_FAILURES = {
    1: "NtProtectVirtualMemory did not succeed with *OldProtect = PAGE_READWRITE",
    2: "NtProtectVirtualMemory took a null OldProtect",
    3: "KeSetDisableBoostThread did not report boosts as not disabled",
    4: "NtProtectVirtualMemory did not return the rounded base and size",
}


def _read(path):
    with open(path, encoding="utf-8", errors="replace") as fh:
        return fh.read()


def _cut(path, pattern, flags=re.M):
    m = re.search(pattern, _read(path), flags)
    assert m, f"could not locate {pattern!r} in {os.path.basename(path)}"
    return m.group(0)


def _function(path, name):
    return _cut(path, r"^(?:static )?\w+ %s\([^)]*\)\n\{.*?\n\}\n" % name,
                re.M | re.S)


def test_protect_and_boost_bridges(tmp_path):
    cc = c_fixture.compiler()
    if not cc:
        pytest.skip("C compiler unavailable")
    source = "\n".join([
        _PRELUDE,
        _cut(BRIDGE_H, r"^#define BRIDGE_MEM32\(.*$"),
        _cut(BRIDGE_H, r"^#define STACK_ARG\(.*$"),
        _function(HANDLE_C, "bridge_out_ok"),
        _PAGES,
        _cut(MEMORY_C, r"^#define VM_BAD_POINTER .*$"),
        _cut(MEMORY_C, r"^#define PAGE_MASK .*$"),
        _function(MEMORY_C, "page_range"),
        _function(MEMORY_C, "inside"),
        "#define writable bridge_out_ok",
        _function(MEMORY_C, "bridge_NtProtectVirtualMemory"),
        _function(THREAD_C, "bridge_KeSetDisableBoostThread"),
        _MAIN,
    ])
    c, exe = tmp_path / "bridges.c", tmp_path / "bridges.exe"
    c.write_text(source)
    built = subprocess.run(c_fixture.command(cc, [c, os.path.abspath(RECOMP_LOG_C)], exe,
                                             include_dirs=[os.path.abspath(SRC)]), cwd=tmp_path,
                           capture_output=True, text=True)
    assert built.returncode == 0, built.stdout + built.stderr
    code = subprocess.run([str(exe)], capture_output=True, timeout=10).returncode
    assert code == 0, _FAILURES.get(code, f"exit {code}")


def test_xbox_packet_and_interrupt_arguments(tmp_path):
    """Run the actual bridges against receivers with the Xbox signatures.

    Use distinct words even past the last argument. In particular the key
    for 82 used to come from the slot after it.
    """
    cc = c_fixture.compiler()
    if not cc:
        pytest.skip("C compiler unavailable")
    hal = os.path.join(KERNEL, "kernel_hal.c")
    io = os.path.join(KERNEL, "kernel_io.c")
    source = "\n".join([
        _PRELUDE,
        _cut(BRIDGE_H, r"^#define BRIDGE_MEM32\(.*$"),
        _cut(BRIDGE_H, r"^#define STACK_ARG\(.*$"),
        _cut(BRIDGE_H, r"^#define XBOX_TO_NATIVE\(.*$"),
        r"""
typedef uint32_t *PULONG;
static int called;
static void xbox_HalDisableSystemInterrupt(uint32_t level)
{
    called = level == 0x200 ? 39 : -1;
}
static void xbox_IoStartNextPacket(void *device)
{
    called = device == XBOX_TO_NATIVE(0x200) ? 81 : -1;
}
static void xbox_IoStartNextPacketByKey(void *device, uint32_t key)
{
    called = device == XBOX_TO_NATIVE(0x200) && key == 0x300 ? 82 : -1;
}
static void xbox_IoStartPacket(void *device, void *irp, PULONG key)
{
    called = device == XBOX_TO_NATIVE(0x200) && irp == XBOX_TO_NATIVE(0x300)
             && key == XBOX_TO_NATIVE(0x400) ? 83 : -1;
}
""",
        _function(hal, "bridge_HalDisableSystemInterrupt"),
        _function(io, "bridge_IoStartNextPacket"),
        _function(io, "bridge_IoStartNextPacketByKey"),
        _function(io, "bridge_IoStartPacket"),
        r"""
int main(void)
{
    g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)guest;
    g_esp = 0x100;
    BRIDGE_MEM32(0x100) = 0x200;
    BRIDGE_MEM32(0x104) = 0x300;
    BRIDGE_MEM32(0x108) = 0x400;
    BRIDGE_MEM32(0x10c) = 0x500;
    bridge_HalDisableSystemInterrupt();
    if (called != 39) return 39;
    bridge_IoStartNextPacket();
    if (called != 81) return 81;
    bridge_IoStartNextPacketByKey();
    if (called != 82) return 82;
    bridge_IoStartPacket();
    if (called != 83) return 83;
    return 0;
}
""",
    ])
    c, exe = tmp_path / "arguments.c", tmp_path / "arguments.exe"
    c.write_text(source, encoding="utf-8")
    subprocess.run(c_fixture.command(cc, [c], exe, include_dirs=[os.path.abspath(SRC)]),
                   cwd=tmp_path, check=True)
    subprocess.run([str(exe)], check=True, timeout=10)
