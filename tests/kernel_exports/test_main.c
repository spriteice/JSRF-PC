/* Exercise the production slot resolver. Each stand-in identifies which
 * bridge a synthetic call actually reached without starting the kernel. */
#include <stdio.h>
#include "kernel/xbox_memory_layout.h"
#include "kernel/kernel_exports.h"

static const char *called;
#define DEFINE_BRIDGE(fn, label) static void fn(void) { called = label; }
#define DEFINE_STUB(fn, label)
#define KERNEL_FUNCTION(ord, name, cc, bytes, route, flags, timeout) \
    DEFINE_##route(bridge_##name, #name)
#define KERNEL_DATA(ord, name, slot)
#include "../../tools/xbe_parser/kernel_exports.inc"
#undef KERNEL_DATA
#undef KERNEL_FUNCTION
#undef DEFINE_STUB
#undef DEFINE_BRIDGE

#include "kernel/kernel_routes.h"

int main(void)
{
    for (unsigned ordinal = 0; ordinal <= 379; ++ordinal) {
        KernelFunctionSlot slot = resolve_function_slot(ordinal);
        uint32_t data = kernel_data_va_for_ordinal(ordinal);
        called = "-";
        if (slot.bridge)
            slot.bridge();
        printf("%u %s %d %d %u %u %d\n", ordinal, called, slot.pop_bytes,
               slot.unknown, (unsigned)data, kernel_call_flags(ordinal),
               kernel_timeout_arg(ordinal));
    }
    /* Offset zero, a moving clock value and a missing data object. */
    if (kernel_data_va_for_ordinal(322) != XBOX_KERNEL_DATA_BASE ||
        kernel_data_va_for_ordinal(156) != XBOX_KERNEL_DATA_BASE + KDATA_TICK_COUNT ||
        kernel_data_va_for_ordinal(89) != 0)
        return 1;
    /* The four Xbox signatures, a third fastcall word, register-only
     * fastcall, caller cleanup, a stubbed stdcall and the final export. */
    if (resolve_function_slot(39).pop_bytes != 4 ||
        resolve_function_slot(81).pop_bytes != 4 ||
        resolve_function_slot(82).pop_bytes != 8 ||
        resolve_function_slot(83).pop_bytes != 12 ||
        resolve_function_slot(51).pop_bytes != 4 ||
        resolve_function_slot(160).pop_bytes != 0 ||
        resolve_function_slot(8).pop_bytes != 0 ||
        resolve_function_slot(91).pop_bytes != 4 ||
        resolve_function_slot(378).pop_bytes != 8)
        return 2;
    return 0;
}
