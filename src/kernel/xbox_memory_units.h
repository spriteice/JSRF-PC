/* What xbox_memory_layout.c and the units split from it share: nv2a_device.c
 * (the NV2A's acknowledgements, kick, queue and mirrors), recomp_abi.c (the
 * ABI check and the guest's non-local jumps) and xbox_contig.c (the
 * contiguous allocator). Moved as it was. */

#ifndef XBOX_MEMORY_UNITS_H
#define XBOX_MEMORY_UNITS_H

#include "xbox_memory_layout.h"
#include "platform/switches.h"
#include <stdlib.h>
#include <unistd.h>
#include "kernel.h"
#include <stdio.h>
#include <time.h>
#include <string.h>
#include <setjmp.h>
#include <signal.h>
#include "platform/recomp_log.h"

/* NV2A GPU register aperture (see MemoryLayoutInit). Backed as plain RAM so
 * that D3D8 code linked into the title can poke it without faulting. */
#define XBOX_NV2A_BASE 0xFD000000u
#define XBOX_NV2A_SIZE (16u * 1024u * 1024u)

/* Shared between the units since the split. */
extern void *g_memory_base;
extern size_t g_memory_size;
extern ptrdiff_t g_memory_offset;
extern void *g_contig_memory;
extern void *g_nv2a_memory;
extern HANDLE g_nv2a_ack_thread;
extern volatile LONG g_nv2a_ack_stop;
extern void *g_mcpx_regs;
extern int nv2a_device_trace;
void xbox_Nv2aAckStart(void);
extern RECOMP_TLS uint32_t g_eax;
extern RECOMP_TLS uint32_t g_esp;
extern RECOMP_TLS uint32_t g_ebx;
extern RECOMP_TLS uint32_t g_esi;
extern RECOMP_TLS uint32_t g_edi;
extern RECOMP_TLS uint32_t g_seh_ebp;
extern RECOMP_TLS uint32_t g_ebp;
extern volatile uint32_t g_icall_trace[16];
extern volatile uint32_t g_icall_trace_idx;

#endif /* XBOX_MEMORY_UNITS_H */
