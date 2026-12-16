/* Include after the bridge declarations and the private crypto bridges. */
#ifndef XBOX_KERNEL_ROUTES_H
#define XBOX_KERNEL_ROUTES_H

#include <stddef.h>
#include <stdint.h>

typedef void (*bridge_func_t)(void);

/* A zero VA leaves the thunk on the existing fallback path. Offset zero
 * itself is valid (XboxHardwareInfo), so missing storage uses -1. */
static inline uint32_t kernel_data_va_for_ordinal(unsigned ordinal)
{
    switch (ordinal) {
#define KERNEL_FUNCTION(ord, name, cc, bytes, route, flags, timeout)
#define KERNEL_DATA(ord, name, slot) \
    case ord: return (slot) == -1 ? 0 : XBOX_KERNEL_DATA_BASE + (slot);
#include "../../tools/xbe_parser/kernel_exports.inc"
#undef KERNEL_DATA
#undef KERNEL_FUNCTION
    default: return 0;
    }
}

/* Bytes following the return address that the guest callee removes. For
 * these fastcall exports the first two DWORDs, if present, use ECX/EDX.
 * Unknown is distinct from a genuine zero even for an unbridged call. */
static inline int stdcall_args_for_ordinal(unsigned ordinal)
{
    switch (ordinal) {
#define POP_STDCALL(n) (n)
#define POP_FASTCALL(n) ((n) > 8 ? (n) - 8 : 0)
#define POP_CDECL(n) 0
#define KERNEL_FUNCTION(ord, name, cc, bytes, route, flags, timeout) \
    case ord: return POP_##cc(bytes);
#define KERNEL_DATA(ord, name, slot)
#include "../../tools/xbe_parser/kernel_exports.inc"
#undef KERNEL_DATA
#undef KERNEL_FUNCTION
#undef POP_CDECL
#undef POP_FASTCALL
#undef POP_STDCALL
    default: return -1;
    }
}

/* Only opt in after checking guest allocations, handles and out-pointers.
 * Having an xbox_* host implementation does not make a bridge safe. */
static inline bridge_func_t bridge_for_ordinal(unsigned ordinal)
{
    switch (ordinal) {
#define ROUTE_BRIDGE(fn) fn
#define ROUTE_STUB(fn) NULL
#define KERNEL_FUNCTION(ord, name, cc, bytes, route, flags, timeout) \
    case ord: return ROUTE_##route(bridge_##name);
#define KERNEL_DATA(ord, name, slot)
#include "../../tools/xbe_parser/kernel_exports.inc"
#undef KERNEL_DATA
#undef KERNEL_FUNCTION
#undef ROUTE_STUB
#undef ROUTE_BRIDGE
    default: return NULL;
    }
}

/* Cached for both the main import run and the lookbehind slots. */
typedef struct {
    bridge_func_t bridge;
    int pop_bytes;
    int unknown;
} KernelFunctionSlot;

static inline KernelFunctionSlot resolve_function_slot(unsigned ordinal)
{
    int bytes = stdcall_args_for_ordinal(ordinal);
    KernelFunctionSlot slot = { bridge_for_ordinal(ordinal), bytes < 0 ? 0 : bytes, bytes < 0 };
    return slot;
}

#endif
