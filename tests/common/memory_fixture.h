/* Synthetic address space for each stand-alone memory bridge test. */
#pragma once
#include "kernel.h"
#include "kernel_bridge.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

RECOMP_TLS uint32_t g_esp, g_eax;
ptrdiff_t g_xbox_mem_offset;
uint32_t g_xbox_code_lo = 0x10000, g_xbox_code_hi = 0x20000;
uint32_t g_xbox_image_lo = 0x10000, g_xbox_image_hi = 0x22001;
size_t g_xbox_total_ram = 64u << 20, g_xbox_map_size = 80u << 20;
size_t xbox_GetMappedSize(void) { return g_xbox_map_size; }
void *xbox_GetMemoryBase(void) { return (void *)(uintptr_t)g_xbox_mem_offset; }
int kernel_call_count(void) { return 1; }
long kernel_log_budget(void) { return 0; }
void xbox_log(int level, const char *subsystem, const char *fmt, ...) { }
static uint8_t *window;
void *xbox_GetContiguousMemory(void) { return window; }

#define CHECK_VM(test) do { if (!(test)) { \
    fprintf(stderr, "%s:%d: %s (eax=%08X)\n", __FILE__, __LINE__, #test, g_eax); \
    exit(1); } } while (0)

enum { P = 4096, BASE = 0x2010, SIZE_VA = 0x2014, OLD = 0x2018, INFO = 0x2020 };
#define ARG(i) BRIDGE_MEM32(g_esp + 4u * (i))
#define RW PAGE_READWRITE
#define RO PAGE_READONLY

/* The POSIX shim's VirtualQuery cannot tell us the host permissions. */
static DWORD host_page(uint32_t va)
{
    uintptr_t addr = va - XBOX_CONTIG_BASE < XBOX_CONTIG_SIZE
                   ? (uintptr_t)(window + (va - XBOX_CONTIG_BASE))
                   : (uintptr_t)XBOX_TO_NATIVE_NONNULL(va);
#ifdef _WIN32
    MEMORY_BASIC_INFORMATION info;
    CHECK_VM(VirtualQuery((void *)addr, &info, sizeof info) == sizeof info);
    return info.Protect;
#else
    FILE *f = fopen("/proc/self/maps", "r");
    char line[512], perm[5];
    unsigned long lo, hi;
    CHECK_VM(f);
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "%lx-%lx %4s", &lo, &hi, perm) == 3 && lo <= addr && addr < hi) {
            fclose(f);
            return perm[1] == 'w' ? RW : perm[0] == 'r' ? RO : PAGE_NOACCESS;
        }
    }
    fclose(f);
    return 0;
#endif
}
